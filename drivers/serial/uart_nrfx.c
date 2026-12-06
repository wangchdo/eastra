/*
 * Copyright (c) 2026 Chengdong Wang <wangcd91@gmail.com>
 * SPDX-License-Identifier: Apache-2.0
 */

/**
 * @file
 * @brief Nordic nRF UARTE driver
 *
 * A small, self-contained driver for the nRF UARTE block (the
 * EasyDMA UART; register set of the nRF5340 -- whose event and
 * INTEN layout differs from the nRF52's) that plugs into the
 * generic @ref uart_driver_ops abstraction defined in
 * @c <eas/drivers/uart.h>.
 *
 * Register walkthrough (nRF5340 PS 6.33; every register is 32-bit,
 * byte offsets from the instance base -- UARTE0 at 0x50008000):
 *
 *   TASKS_STARTRX/STOPRX  0x000/0x004  receiver start/stop
 *   TASKS_STARTTX/STOPTX  0x008/0x00C  transmitter start/stop
 *   EVENTS_RXDRDY         0x108  a byte landed in the RXD buffer
 *   EVENTS_ENDRX          0x110  RXD.MAXCNT bytes received
 *   EVENTS_ENDTX          0x120  TXD.MAXCNT bytes handed to the
 *                                shift register
 *   EVENTS_ERROR          0x124  line error (ERRORSRC latches why)
 *   EVENTS_RXTO           0x144  receiver stopped after STOPRX
 *   SHORTS                0x200  ENDRX_STARTRX (bit 5): restart the
 *                                RX capture into the same buffer
 *                                automatically -- the DMA never
 *                                idles between bytes
 *   INTENSET/INTENCLR     0x304/0x308  RXDRDY = bit 2, ENDRX = 4,
 *                                ENDTX = 8, ERROR = 9 (nRF53
 *                                numbering -- NOT the nRF52's)
 *   ERRORSRC              0x480  OVERRUN/PARITY/FRAMING/BREAK
 *   ENABLE                0x500  8 = enabled
 *   PSEL.TXD/RXD/RTS/CTS  0x50C/0x514/0x508/0x510  pin routing;
 *                                bit 31 set = disconnected
 *   BAUDRATE              0x524  fixed-point generator value
 *   RXD.PTR/MAXCNT/AMOUNT 0x534/0x538/0x53C  RX EasyDMA channel
 *   TXD.PTR/MAXCNT/AMOUNT 0x544/0x548/0x54C  TX EasyDMA channel
 *   CONFIG                0x56C  HWFC (bit 0), parity, stop bits
 *
 * Data paths:
 *
 *   - TX: the stream model feeds whole buffers from the ISR, so the
 *     driver stages them into a private RAM buffer and lets
 *     EasyDMA stream it; ENDTX marks the chunk drained (the event
 *     fires per byte handed to the shift register -- the line may
 *     still be shifting the tail, which is the same "TX holding
 *     register empty" semantics the STM32 driver models with TXE).
 *
 *   - RX: a one-byte EasyDMA buffer plus the ENDRX_STARTRX shortcut
 *     keeps the receiver capturing forever; RXDRDY interrupts move
 *     each byte into a software ring before the line can overwrite
 *     the capture buffer.  Polled and interrupt consumers drain the
 *     same ring.
 *
 * Pin muxing belongs to this driver (PSEL routing is per-pin inside
 * the peripheral; the GPIO banks only supply the electrical config
 * through PIN_CNF), so boards carry no pinctrl groups.
 *
 * The driver registers its ISR inside the device.init hook (the ISR
 * receives the device pointer).
 */

#include <errno.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include <eas/arch.h>
#include <eas/config.h>
#include <eas/device.h>
#include <eas/drivers/uart.h>
#include <eas/irq.h>
#include <sys_io.h>
#include "uart_nrfx_prv.h"

/* ---------------- bits --------------------------------------------- */

