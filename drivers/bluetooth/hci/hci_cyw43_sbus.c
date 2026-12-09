/*
 * Copyright (c) 2026 Thermoquad
 *
 * SPDX-License-Identifier: Apache-2.0
 */

/*
 * Bluetooth HCI driver for CYW43xxx over the shared SPI backplane.
 *
 * On boards where BT UART is not routed to the host (Pico W/2W, RM2),
 * BT HCI goes over shared-memory circular buffers in the CYW43439's
 * internal RAM, accessed through WHD backplane functions.
 *
 * Ported from pico-sdk cybt_shared_bus_driver.c / cybt_shared_bus.c.
 */

#include <errno.h>
#include <stddef.h>
#include <string.h>

#include <zephyr/bluetooth/bluetooth.h>
#include <zephyr/bluetooth/hci.h>
#include <zephyr/drivers/bluetooth.h>
#include <zephyr/init.h>
#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <zephyr/sys/byteorder.h>

#include <whd.h>
#include <whd_types.h>
#include <whd_bus_protocol_interface.h>
#include <whd_bus_common.h>
#include <whd_thread.h>
#include <whd_int.h>

/* AIROC WiFi driver - provides the WHD interface handle */
#include <airoc_wifi.h>

/* Shared backplane mutex — defined in whd_bus_spi_protocol.c */
extern struct k_mutex whd_bus_backplane_mutex;

LOG_MODULE_REGISTER(cyw43_sbus, CONFIG_BT_HCI_DRIVER_LOG_LEVEL);

#undef DT_DRV_COMPAT
#define DT_DRV_COMPAT infineon_cyw43_bt_hci_sbus

/* CYW43439 backplane addresses */
#define BTFW_MEM_OFFSET			0x19000000
#define BT_CTRL_REG_ADDR		0x18000c7c
#define HOST_CTRL_REG_ADDR		0x18000d6c
#define WLAN_RAM_BASE_REG_ADDR		0x18000d68
#define SDIOD_INT_STATUS_ADDR		0x18002020

/* SDIO interrupt bit used for BT notification (also in whd_sdio.h) */
#ifndef I_HMB_FC_CHANGE
#define I_HMB_FC_CHANGE			BIT(5)
#endif

/* Circular buffer size (4KB each direction) */
#define BTSDIO_FWBUF_SIZE		0x1000

/* Circular buffer register offsets from WLAN_RAM_BASE */
#define BTSDIO_OFFSET_HOST_WRITE_BUF	0x0000
#define BTSDIO_OFFSET_HOST_READ_BUF	BTSDIO_FWBUF_SIZE
#define BTSDIO_OFFSET_HOST2BT_IN	0x00002000
#define BTSDIO_OFFSET_HOST2BT_OUT	0x00002004
#define BTSDIO_OFFSET_BT2HOST_IN	0x00002008
#define BTSDIO_OFFSET_BT2HOST_OUT	0x0000200C

/* Host control register bits */
#define BTSDIO_REG_DATA_VALID		BIT(1)
#define BTSDIO_REG_WAKE_BT		BIT(17)
#define BTSDIO_REG_SW_RDY		BIT(24)

/* BT control register bits */
#define BTSDIO_REG_BT_AWAKE		BIT(8)
#define BTSDIO_REG_FW_RDY		BIT(24)

/* BT firmware power-up */
#define BT2WLAN_PWRUP_WAKE		0x03
#define BT2WLAN_PWRUP_ADDR		0x640894

/* Timing */
#define FW_READY_POLL_INTERVAL_MS	10
#define FW_READY_POLL_COUNT		200
#define FW_READY_WAIT_MS		200
#define BT_AWAKE_POLL_INTERVAL_MS	1
#define BT_AWAKE_POLL_COUNT		300
#define RX_POLL_INTERVAL_MS		10
#define RX_POLL_IDLE_MS			10

/* Circular buffer helpers */
#define CIRC_BUF_CNT(in, out)		(((in) - (out)) & (BTSDIO_FWBUF_SIZE - 1))
#define CIRC_BUF_SPACE(in, out)		CIRC_BUF_CNT((out), ((in) + 4))

#define ROUNDUP4(x)			(((x) + 3) & ~3)

/* Backplane window constants (from whd_chip_reg.h) */
#define BP_ADDR_MASK			0x7FFF
#define BP_WINDOW_SIZE			(BP_ADDR_MASK + 1)
#define BP_CHIPCOMMON_BASE		0x18000000
#define BP_MAX_XFER_SIZE		64
#define BP_READ_PAD			4

/* Broadcom vendor-specific HCI commands */
#define BT_HCI_VND_OP_SET_BD_ADDR	0xFC01
#define BT_HCI_VND_BD_ADDR_LEN		6

/* FW download alignment */
#define BTFW_SD_ALIGN			4
#define BTFW_MAX_BLOCK_SIZE		252

/* BT firmware blob (provided by hal_infineon btstack-integration) */
extern const uint8_t brcm_patchram_buf[];
extern const int brcm_patch_ram_length;

/* Circular buffer address info */
struct sbus_buf_info {
	uint32_t h2b_buf_addr;
	uint32_t h2b_in_addr;
	uint32_t h2b_out_addr;
	uint32_t b2h_buf_addr;
	uint32_t b2h_in_addr;
	uint32_t b2h_out_addr;
};

struct cyw43_sbus_data {
	bt_hci_recv_t recv;
	whd_driver_t whd_drv;
	struct sbus_buf_info buf;
	uint32_t host_ctrl_cache;
	struct k_thread rx_thread;
	struct k_sem rx_sem;
	bool running;
	atomic_t rx_paused;

	K_KERNEL_STACK_MEMBER(rx_stack, 1536);
};

static struct cyw43_sbus_data *sbus_global_data;

void cyw43_sbus_rx_set_paused(bool paused)
{
	if (sbus_global_data) {
		atomic_set(&sbus_global_data->rx_paused, paused ? 1 : 0);
	}
}

