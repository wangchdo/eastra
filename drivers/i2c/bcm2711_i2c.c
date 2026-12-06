/*
 * Copyright (c) 2026 Chengdong Wang <wangcd91@gmail.com>
 * SPDX-License-Identifier: Apache-2.0
 */

/**
 * @file
 * @brief Broadcom BCM2711 BSC (Broadcom Serial Controller) I2C driver
 *
 * A small, self-contained master-mode I2C driver for the BSC
 * controllers (BSC0 on the hat side, BSC1 on the header, BSC2) that
 * plugs into the generic @ref i2c_driver_ops abstraction defined in
 * @c <eas/drivers/i2c.h>.
 *
 * Register walkthrough (BCM2711 ARM Peripherals manual, chapter 3;
 * all accesses MUST be 32-bit -- the QEMU model rejects smaller
 * sizes):
 *
 *   C     0x00  Control.  I2CEN(15) enable, INTR/INTT/INTD(10..8)
 *               IRQ enables, ST(7) start (one-shot: reads as 0),
 *               CLEAR(5:4), READ(0) transfer direction.
 *   S     0x04  Status.  CLKT(9) clock stretch, ERR(8) NACK seen,
 *               RXF(7) RX full, TXE(6) TX empty, RXD(5) RX has data,
 *               TXD(4) TX has space, RXR(3) needs read, TXW(2)
 *               needs write, DONE(1) transfer finished, TA(0)
 *               transfer active.  DONE/ERR/CLKT clear by writing 1.
 *   DLEN  0x08  Transfer length in bytes (16-bit).
 *   A     0x0C  7-bit slave address.
 *   FIFO  0x10  Data port.
 *   DIV   0x14  SCLK divider from the core clock.
 *   DEL   0x18  FEDL/REDL delays.
 *   CLKT  0x20  Clock-stretch timeout.
 *
 * Transaction model (this is the part the datasheet spreads over
 * several figures): every write to C with ST set (in the QEMU model
 * I2CEN alone also counts) begins a fresh transfer -- the controller
 * emits START, the address in A with the READ direction bit, then
 * clocks exactly DLEN bytes through FIFO.  Once DLEN has counted down
 * to zero it emits STOP and sets DONE.  So a transfer is:
 *
 *     write A, write DLEN, write C = I2CEN|ST|(READ),
 *     push/pop DLEN bytes through FIFO, poll DONE, check ERR.
 *
 * NACKs (no slave at the address, or a slave rejecting data) set
 * S.ERR; a zero-length transfer (DLEN=0) is the SMBus "Quick"
 * command, which is exactly an address probe: ACK -> DONE, NACK ->
 * ERR.
 *
 * QEMU model notes (hw/i2c/bcm2835_i2c.c): there is no hardware FIFO
 * (each FIFO access drives the bus directly) and no timing, so
 * transfers complete instantaneously; TXD/TXE never update, so a
 * driver that waits for them hangs -- only DONE/TA/RXD/ERR are
 * meaningful.  The interrupt line exists but is not routed to the
 * GIC on the raspi4b machine, hence the polled design.
 */

#include <errno.h>
#include <stddef.h>
#include <stdint.h>

#include <eas/config.h>
#include <eas/device.h>
#include <eas/drivers/i2c.h>
#include <sys_io.h>

#include "bcm2711_i2c_prv.h"

/* ---------------- register map (byte offsets) ---------------- */

#define REG_C    0x00 /* control                                    */
#define REG_S    0x04 /* status                                     */
#define REG_DLEN 0x08 /* transfer length                           */
#define REG_A    0x0C /* slave address                              */
#define REG_FIFO 0x10 /* data FIFO port                            */
#define REG_DIV  0x14 /* clock divider                              */
#define REG_DEL  0x18 /* data delays                                */
#define REG_CLKT 0x20 /* clock stretch timeout                     */

/* C bits */
#define C_I2CEN (1u << 15) /* controller enable                      */
#define C_ST    (1u << 7)  /* start transfer (one-shot)              */
#define C_READ  (1u << 0)  /* 1 = read transfer                      */

/* S bits */
#define S_CLKT (1u << 9)
#define S_ERR  (1u << 8) /* NACK received                            */
#define S_RXD  (1u << 5) /* RX FIFO has data                         */
#define S_DONE (1u << 1) /* transfer complete                        */
#define S_TA   (1u << 0) /* transfer active                          */

/* Bits cleared by writing 1 to S. */
#define S_W1C (S_CLKT | S_ERR | S_DONE)

/* Bound the busy-waits: the QEMU model completes instantly, but on
 * real silicon a stuck bus must not hang the shell thread. */
#define SPIN_LIMIT 1000000u

/* ---------------- accessors --------------------------------------- */

static inline const struct bcm2711_i2c_config *cfg_of(const struct device *dev)
{
	return (const struct bcm2711_i2c_config *)dev->config;
}