#define UARTE_TASKS_STARTRX 0x000u
#define UARTE_TASKS_STOPRX  0x004u
#define UARTE_TASKS_STARTTX 0x008u

#define UARTE_EVENTS_RXDRDY 0x108u
#define UARTE_EVENTS_ENDRX  0x110u
#define UARTE_EVENTS_ENDTX  0x120u
#define UARTE_EVENTS_ERROR  0x124u
#define UARTE_EVENTS_RXTO   0x144u

#define UARTE_SHORTS               0x200u
#define UARTE_SHORTS_ENDRX_STARTRX (1u << 5)

#define UARTE_INTENSET     0x304u
#define UARTE_INTENCLR     0x308u
#define UARTE_INTEN_RXDRDY (1u << 2)
#define UARTE_INTEN_ENDTX  (1u << 8)
#define UARTE_INTEN_ERROR  (1u << 9)

#define UARTE_ERRORSRC 0x480u
/* OVERRUN | PARITY | FRAMING | BREAK: write-one-to-clear all. */
#define UARTE_ERRORSRC_ALL 0xFu

#define UARTE_ENABLE         0x500u
#define UARTE_ENABLE_ENABLED 8u

#define UARTE_PSEL_RTS          0x508u
#define UARTE_PSEL_TXD          0x50Cu
#define UARTE_PSEL_CTS          0x510u
#define UARTE_PSEL_RXD          0x514u
#define UARTE_PSEL_DISCONNECTED 0xFFFFFFFFu

#define UARTE_BAUDRATE 0x524u

#define UARTE_RXD_PTR    0x534u
#define UARTE_RXD_MAXCNT 0x538u
#define UARTE_RXD_AMOUNT 0x53Cu

#define UARTE_TXD_PTR    0x544u
#define UARTE_TXD_MAXCNT 0x548u

#define UARTE_CONFIG      0x56Cu
#define UARTE_CONFIG_HWFC (1u << 0)

/* GPIO banks (PIN_CNF at +0x200 + 4 * pin): the electrical half of
 * the pin mux.  DIR bit 0, INPUT buffer bit 1, PULL bits 2..3
 * (0 none, 1 pulldown, 3 pullup). */
#define NRF_P0_BASE             0x50842500u
#define NRF_P1_BASE             0x50842800u
#define GPIO_PIN_CNF            0x200u
#define GPIO_PIN_CNF_DIR        (1u << 0)
#define GPIO_PIN_CNF_INPUT_BUFF (1u << 1)
#define GPIO_PIN_CNF_PULL_UP    (3u << 2)

/* ---------------- helpers ----------------------------------------- */

#define UART_NRFX_BAUD_COUNT (sizeof(uart_nrfx_baud_table) / sizeof(uart_nrfx_baud_table[0]))

static const struct uart_nrfx_config *cfg_of(const struct device *dev)
{
	return (const struct uart_nrfx_config *)dev->config;
}

static inline struct uart_nrfx_data *data_of(const struct device *dev)
{
	return (struct uart_nrfx_data *)dev->data;
}

static inline uint32_t rd(const struct device *dev, unsigned reg)
{
	return sys_read32(cfg_of(dev)->base + reg);
}

static inline void wr(const struct device *dev, unsigned reg, uint32_t v)
{
	sys_write32(cfg_of(dev)->base + reg, v);
}

static inline void task(const struct device *dev, unsigned reg)
{
	wr(dev, reg, 1);
}

static inline void event_clear(const struct device *dev, unsigned reg)
{
	wr(dev, reg, 0);
}

static inline bool event_check(const struct device *dev, unsigned reg)
{
	return rd(dev, reg) != 0;
}

/** Global nRF pin -> (port, PSEL encoding: pin | port << 5). */
static uint32_t pin_psel(int pin)
{
	unsigned port = (unsigned)pin / 32u;
	unsigned num = (unsigned)pin % 32u;

	return (uint32_t)num | (port << 5);
}