#include <whd_sdpcm.h>
#include <whd_spi.h>
#include <whd_sdio.h>
#include <whd_wifi_api.h>

extern whd_interface_t airoc_wifi_get_whd_interface(void);

static void sbus_wifi_health(const char *stage)
{
	whd_interface_t ifp = airoc_wifi_get_whd_interface();
	if (!ifp) {
		printk("[%s] WiFi: no interface\n", stage);
		return;
	}
	uint32_t pm = 0xDEAD;
	whd_result_t rc = whd_wifi_get_ioctl_value(ifp, 85 /* WLC_GET_PM */,
						   &pm);
	if (rc == 0) {
		printk("[%s] WiFi IOCTL: OK (pm=%u)\n", stage, pm);
	} else {
		printk("[%s] WiFi IOCTL: FAIL rc=0x%08x\n", stage, rc);
	}
}

void cyw43_sbus_dump_whd_diag(void (*pr)(const char *fmt, ...) )
{
	whd_driver_t drv = NULL;
	if (sbus_global_data && sbus_global_data->whd_drv) {
		drv = sbus_global_data->whd_drv;
	} else {
		whd_interface_t ifp = airoc_wifi_get_whd_interface();
		if (ifp) {
			drv = ifp->whd_driver;
		}
	}
	if (!drv) {
		pr("WHD driver not available");
		return;
	}

	pr("SDPCM credits: tx_seq=%u tx_max=%u avail=%u",
	   drv->sdpcm_info.tx_seq, drv->sdpcm_info.tx_max,
	   (uint8_t)(drv->sdpcm_info.tx_max - drv->sdpcm_info.tx_seq));
	pr("SDPCM queue: total_pkts=%u",
	   drv->sdpcm_info.totpkt_in_q);
	pr("WHD stats: tx_total=%u rx_total=%u tx_fail=%u",
	   drv->whd_stats.tx_total, drv->whd_stats.rx_total,
	   drv->whd_stats.tx_fail);
	pr("WHD stats: no_credit=%u flow_control=%u rx_no_mem=%u",
	   drv->whd_stats.no_credit, drv->whd_stats.flow_control,
	   drv->whd_stats.rx_no_mem);
	pr("Flow controlled: %s",
	   whd_bus_is_flow_controlled(drv) ? "YES" : "no");
	pr("BT dev: %s  intr: %s",
	   drv->bt_dev ? "attached" : "none",
	   (drv->bt_dev && drv->bt_dev->intr) ? "YES" : "no");

	uint32_t spi_status = 0;
	uint16_t spi_intr = 0;
	uint16_t spi_intr_en = 0;
	uint32_t int_status = 0;
	uint32_t int_host_mask = 0;

	if (whd_bus_read_register_value(drv, BUS_FUNCTION,
	    SPI_STATUS_REGISTER, 4,
	    (uint8_t *)&spi_status) == WHD_SUCCESS) {
		pr("SPI_STATUS: 0x%08x  F2_avail=%u  bytes=%u",
		   spi_status,
		   (spi_status >> 5) & 1,
		   (spi_status >> 9) & 0x7FF);
	}
	if (whd_bus_read_register_value(drv, BUS_FUNCTION,
	    SPI_INTERRUPT_REGISTER, 2,
	    (uint8_t *)&spi_intr) == WHD_SUCCESS) {
		pr("SPI_INTR: 0x%04x  F2_PKT=%u  F1=%u",
		   spi_intr,
		   (spi_intr >> 5) & 1,
		   (spi_intr >> 3) & 1);
	}
	if (whd_bus_read_register_value(drv, BUS_FUNCTION,
	    SPI_INTERRUPT_ENABLE_REGISTER, 2,
	    (uint8_t *)&spi_intr_en) == WHD_SUCCESS) {
		pr("SPI_INTR_EN: 0x%04x", spi_intr_en);
	}
	if (whd_bus_read_backplane_value(drv,
	    SDIO_INT_STATUS(drv), 4,
	    (uint8_t *)&int_status) == WHD_SUCCESS) {
		pr("SDIO_INT_STATUS: 0x%08x", int_status);
	}
	if (whd_bus_read_backplane_value(drv,
	    SDIO_INT_HOST_MASK(drv), 4,
	    (uint8_t *)&int_host_mask) == WHD_SUCCESS) {
		pr("SDIO_INT_HOST_MASK: 0x%08x", int_host_mask);
	}

	whd_interface_t ifp = airoc_wifi_get_whd_interface();
	if (ifp) {
		whd_result_t rtt = whd_wifi_is_ready_to_transceive(ifp);
		pr("WiFi ready_to_transceive: %s (rc=%u)",
		   rtt == WHD_SUCCESS ? "YES" : "NO", (unsigned)rtt);

		whd_mac_t bssid;
		if (whd_wifi_get_bssid(ifp, &bssid) == WHD_SUCCESS) {
			pr("WiFi BSSID: %02x:%02x:%02x:%02x:%02x:%02x",
			   bssid.octet[0], bssid.octet[1], bssid.octet[2],
			   bssid.octet[3], bssid.octet[4], bssid.octet[5]);
		} else {
			pr("WiFi BSSID: FAILED (not associated?)");
		}

		uint32_t pm_mode = 99;
		if (whd_wifi_get_powersave_mode(ifp, &pm_mode) == WHD_SUCCESS) {
			pr("WiFi PM mode: %u", pm_mode);
		}
	}
}

/*
 * Backplane register read/write via WHD.
 *
 * These replace the pico-sdk's cyw43_ll_read/write_backplane_reg().
 * HOST_CTRL_REG reads are cached to avoid bus traffic (matches pico-sdk).
 */