static inline uint32_t rd(const struct device *dev, unsigned reg)
{
	return sys_read32(cfg_of(dev)->base + reg);
}

static inline void wr(const struct device *dev, unsigned reg, uint32_t v)
{
	sys_write32(cfg_of(dev)->base + reg, v);
}

/* Wait until (reg & mask) == want; -ETIMEDOUT after SPIN_LIMIT reads. */
static int wait_for(const struct device *dev, unsigned reg, uint32_t mask, uint32_t want)
{
	for (unsigned spin = 0; spin < SPIN_LIMIT; spin++) {
		if ((rd(dev, reg) & mask) == want)
			return 0;
	}
	return -ETIMEDOUT;
}

/* ---------------- init -------------------------------------------- */

int bcm2711_i2c_device_init(struct device *dev)
{
	if (dev == NULL || cfg_of(dev) == NULL || cfg_of(dev)->base == 0)
		return -1;

	/* Disable the controller.  NOTE: on this model any C write
	 * containing ST *or* I2CEN starts a transfer, so never write
	 * I2CEN without a full A/DLEN setup in front of it -- plain 0
	 * is always safe. */
	wr(dev, REG_C, 0);

	/* Clear latched DONE/ERR/CLKT. */
	wr(dev, REG_S, S_W1C);

	dev->state = EAS_DEVICE_STATE_READY;
	return 0;
}

/* ---------------- ops --------------------------------------------- */

static int bcm2711_i2c_write(const struct device *dev, uint8_t addr, const uint8_t *buf, size_t len)
{
	int rc;

	/* No transfer may be in progress. */
	rc = wait_for(dev, REG_S, S_TA, 0);
	if (rc != 0)
		return rc;

	/* Program the transaction, then start it in one C write. */
	wr(dev, REG_A, addr);
	wr(dev, REG_DLEN, (uint32_t)len);
	wr(dev, REG_S, S_W1C);
	wr(dev, REG_C, C_I2CEN | C_ST); /* write direction: READ = 0 */

	for (size_t i = 0; i < len; i++)
		wr(dev, REG_FIFO, buf[i]);

	/* DLEN counting to zero triggers STOP + DONE. */
	rc = wait_for(dev, REG_S, S_DONE, S_DONE);
	if (rc != 0)
		return rc;

	return (rd(dev, REG_S) & S_ERR) ? -EIO : 0;
}

static int bcm2711_i2c_read(const struct device *dev, uint8_t addr, uint8_t *buf, size_t len)
{
	int rc = wait_for(dev, REG_S, S_TA, 0);
	if (rc != 0)
		return rc;

	wr(dev, REG_A, addr);
	wr(dev, REG_DLEN, (uint32_t)len);
	wr(dev, REG_S, S_W1C);
	wr(dev, REG_C, C_I2CEN | C_ST | C_READ);

	for (size_t i = 0; i < len; i++) {
		/* Poll RXD per byte: with a real FIFO this admits
		 * flow control; on the model the byte is simply
		 * already there. */
		rc = wait_for(dev, REG_S, S_RXD, S_RXD);
		if (rc != 0)
			return rc;
		buf[i] = (uint8_t)rd(dev, REG_FIFO);
	}

	rc = wait_for(dev, REG_S, S_DONE, S_DONE);
	if (rc != 0)
		return rc;

	return (rd(dev, REG_S) & S_ERR) ? -EIO : 0;
}

static int bcm2711_i2c_write_read(const struct device *dev, uint8_t addr, const uint8_t *wbuf,
				  size_t wlen, uint8_t *rbuf, size_t rlen)
{
	int rc = bcm2711_i2c_write(dev, addr, wbuf, wlen);
	if (rc != 0)
		return rc;
	return bcm2711_i2c_read(dev, addr, rbuf, rlen);
}

static int bcm2711_i2c_probe(const struct device *dev, uint8_t addr)
{
	int rc = wait_for(dev, REG_S, S_TA, 0);
	if (rc != 0)
		return rc;

	/* DLEN = 0: the model answers the address and immediately
	 * STOPs -- a one-instruction Quick probe. */
	wr(dev, REG_A, addr);
	wr(dev, REG_DLEN, 0);
	wr(dev, REG_S, S_W1C);
	wr(dev, REG_C, C_I2CEN | C_ST);

	rc = wait_for(dev, REG_S, S_DONE, S_DONE);
	if (rc != 0)
		return rc;

	return (rd(dev, REG_S) & S_ERR) ? -ENODEV : 0;
}

/* ---------------- ops table --------------------------------------- */

const struct i2c_driver_ops bcm2711_i2c_driver_ops = {
	.write = bcm2711_i2c_write,
	.read = bcm2711_i2c_read,
	.write_read = bcm2711_i2c_write_read,
	.probe = bcm2711_i2c_probe,
};