/** PIN_CNF address of a global nRF pin. */
static inline uintptr_t pin_cnf_addr(int pin)
{
	uintptr_t bank = ((unsigned)pin / 32u) != 0u ? NRF_P1_BASE : NRF_P0_BASE;

	return bank + GPIO_PIN_CNF + 4u * ((unsigned)pin % 32u);
}

/** Baud-rate generator values (nRF5340 PS 6.33.1).  115200 carries
 *  the widely used high-accuracy encoding (+0.2%, matching the
 *  DK's VCOM and every USB-serial bridge); the others are the
 *  nominal table values. */
static const struct {
	uint32_t baud;
	uint32_t reg;
} uart_nrfx_baud_table[] = {
	{9600, 0x00275000u},   {19200, 0x004EA000u},  {38400, 0x009D5000u},
	{57600, 0x00EBF000u},  {115200, 0x01D7E000u}, {230400, 0x03AFB000u},
	{460800, 0x075F7000u}, {921600, 0x0EBEDFA4u}, {1000000, 0x10000000u},
};

static uint32_t baud_reg(uint32_t baud)
{
	size_t best = 4; /* fallback: the 115200 entry */
	uint32_t err = 0xFFFFFFFFu;

	for (size_t i = 0; i < UART_NRFX_BAUD_COUNT; i++) {
		uint32_t other = uart_nrfx_baud_table[i].baud;
		uint32_t diff = other > baud ? other - baud : baud - other;

		if (diff < err) {
			err = diff;
			best = i;
		}
	}
	return uart_nrfx_baud_table[best].reg;
}

/* ---------------- RX latch ring ----------------------------------- */

static void rx_ring_push(struct uart_nrfx_data *d, uint8_t byte)
{
	uint8_t next = (uint8_t)((d->rx_head + 1u) % UART_NRFX_RX_RING);

	if (next == d->rx_tail)
		/* full: drop (the consumer stalled longer than
		 * UART_NRFX_RX_RING byte times) */
		return;
	d->rx_ring[d->rx_head] = byte;
	d->rx_head = next;
}

static int rx_ring_drain(struct uart_nrfx_data *d, uint8_t *buf, int size)
{
	int got = 0;

	while (got < size && d->rx_tail != d->rx_head) {
		buf[got++] = d->rx_ring[d->rx_tail];
		d->rx_tail = (uint8_t)((d->rx_tail + 1u) % UART_NRFX_RX_RING);
	}
	return got;
}

/* ---------------- TX plumbing -------------------------------------- */

/**
 * Arm one DMA chunk from the driver staging buffer.  Caller holds
 * the IRQ lock discipline (ISR context, or a masked kick).
 */
static void tx_arm(const struct device *dev, const uint8_t *buf, uint32_t len)
{
	event_clear(dev, UARTE_EVENTS_ENDTX);
	wr(dev, UARTE_TXD_PTR, (uintptr_t)buf);
	wr(dev, UARTE_TXD_MAXCNT, len);
	task(dev, UARTE_TASKS_STARTTX);
	wr(dev, UARTE_INTENSET, UARTE_INTEN_ENDTX);
}

/**
 * Retire an in-flight TX chunk without any interrupt help -- the
 * polled path (early boot banner, fault dumps with IRQs masked)
 * cannot wait for the ENDTX ISR, it must consume the event itself.
 */
static void tx_finish_polled(const struct device *dev)
{
	struct uart_nrfx_data *d = data_of(dev);

	if (!d->tx_busy)
		return;
	while (!event_check(dev, UARTE_EVENTS_ENDTX))
		;
	event_clear(dev, UARTE_EVENTS_ENDTX);
	d->tx_busy = false;
}

/* ---------------- ops --------------------------------------------- */

static void uart_nrfx_irq_entry(int irq, void *arg);