static int sbus_reg_write(struct cyw43_sbus_data *data, uint32_t addr,
			   uint32_t val)
{
	whd_result_t ret;

	ret = whd_bus_write_reg_value(data->whd_drv, addr, sizeof(uint32_t),
				      val);
	if (ret != WHD_SUCCESS) {
		LOG_ERR("backplane reg write 0x%08x failed: %d", addr, ret);
		return -EIO;
	}

	if (addr == HOST_CTRL_REG_ADDR) {
		data->host_ctrl_cache = val;
	}

	return 0;
}

static int sbus_reg_read(struct cyw43_sbus_data *data, uint32_t addr,
			  uint32_t *val)
{
	whd_result_t ret;

	/* Cache reads from HOST_CTRL_REG (matches pico-sdk optimization) */
	if (addr == HOST_CTRL_REG_ADDR) {
		*val = data->host_ctrl_cache;
		return 0;
	}

	ret = whd_bus_read_reg_value(data->whd_drv, addr, sizeof(uint32_t),
				     (uint8_t *)val);
	if (ret != WHD_SUCCESS) {
		LOG_ERR("backplane reg read 0x%08x failed: %d", addr, ret);
		return -EIO;
	}

	return 0;
}

/*
 * Lightweight backplane memory transfer for BT shared-bus.
 *
 * Unlike whd_bus_mem_bytes → whd_bus_transfer_backplane_bytes, this does NOT
 * allocate from the WHD network buffer pool.  It uses a static buffer for
 * the gSPI packet framing, avoiding buffer-pool contention that stalls
 * the WHD WiFi thread.
 *
 * Acquires whd_bus_backplane_mutex internally — callers need not hold it.
 */
static uint8_t __aligned(4)
	sbus_xfer_buf[MAX_BUS_HEADER_SIZE + BP_MAX_XFER_SIZE + BP_READ_PAD];

static int sbus_backplane_xfer(struct cyw43_sbus_data *data,
			       whd_bus_transfer_direction_t dir,
			       uint32_t addr, uint32_t size, uint8_t *buf)
{
	whd_transfer_bytes_packet_t *pkt =
		(whd_transfer_bytes_packet_t *)sbus_xfer_buf;
	whd_result_t ret;
	uint32_t offset = 0;

	k_mutex_lock(&whd_bus_backplane_mutex, K_FOREVER);

	while (offset < size) {
		uint32_t chunk = MIN(size - offset, BP_MAX_XFER_SIZE);
		uint32_t cur = addr + offset;
		uint32_t win_off = cur & BP_ADDR_MASK;

		if (win_off + chunk > BP_WINDOW_SIZE) {
			chunk = BP_WINDOW_SIZE - win_off;
		}

		ret = whd_bus_set_backplane_window(data->whd_drv, cur);
		if (ret != WHD_SUCCESS) {
			return -EIO;
		}

		uint32_t trans_addr = cur & BP_ADDR_MASK;

		if (dir == BUS_WRITE) {
			memcpy(pkt->data, buf + offset, chunk);
			ret = whd_bus_transfer_bytes(
				data->whd_drv, BUS_WRITE, BACKPLANE_FUNCTION,
				trans_addr, (uint16_t)chunk, pkt);
		} else {
			memset(pkt->data, 0,
			       chunk + BP_READ_PAD);
			ret = whd_bus_transfer_bytes(
				data->whd_drv, BUS_READ, BACKPLANE_FUNCTION,
				trans_addr,
				(uint16_t)(chunk + BP_READ_PAD), pkt);
			if (ret == WHD_SUCCESS) {
				memcpy(buf + offset,
				       (uint8_t *)pkt->data + BP_READ_PAD,
				       chunk);
			}
		}

		if (ret != WHD_SUCCESS) {
			k_mutex_unlock(&whd_bus_backplane_mutex);
			return -EIO;
		}
		offset += chunk;
	}

	whd_bus_set_backplane_window(data->whd_drv, BP_CHIPCOMMON_BASE);
	k_mutex_unlock(&whd_bus_backplane_mutex);
	return 0;
}

static int sbus_mem_write(struct cyw43_sbus_data *data, uint32_t addr,
			   const uint8_t *buf, uint32_t len)
{
	return sbus_backplane_xfer(data, BUS_WRITE, addr, len, (uint8_t *)buf);
}

static int sbus_mem_read(struct cyw43_sbus_data *data, uint32_t addr,
			  uint8_t *buf, uint32_t len)
{
	return sbus_backplane_xfer(data, BUS_READ, addr, len, buf);
}

/* Toggle the data-valid bit to signal the BT controller */
static int sbus_toggle_bt_intr(struct cyw43_sbus_data *data)
{
	uint32_t val;
	int err;

	err = sbus_reg_read(data, HOST_CTRL_REG_ADDR, &val);
	if (err) {
		return err;
	}

	val ^= BTSDIO_REG_DATA_VALID;
	return sbus_reg_write(data, HOST_CTRL_REG_ADDR, val);
}

/*
 * Download BT firmware to the CYW43439 via backplane memory writes.
 *
 * The firmware blob is in Broadcom HCD format: a sequence of HCI
 * vendor-specific command records.  Each record is:
 *   [opcode_lo] [opcode_hi] [param_len] [params...]
 *
 * For Write_RAM (0xFC4C): params = [4-byte addr LE] [data...]
 * For Launch_RAM (0xFC4E): params = [4-byte addr LE] (ignored here)
 */
#define HCI_VSC_WRITE_RAM	0xFC4C
#define HCI_VSC_LAUNCH_RAM	0xFC4E

static int sbus_fw_download(struct cyw43_sbus_data *data)
{
	const uint8_t *p = brcm_patchram_buf;
	const uint8_t *end = brcm_patchram_buf + brcm_patch_ram_length;
	uint8_t __aligned(4) write_buf[BTFW_MAX_BLOCK_SIZE + BTFW_SD_ALIGN];
	int err;

	if (brcm_patch_ram_length == 0) {
		LOG_ERR("BT firmware blob is empty");
		return -ENOENT;
	}

	/* Power up BT */
	err = sbus_reg_write(data, BTFW_MEM_OFFSET + BT2WLAN_PWRUP_ADDR,
			     BT2WLAN_PWRUP_WAKE);
	if (err) {
		return err;
	}

	LOG_INF("Downloading BT firmware (%d bytes)", brcm_patch_ram_length);

	while (p + 3 <= end) {
		uint16_t opcode = p[0] | ((uint16_t)p[1] << 8);
		uint8_t param_len = p[2];

		p += 3;

		if (p + param_len > end) {
			LOG_ERR("FW record overflows blob");
			return -EINVAL;
		}

		if (opcode == HCI_VSC_WRITE_RAM && param_len > 4) {
			uint32_t dest_addr = p[0] | ((uint32_t)p[1] << 8) |
					     ((uint32_t)p[2] << 16) |
					     ((uint32_t)p[3] << 24);
			const uint8_t *fw_data = p + 4;
			uint32_t data_len = param_len - 4;
			uint32_t fw_addr = BTFW_MEM_OFFSET + dest_addr;
			uint32_t write_len = 0;

			/* Align start address to 4 bytes */
			if (fw_addr & 3) {
				uint32_t start_data;
				uint32_t pad = fw_addr & 3;

				fw_addr &= ~3UL;
				err = sbus_mem_read(data, fw_addr,
						    (uint8_t *)&start_data, 4);
				if (err) {
					return err;
				}
				memcpy(write_buf, &start_data, pad);
				write_len = pad;
			}

			memcpy(&write_buf[write_len], fw_data, data_len);
			write_len += data_len;

			/* Align end to 4 bytes */
			if (write_len & 3) {
				uint32_t end_data;
				uint32_t tail = fw_addr + write_len;

				err = sbus_mem_read(data, tail & ~3UL,
						    (uint8_t *)&end_data, 4);
				if (err) {
					return err;
				}
				while (write_len & 3) {
					write_buf[write_len] =
						((uint8_t *)&end_data)[write_len & 3];
					write_len++;
				}
			}

			err = sbus_mem_write(data, fw_addr,
					     write_buf, write_len);
			if (err) {
				return err;
			}
		}

		p += param_len;
	}

	LOG_INF("BT FW download complete");
	return 0;
}

static int sbus_wait_bt_ready(struct cyw43_sbus_data *data)
{
	uint32_t val;
	int err;

	k_sleep(K_MSEC(FW_READY_WAIT_MS));

	for (int i = 0; i < FW_READY_POLL_COUNT; i++) {
		err = sbus_reg_read(data, BT_CTRL_REG_ADDR, &val);
		if (err) {
			return err;
		}

		if (val & BTSDIO_REG_FW_RDY) {
			LOG_INF("BT FW ready (BT_CTRL=0x%08x, poll=%d)", val, i);
			return 0;
		}

		k_sleep(K_MSEC(FW_READY_POLL_INTERVAL_MS));
	}

	LOG_ERR("BT FW ready timeout (BT_CTRL_REG=0x%08x)", val);
	return -ETIMEDOUT;
}

static int sbus_wait_bt_awake(struct cyw43_sbus_data *data)
{
	uint32_t val;
	int err;

	for (int i = 0; i < BT_AWAKE_POLL_COUNT; i++) {
		err = sbus_reg_read(data, BT_CTRL_REG_ADDR, &val);
		if (err) {
			return err;
		}

		if (val & BTSDIO_REG_BT_AWAKE) {
			return 0;
		}

		k_sleep(K_MSEC(BT_AWAKE_POLL_INTERVAL_MS));
	}

	LOG_ERR("BT awake timeout (BT_CTRL=0x%08x)", val);
	return -ETIMEDOUT;
}

static int sbus_set_bt_awake(struct cyw43_sbus_data *data, bool awake)
{
	uint32_t val;
	int err;

	err = sbus_reg_read(data, HOST_CTRL_REG_ADDR, &val);
	if (err) {
		return err;
	}

	uint32_t new_val = awake ? (val | BTSDIO_REG_WAKE_BT)
				 : (val & ~BTSDIO_REG_WAKE_BT);

	if (new_val != val) {
		err = sbus_reg_write(data, HOST_CTRL_REG_ADDR, new_val);
		if (err) {
			return err;
		}
		/* Toggle DATA_VALID to interrupt the BT controller */
		if (awake) {
			return sbus_toggle_bt_intr(data);
		}
	}

	return 0;
}

static int sbus_init_buffer(struct cyw43_sbus_data *data)
{
	uint32_t ram_base;
	int err;

	err = sbus_reg_read(data, WLAN_RAM_BASE_REG_ADDR, &ram_base);
	if (err) {
		return err;
	}

	LOG_INF("WLAN RAM base: 0x%08x", ram_base);

	data->buf.h2b_buf_addr = ram_base + BTSDIO_OFFSET_HOST_WRITE_BUF;
	data->buf.b2h_buf_addr = ram_base + BTSDIO_OFFSET_HOST_READ_BUF;
	data->buf.h2b_in_addr = ram_base + BTSDIO_OFFSET_HOST2BT_IN;
	data->buf.h2b_out_addr = ram_base + BTSDIO_OFFSET_HOST2BT_OUT;
	data->buf.b2h_in_addr = ram_base + BTSDIO_OFFSET_BT2HOST_IN;
	data->buf.b2h_out_addr = ram_base + BTSDIO_OFFSET_BT2HOST_OUT;

	/* Zero all buffer pointers */
	uint32_t zero = 0;

	sbus_reg_write(data, data->buf.h2b_in_addr, zero);
	sbus_reg_write(data, data->buf.h2b_out_addr, zero);
	sbus_reg_write(data, data->buf.b2h_in_addr, zero);
	sbus_reg_write(data, data->buf.b2h_out_addr, zero);

	return 0;
}