int uart_nrfx_device_init(struct device *dev)
{
	const struct uart_nrfx_config *cfg = cfg_of(dev);
	struct uart_nrfx_data *d = data_of(dev);

	if (dev == NULL || cfg == NULL || cfg->base == 0 || cfg->baudrate == 0 || cfg->tx_pin < 0 ||
	    cfg->rx_pin < 0 || cfg->irq == 0)
		return -1;

	/* Program the line with the peripheral disabled. */
	wr(dev, UARTE_ENABLE, 0);

	/* PSEL routing: the peripheral claims its pins here (bit 31
	 * set = disconnected).  RTS/CTS wire up hardware flow control
	 * only when both are given. */
	wr(dev, UARTE_PSEL_TXD, pin_psel(cfg->tx_pin));
	wr(dev, UARTE_PSEL_RXD, pin_psel(cfg->rx_pin));
	if (cfg->rts_pin >= 0 && cfg->cts_pin >= 0) {
		wr(dev, UARTE_PSEL_RTS, pin_psel(cfg->rts_pin));
		wr(dev, UARTE_PSEL_CTS, pin_psel(cfg->cts_pin));
		wr(dev, UARTE_CONFIG, UARTE_CONFIG_HWFC);
	} else {
		wr(dev, UARTE_PSEL_RTS, UARTE_PSEL_DISCONNECTED);
		wr(dev, UARTE_PSEL_CTS, UARTE_PSEL_DISCONNECTED);
		wr(dev, UARTE_CONFIG, 0);
	}

	/* Electrical config through the GPIO banks: TX drives the
	 * line (input buffer disconnected), RX samples it with a
	 * pull-up (the DK routes the VCOM through a level shifter
	 * that idles high).  PSEL overrides the routing, but the
	 * pads still obey PIN_CNF. */
	sys_write32(pin_cnf_addr(cfg->tx_pin), GPIO_PIN_CNF_DIR | GPIO_PIN_CNF_INPUT_BUFF);
	sys_write32(pin_cnf_addr(cfg->rx_pin), GPIO_PIN_CNF_PULL_UP);

	wr(dev, UARTE_BAUDRATE, baud_reg(cfg->baudrate));

	/* Clear everything latched from a previous life. */
	event_clear(dev, UARTE_EVENTS_RXDRDY);
	event_clear(dev, UARTE_EVENTS_ENDRX);
	event_clear(dev, UARTE_EVENTS_ENDTX);
	event_clear(dev, UARTE_EVENTS_ERROR);
	event_clear(dev, UARTE_EVENTS_RXTO);
	wr(dev, UARTE_ERRORSRC, UARTE_ERRORSRC_ALL);
	wr(dev, UARTE_INTENCLR, ~0u);

	/* RX capture: a one-byte EasyDMA buffer that restarts itself
	 * (ENDRX_STARTRX), so the receiver never idles between
	 * bytes; RXDRDY interrupts move each byte into the software
	 * ring.  STARTRX must come after the peripheral is enabled:
	 * with ENABLE=0 tasks are ignored, and the receiver would
	 * never start at all -- the RX line stays dead while TX,
	 * armed later from the enabled state, works (observed on the
	 * nRF5340 DK). */
	d->rx_head = 0;
	d->rx_tail = 0;
	d->tx_busy = false;
	wr(dev, UARTE_RXD_PTR, (uintptr_t)&d->rx_byte);
	wr(dev, UARTE_RXD_MAXCNT, 1);
	wr(dev, UARTE_SHORTS, UARTE_SHORTS_ENDRX_STARTRX);

	wr(dev, UARTE_ENABLE, UARTE_ENABLE_ENABLED);
	task(dev, UARTE_TASKS_STARTRX);
	wr(dev, UARTE_INTENSET, UARTE_INTEN_RXDRDY | UARTE_INTEN_ERROR);

	dev->state = EAS_DEVICE_STATE_READY;

	eas_irq_connect(cfg->irq, 1, uart_nrfx_irq_entry, dev);

	return 0;
}