/*
 * Write an HCI packet to the Host-to-BT circular buffer.
 *
 * Format: [len_lo, len_hi, 0x00, hci_pkt_type, payload...]
 * The 4-byte header is prepended to the HCI payload.
 */
static int sbus_hci_write(struct cyw43_sbus_data *data, uint8_t pkt_type,
			   const uint8_t *payload, uint16_t len)
{
	uint32_t buf_ptrs[4];
	uint32_t h2b_in, h2b_out, space;
	uint8_t __aligned(4) hdr[4];
	uint32_t total_len;
	int err;

	hdr[0] = len & 0xFF;
	hdr[1] = (len >> 8) & 0xFF;
	hdr[2] = 0x00;
	hdr[3] = pkt_type;

	total_len = ROUNDUP4(len + 4);

	k_mutex_lock(&whd_bus_backplane_mutex, K_FOREVER);

	/* Wake BT and wait for it to be awake */
	err = sbus_set_bt_awake(data, true);
	if (!err) {
		err = sbus_wait_bt_awake(data);
	}
	if (err) {
		goto out;
	}

	/* Read buffer pointers */
	err = sbus_mem_read(data, data->buf.h2b_in_addr, (uint8_t *)buf_ptrs,
			    sizeof(buf_ptrs));
	if (err) {
		goto out;
	}

	h2b_in = buf_ptrs[0];
	h2b_out = buf_ptrs[1];
	space = CIRC_BUF_SPACE(h2b_in, h2b_out);

	if (total_len > space) {
		LOG_ERR("H2B buffer full: need %u, have %u", total_len, space);
		err = -ENOMEM;
		goto out;
	}

	/*
	 * Write header + payload to circular buffer. We write header
	 * and payload as separate mem_writes because the payload from
	 * net_buf may not be 4-byte aligned, but the 4-byte header
	 * ensures the payload starts at an aligned offset in the buffer.
	 */
	if (h2b_in + total_len <= BTSDIO_FWBUF_SIZE) {
		/* No wrap needed */
		err = sbus_mem_write(data, data->buf.h2b_buf_addr + h2b_in,
				     hdr, 4);
		if (!err && len > 0) {
			/* Write payload, padding to 4-byte alignment */
			uint8_t __aligned(4) pad_buf[BTFW_MAX_BLOCK_SIZE];

			memcpy(pad_buf, payload, len);
			if (len % 4) {
				memset(pad_buf + len, 0, 4 - (len % 4));
			}
			err = sbus_mem_write(data,
					     data->buf.h2b_buf_addr + h2b_in + 4,
					     pad_buf, ROUNDUP4(len));
		}
	} else {
		/*
		 * Wrap around: write what fits at the end,
		 * then continue from the beginning.
		 */
		uint32_t first = BTSDIO_FWBUF_SIZE - h2b_in;
		uint8_t __aligned(4) wrap_buf[BTFW_MAX_BLOCK_SIZE + 4];

		memcpy(wrap_buf, hdr, 4);
		memcpy(wrap_buf + 4, payload, len);
		if ((len + 4) % 4) {
			memset(wrap_buf + 4 + len, 0, 4 - ((len + 4) % 4));
		}

		if (first >= 4) {
			err = sbus_mem_write(data,
					     data->buf.h2b_buf_addr + h2b_in,
					     wrap_buf, first);
			if (!err && total_len > first) {
				err = sbus_mem_write(data,
						     data->buf.h2b_buf_addr,
						     wrap_buf + first,
						     total_len - first);
			}
		} else {
			err = sbus_mem_write(data, data->buf.h2b_buf_addr,
					     wrap_buf, total_len);
		}
	}

	if (err) {
		goto out;
	}

	/* Update write pointer */
	uint32_t new_in = (h2b_in + total_len) & (BTSDIO_FWBUF_SIZE - 1);

	err = sbus_reg_write(data, data->buf.h2b_in_addr, new_in);
	if (err) {
		goto out;
	}

	err = sbus_toggle_bt_intr(data);

out:
	k_mutex_unlock(&whd_bus_backplane_mutex);
	whd_thread_notify_irq(data->whd_drv);
	return err;
}

/*
 * Read one HCI packet from the BT-to-Host circular buffer.
 * Returns the number of bytes read (including the 4-byte header),
 * or 0 if no data is available.
 */
static int sbus_hci_read(struct cyw43_sbus_data *data, uint8_t *buf,
			  uint32_t buf_size, uint32_t *out_len)
{
	uint32_t buf_ptrs[4];
	uint32_t b2h_in, b2h_out, count;
	uint8_t __aligned(4) hdr[4];
	uint32_t hci_len, read_len;
	int err;

	*out_len = 0;

	k_mutex_lock(&whd_bus_backplane_mutex, K_FOREVER);

	err = sbus_set_bt_awake(data, true);
	if (!err) {
		err = sbus_wait_bt_awake(data);
	}
	if (err) {
		goto out;
	}

	/* Read all 4 buffer pointers in one transfer */
	err = sbus_mem_read(data, data->buf.h2b_in_addr, (uint8_t *)buf_ptrs,
			    sizeof(buf_ptrs));
	if (err) {
		goto out;
	}

	b2h_in = buf_ptrs[2];
	b2h_out = buf_ptrs[3];
	count = CIRC_BUF_CNT(b2h_in, b2h_out);

	if (count == 0) {
		goto out;
	}

	/* Read 4-byte header */
	read_len = 4;
	if (read_len > count) {
		read_len = count;
	}

	if (b2h_out + read_len <= BTSDIO_FWBUF_SIZE) {
		err = sbus_mem_read(data, data->buf.b2h_buf_addr + b2h_out,
				    hdr, read_len);
	} else {
		uint32_t first = BTSDIO_FWBUF_SIZE - b2h_out;

		err = sbus_mem_read(data, data->buf.b2h_buf_addr + b2h_out,
				    hdr, first);
		if (!err) {
			err = sbus_mem_read(data, data->buf.b2h_buf_addr,
					    hdr + first, read_len - first);
		}
	}
	if (err) {
		goto out;
	}

	b2h_out = (b2h_out + ROUNDUP4(read_len)) & (BTSDIO_FWBUF_SIZE - 1);

	/* Parse header: [len_lo, len_hi, len_b2, pkt_type] */
	hci_len = hdr[0] | ((uint32_t)hdr[1] << 8) | ((uint32_t)hdr[2] << 16);

	if (hci_len == 0) {
		sbus_reg_write(data, data->buf.b2h_out_addr, b2h_out);
		sbus_toggle_bt_intr(data);
		goto out;
	}

	if (hci_len + 4 > buf_size) {
		LOG_ERR("RX packet too large: %u", hci_len);
		sbus_reg_write(data, data->buf.b2h_out_addr, b2h_out);
		sbus_toggle_bt_intr(data);
		err = -ENOMEM;
		goto out;
	}

	/* Store header in output buffer */
	memcpy(buf, hdr, 4);

	/* Read payload */
	read_len = ROUNDUP4(hci_len);
	count = CIRC_BUF_CNT(b2h_in, b2h_out);
	if (read_len > count) {
		read_len = count;
	}

	if (b2h_out + read_len <= BTSDIO_FWBUF_SIZE) {
		err = sbus_mem_read(data, data->buf.b2h_buf_addr + b2h_out,
				    buf + 4, read_len);
	} else {
		uint32_t first = BTSDIO_FWBUF_SIZE - b2h_out;

		err = sbus_mem_read(data, data->buf.b2h_buf_addr + b2h_out,
				    buf + 4, first);
		if (!err) {
			err = sbus_mem_read(data, data->buf.b2h_buf_addr,
					    buf + 4 + first,
					    read_len - first);
		}
	}
	if (err) {
		goto out;
	}

	b2h_out = (b2h_out + read_len) & (BTSDIO_FWBUF_SIZE - 1);

	/* Update read pointer */
	sbus_reg_write(data, data->buf.b2h_out_addr, b2h_out);
	sbus_toggle_bt_intr(data);

	*out_len = hci_len + 4;

out:
	k_mutex_unlock(&whd_bus_backplane_mutex);
	/*
	 * BT SPI transfers toggle GP24 between PIO/SPI and GPIO/HOST_WAKE.
	 * The irq_enable logic in airoc_whd_hal_spi.c skips notification
	 * when the interrupt was already asserted before the SPI transfer
	 * (prev_irq_state optimization).  Poke the WHD thread to ensure
	 * any WiFi interrupt that was swallowed during our SPI window
	 * gets processed.
	 */
	whd_thread_notify_irq(data->whd_drv);
	return err;
}

/*
 * Clear the BT interrupt notification bit (I_HMB_FC_CHANGE) in
 * SDIO_INT_STATUS.  The CYW43439 BT controller sets this bit when it
 * has data ready.  Must be cleared to allow subsequent notifications.
 *
 * Normally WHD clears this from whd_bus_spi_bt_packet_available_to_read
 * inside the WiFi packet-check path, but we've moved BT interrupt
 * handling out of the WiFi pipeline to avoid disturbing WiFi state.
 */
static void sbus_clear_bt_intr(struct cyw43_sbus_data *data)
{
	uint32_t int_status = 0;

	if (whd_bus_read_backplane_value(data->whd_drv,
					 SDIOD_INT_STATUS_ADDR, 4,
					 (uint8_t *)&int_status) != WHD_SUCCESS) {
		return;
	}
	if (int_status & I_HMB_FC_CHANGE) {
		whd_bus_write_backplane_value(data->whd_drv,
					     SDIOD_INT_STATUS_ADDR, 4,
					     I_HMB_FC_CHANGE);
	}
}

/*
 * RX polling thread. Reads HCI packets from the BT-to-Host circular buffer
 * and delivers them to the Zephyr BT host stack.
 */
static void cyw43_sbus_rx_thread(void *p1, void *p2, void *p3)
{
	const struct device *dev = p1;
	struct cyw43_sbus_data *data = dev->data;
	static uint8_t __aligned(4) rx_buf[BTSDIO_FWBUF_SIZE];
	uint32_t rx_len;
	int err;

	while (data->running) {
		/*
		 * Wait for BT interrupt (F1_INTR) or fallback timeout.
		 * WHD calls sbus_bt_int_cb when BT data is available.
		 * The timeout handles any missed interrupts.
		 */
		k_sem_take(&data->rx_sem, K_MSEC(RX_POLL_IDLE_MS));

		if (atomic_get(&data->rx_paused)) {
			continue;
		}

		sbus_clear_bt_intr(data);

		while (data->running && !atomic_get(&data->rx_paused)) {
			err = sbus_hci_read(data, rx_buf, sizeof(rx_buf), &rx_len);
			if (err) {
				LOG_ERR("RX read error: %d", err);
				break;
			}

			if (rx_len == 0) {
				break;
			}

			/* rx_buf[3] is the HCI packet type */
			uint8_t pkt_type = rx_buf[3];
			uint8_t *pkt_data = rx_buf + 4;
			uint32_t pkt_len = rx_len - 4;
			struct net_buf *buf;

			switch (pkt_type) {
			case BT_HCI_H4_EVT:
				buf = bt_buf_get_evt(pkt_data[0], false, K_NO_WAIT);
				break;
			case BT_HCI_H4_ACL:
				buf = bt_buf_get_rx(BT_BUF_ACL_IN, K_NO_WAIT);
				break;
			case BT_HCI_H4_ISO:
				buf = bt_buf_get_rx(BT_BUF_ISO_IN, K_NO_WAIT);
				break;
			default:
				LOG_WRN("Unknown HCI type: 0x%02x", pkt_type);
				continue;
			}

			if (!buf) {
				LOG_ERR("Failed to allocate RX buffer (type 0x%02x)",
					pkt_type);
				continue;
			}

			if (net_buf_tailroom(buf) < pkt_len) {
				LOG_ERR("RX buffer too small: %u < %u",
					net_buf_tailroom(buf), pkt_len);
				net_buf_unref(buf);
				continue;
			}

			net_buf_add_mem(buf, pkt_data, pkt_len);
			data->recv(dev, buf);
		}
	}
}