static void uart_nrfx_poll_send(const struct device *dev, unsigned char c)
{
	uint8_t b = c;
	unsigned int key;

	/* The whole byte-bang runs with interrupts masked: with no
	 * console callback registered yet (the boot banner, fault
	 * dumps), the ISR consumes ENDTX itself -- an unmasked wait
	 * races it for the event and hangs on the first banner byte
	 * (observed on the nRF5340 DK).  In trap context the priority
	 * already blocks the ISR; the lock is a harmless no-op there. */
	key = arch_irq_lock();

	tx_finish_polled(dev);

	/* One byte through the DMA engine, waited out inline: the
	 * UARTE has no bypass data register, EasyDMA from the (RAM)
	 * local is the only way in. */
	tx_arm(dev, &b, 1u);
	while (!event_check(dev, UARTE_EVENTS_ENDTX))
		;
	event_clear(dev, UARTE_EVENTS_ENDTX);

	arch_irq_restore(key);
}

static int uart_nrfx_poll_recv(const struct device *dev, unsigned char *c)
{
	return rx_ring_drain(data_of(dev), c, 1) == 1 ? 0 : -1;
}

static int uart_nrfx_irq_sendbuf(const struct device *dev, const uint8_t *tx, int size)
{
	struct uart_nrfx_data *d = data_of(dev);
	uint32_t n;

	if (size <= 0 || d->tx_busy)
		return 0;

	n = (uint32_t)size > UART_NRFX_TX_CHUNK ? UART_NRFX_TX_CHUNK : (uint32_t)size;
	for (uint32_t i = 0; i < n; i++)
		d->tx_stage[i] = tx[i];

	tx_arm(dev, d->tx_stage, n);
	d->tx_busy = true;
	return (int)n;
}

static int uart_nrfx_irq_recvbuf(const struct device *dev, uint8_t *rx, int size)
{
	if (size <= 0)
		return 0;
	return rx_ring_drain(data_of(dev), rx, size);
}

static void uart_nrfx_irq_tx_enable(const struct device *dev, bool enable)
{
	struct uart_nrfx_data *d = data_of(dev);

	if (!enable)
		/* the ENDTX interrupt stays armed while a chunk
		 * streams; there is no level to gate (an empty
		 * drain turn simply finds nothing to send) */
		return;

	/* Emulate the level-triggered "TX holding register empty"
	 * interrupt the stream model expects: with the transmitter
	 * idle, run the drain path synchronously under the IRQ lock
	 * -- ISR semantics without a hardware edge to wait for.  A
	 * busy transmitter re-fires through ENDTX on its own. */
	if (!d->tx_busy && d->cb) {
		unsigned int key = arch_irq_lock();

		d->cb(dev, d->user_data);
		arch_irq_restore(key);
	}
}

static int uart_nrfx_irq_tx_ready(const struct device *dev)
{
	return data_of(dev)->tx_busy ? 0 : 1;
}

static void uart_nrfx_irq_rx_enable(const struct device *dev, bool enable)
{
	/* The RXDRDY interrupt is armed from init (the ISR owns the
	 * capture-buffer turnaround); the stream's gate only ever
	 * wants it OFF in polled-RX builds, where it stays on so the
	 * latch ring keeps filling.  Nothing to do in either case. */
	(void)dev;
	(void)enable;
}

static int uart_nrfx_irq_rx_ready(const struct device *dev)
{
	return data_of(dev)->rx_tail != data_of(dev)->rx_head ? 1 : 0;
}