/*
 * Zephyr BT HCI driver API
 */
/*
 * BT interrupt callback for whd_bus_bt_attach().
 * Called by WHD when F1_INTR fires (BT controller has data).
 * Signals the RX thread to read from the circular buffer.
 */
static void sbus_bt_int_cb(void *btdata)
{
	struct cyw43_sbus_data *data = btdata;

	k_sem_give(&data->rx_sem);
}

/*
 * Quick F2 health check: read SPI_STATUS and rx_total.
 * Must be called with bus mutex held or from a safe context.
 */
static void sbus_f2_health(whd_driver_t drv, const char *tag)
{
	uint32_t status = 0;
	uint16_t intr = 0;

	whd_bus_read_register_value(drv, BUS_FUNCTION,
		SPI_STATUS_REGISTER, 4, (uint8_t *)&status);
	whd_bus_read_register_value(drv, BUS_FUNCTION,
		SPI_INTERRUPT_REGISTER, 2, (uint8_t *)&intr);
	LOG_INF("[%s] SPI_STATUS=0x%08x F2_PKT=%u intr=0x%04x",
		tag, status, (intr >> 5) & 1, intr);
}

static int cyw43_sbus_open(const struct device *dev, bt_hci_recv_t recv)
{
	struct cyw43_sbus_data *data = dev->data;
	whd_interface_t iface;
	whd_result_t whd_ret;
	int err;

	iface = airoc_wifi_get_whd_interface();
	if (!iface) {
		LOG_ERR("AIROC WiFi not initialized");
		return -ENODEV;
	}

	sbus_global_data = data;
	data->whd_drv = iface->whd_driver;
	data->recv = recv;
	data->host_ctrl_cache = 0;

	k_sem_init(&data->rx_sem, 0, 1);

	LOG_INF("Downloading BT firmware...");

	/* Check if WiFi firmware is using the BT shared memory region */
	{
		uint32_t probe[4] = {0xDEAD, 0xDEAD, 0xDEAD, 0xDEAD};
		sbus_backplane_xfer(data, BUS_READ, 0x00000000, 16,
				    (uint8_t *)probe);
		printk("WLAN_RAM[0x0000]: %08x %08x %08x %08x\n",
		       probe[0], probe[1], probe[2], probe[3]);
		sbus_backplane_xfer(data, BUS_READ, 0x00001000, 16,
				    (uint8_t *)probe);
		printk("WLAN_RAM[0x1000]: %08x %08x %08x %08x\n",
		       probe[0], probe[1], probe[2], probe[3]);
		sbus_backplane_xfer(data, BUS_READ, 0x00002000, 16,
				    (uint8_t *)probe);
		printk("WLAN_RAM[0x2000]: %08x %08x %08x %08x\n",
		       probe[0], probe[1], probe[2], probe[3]);
	}

	sbus_f2_health(data->whd_drv, "pre-attach");
	sbus_wifi_health("pre-attach");

	/*
	 * Register BT with WHD using a non-NULL callback.
	 * This does three critical things:
	 *   1. Sets btdev->bt_int_cb, which prevents whd_allow_wlan_bus_to_sleep
	 *      from disabling KSO (chip deep sleep) while BT is active.
	 *   2. Sets btdev->intr=TRUE, so the WHD thread uses interrupt-driven
	 *      sleep (CY_RTOS_NEVER_TIMEOUT) rather than BT polling.
	 *   3. Enables F1_INTR in SPI_INTERRUPT_ENABLE_REGISTER via
	 *      whd_bus_init_stats, allowing BT interrupt notification.
	 */
	whd_ret = whd_bus_bt_attach(data->whd_drv, data, sbus_bt_int_cb);
	if (whd_ret != WHD_SUCCESS) {
		LOG_ERR("whd_bus_bt_attach failed: %d", whd_ret);
		return -EIO;
	}

	/*
	 * Force the WHD thread into polling mode (100ms) rather than
	 * interrupt-driven sleep.  When SPI_DATA_IRQ_SHARED is set,
	 * every BT SPI transfer toggles GP24 between PIO/SPI data and
	 * GPIO/HOST_WAKE.  The irq_enable logic's prev_irq_state
	 * optimization can swallow WiFi interrupts, causing the WHD
	 * thread to sleep forever on its semaphore.  Polling avoids
	 * this by ensuring the WHD thread checks for packets every
	 * BT_POLLING_TIME (100ms) regardless of interrupt state.
	 */
	data->whd_drv->bt_dev->intr = WHD_FALSE;

	sbus_f2_health(data->whd_drv, "post-attach");
	sbus_wifi_health("post-attach");

	err = sbus_fw_download(data);
	if (err) {
		LOG_ERR("FW download failed: %d", err);
		return err;
	}

	sbus_f2_health(data->whd_drv, "post-fwdl");
	sbus_wifi_health("post-fwdl");

	/* Debug: read WLAN_RAM_BASE before BT FW is ready */
	{
		uint32_t rb = 0xDEADBEEF;
		sbus_reg_read(data, WLAN_RAM_BASE_REG_ADDR, &rb);
		LOG_INF("WLAN_RAM_BASE pre-ready: 0x%08x", rb);
	}

	err = sbus_wait_bt_ready(data);
	if (err) {
		return err;
	}

	sbus_f2_health(data->whd_drv, "post-fwrdy");
	sbus_wifi_health("post-fwrdy");

	/* Debug: read WLAN_RAM_BASE after FW ready, via two methods */
	{
		uint32_t rb1 = 0xDEADBEEF;
		uint32_t rb2 = 0xDEADBEEF;
		sbus_reg_read(data, WLAN_RAM_BASE_REG_ADDR, &rb1);
		sbus_backplane_xfer(data, BUS_READ, WLAN_RAM_BASE_REG_ADDR,
				    4, (uint8_t *)&rb2);
		LOG_INF("WLAN_RAM_BASE post-ready: reg=0x%08x mem=0x%08x",
			rb1, rb2);

		/* Also read HOST_CTRL and BT_CTRL as sanity check */
		uint32_t hc = 0xDEADBEEF, bc = 0xDEADBEEF;
		sbus_reg_read(data, HOST_CTRL_REG_ADDR, &hc);
		sbus_reg_read(data, BT_CTRL_REG_ADDR, &bc);
		LOG_INF("  HOST_CTRL=0x%08x BT_CTRL=0x%08x", hc, bc);
	}

	err = sbus_init_buffer(data);
	if (err) {
		return err;
	}

	err = sbus_wait_bt_awake(data);
	if (err) {
		return err;
	}

	sbus_f2_health(data->whd_drv, "post-awake");
	sbus_wifi_health("post-awake");

	/* Debug: read WLAN_RAM_BASE after awake */
	{
		uint32_t rb = 0xDEADBEEF;
		sbus_reg_read(data, WLAN_RAM_BASE_REG_ADDR, &rb);
		LOG_INF("WLAN_RAM_BASE post-awake: 0x%08x", rb);
	}

	/* Prime the HOST_CTRL_REG cache with the actual hardware value */
	uint32_t val;
	whd_result_t ret;

	ret = whd_bus_read_reg_value(data->whd_drv, HOST_CTRL_REG_ADDR,
				     sizeof(uint32_t), (uint8_t *)&val);
	if (ret != WHD_SUCCESS) {
		LOG_ERR("Failed to read HOST_CTRL_REG: %d", ret);
		return -EIO;
	}
	data->host_ctrl_cache = val;

	val |= BTSDIO_REG_SW_RDY;
	sbus_reg_write(data, HOST_CTRL_REG_ADDR, val);
	sbus_toggle_bt_intr(data);

	sbus_f2_health(data->whd_drv, "post-swrdy");
	sbus_wifi_health("post-swrdy");

	/* Start RX thread */
	data->running = true;
	k_thread_create(&data->rx_thread, data->rx_stack,
			K_KERNEL_STACK_SIZEOF(data->rx_stack),
			cyw43_sbus_rx_thread, (void *)dev, NULL, NULL,
			K_PRIO_COOP(7), 0, K_NO_WAIT);
	k_thread_name_set(&data->rx_thread, "cyw43_bt_rx");

	sbus_wifi_health("post-rxthread");

	LOG_INF("CYW43 BT HCI shared-bus opened");
	return 0;
}

static int cyw43_sbus_close(const struct device *dev)
{
	struct cyw43_sbus_data *data = dev->data;

	data->running = false;
	k_thread_join(&data->rx_thread, K_MSEC(1000));
	data->recv = NULL;

	whd_bus_bt_detach(data->whd_drv);
	LOG_INF("CYW43 BT HCI shared-bus closed");
	return 0;
}

static int cyw43_sbus_send(const struct device *dev, struct net_buf *buf)
{
	struct cyw43_sbus_data *data = dev->data;
	uint8_t pkt_type;
	int err;

	pkt_type = net_buf_pull_u8(buf);

	LOG_DBG("TX type=0x%02x len=%u", pkt_type, buf->len);

	err = sbus_hci_write(data, pkt_type, buf->data, buf->len);

	net_buf_unref(buf);

	return err;
}

static int cyw43_sbus_setup(const struct device *dev,
			     const struct bt_hci_setup_params *params)
{
	struct net_buf *buf;
	bt_addr_t *addr;
	int err;

	/* Send HCI_RESET */
	err = bt_hci_cmd_send_sync(BT_HCI_OP_RESET, NULL, NULL);
	if (err) {
		LOG_ERR("HCI_RESET failed: %d", err);
		return err;
	}

	/*
	 * Set BD address via Broadcom vendor command. The CYW43439 uses a
	 * hard-coded default address; override it to avoid duplicates.
	 * When params->public_addr is BT_ADDR_ANY, the host will switch
	 * to using a random address after this zeroes out the public one.
	 */
	buf = bt_hci_cmd_alloc(K_FOREVER);
	if (!buf) {
		LOG_ERR("Failed to allocate BD addr command buffer");
		return -ENOMEM;
	}

	addr = net_buf_add(buf, BT_HCI_VND_BD_ADDR_LEN);
	bt_addr_copy(addr, &params->public_addr);

	err = bt_hci_cmd_send_sync(BT_HCI_VND_OP_SET_BD_ADDR, buf, NULL);
	if (err) {
		LOG_ERR("Failed to set BD address: %d", err);
		return err;
	}

	return 0;
}

static int cyw43_sbus_init(const struct device *dev)
{
	ARG_UNUSED(dev);
	return 0;
}

static DEVICE_API(bt_hci, cyw43_sbus_api) = {
	.open = cyw43_sbus_open,
	.close = cyw43_sbus_close,
	.send = cyw43_sbus_send,
	.setup = cyw43_sbus_setup,
};

#define CYW43_SBUS_DEVICE_INIT(inst)						\
	static struct cyw43_sbus_data cyw43_sbus_data_##inst;			\
	DEVICE_DT_INST_DEFINE(inst, cyw43_sbus_init, NULL,			\
			      &cyw43_sbus_data_##inst, NULL,			\
			      POST_KERNEL, CONFIG_BT_CYW43_SBUS_INIT_PRIORITY,	\
			      &cyw43_sbus_api);

CYW43_SBUS_DEVICE_INIT(0)