static void uart_nrfx_irq_update(const struct device *dev)
{
	struct uart_nrfx_data *d = data_of(dev);

	/* Retire the events the ISR funnel latched: ENDTX releases
	 * the transmitter, ERROR latches its reason into ERRORSRC.
	 * RXDRDY/ENDRX were already consumed by the entry. */
	if (event_check(dev, UARTE_EVENTS_ENDTX)) {
		event_clear(dev, UARTE_EVENTS_ENDTX);
		d->tx_busy = false;
	}
	if (event_check(dev, UARTE_EVENTS_ERROR)) {
		event_clear(dev, UARTE_EVENTS_ERROR);
		wr(dev, UARTE_ERRORSRC, UARTE_ERRORSRC_ALL);
	}
}

static int uart_nrfx_irq_callback_set(const struct device *dev, uart_irq_callback_t cb,
				      void *user_data)
{
	struct uart_nrfx_data *d = data_of(dev);

	if (d == NULL)
		return -ENOSYS;
	d->cb = cb;
	d->user_data = user_data;
	return 0;
}

/** Same latch ring, exposed through the polled-DMA drain hook the
 *  stream uses in CONSOLE_RX_POLL builds: nothing is lost however
 *  the reader polls. */
static int uart_nrfx_rx_dma_poll(const struct device *dev, uint8_t *buf, int size)
{
	if (buf == NULL || size <= 0)
		return -EINVAL;
	return rx_ring_drain(data_of(dev), buf, size);
}

/* ---------------- ops table --------------------------------------- */

const struct uart_driver_ops uart_nrfx_driver_ops = {
	.poll_send = uart_nrfx_poll_send,
	.poll_recv = uart_nrfx_poll_recv,
	.irq_sendbuf = uart_nrfx_irq_sendbuf,
	.irq_recvbuf = uart_nrfx_irq_recvbuf,
	.irq_tx_enable = uart_nrfx_irq_tx_enable,
	.irq_tx_ready = uart_nrfx_irq_tx_ready,
	.irq_rx_enable = uart_nrfx_irq_rx_enable,
	.irq_rx_ready = uart_nrfx_irq_rx_ready,
	.irq_update = uart_nrfx_irq_update,
	.irq_callback_set = uart_nrfx_irq_callback_set,
	.rx_dma_poll = uart_nrfx_rx_dma_poll,
};

/* ---------------- IRQ entry --------------------------------------- */

static void uart_nrfx_irq_entry(int irq, void *arg)
{
	const struct device *dev = arg;
	struct uart_nrfx_data *d;

	(void)irq;
	if (dev == NULL)
		return;
	d = data_of(dev);

	/* Consume the RX events before the callback drains the ring:
	 * RXDRDY means the capture buffer holds one byte (the
	 * ENDRX_STARTRX shortcut has already re-armed it). */
	if (event_check(dev, UARTE_EVENTS_RXDRDY)) {
		event_clear(dev, UARTE_EVENTS_RXDRDY);
		if (rd(dev, UARTE_RXD_AMOUNT) == 1u)
			rx_ring_push(d, d->rx_byte);
	}
	if (event_check(dev, UARTE_EVENTS_ENDRX))
		event_clear(dev, UARTE_EVENTS_ENDRX);
	if (event_check(dev, UARTE_EVENTS_RXTO))
		event_clear(dev, UARTE_EVENTS_RXTO);

	if (d->cb)
		d->cb(dev, d->user_data);

	/* Without a consumer registered there is nobody to run the
	 * ENDTX bookkeeping through irq_update(); do the minimal
	 * clear here so a completed chunk cannot latch the line
	 * forever. */
	if (!d->cb) {
		if (event_check(dev, UARTE_EVENTS_ENDTX)) {
			event_clear(dev, UARTE_EVENTS_ENDTX);
			d->tx_busy = false;
		}
		if (event_check(dev, UARTE_EVENTS_ERROR)) {
			event_clear(dev, UARTE_EVENTS_ERROR);
			wr(dev, UARTE_ERRORSRC, UARTE_ERRORSRC_ALL);
		}
	}
}
