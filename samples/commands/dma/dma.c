/*
 * Copyright (c) 2026 Chengdong Wang <wangcd91@gmail.com>
 * SPDX-License-Identifier: Apache-2.0
 */

/**
 * @file
 * @brief DMA sample -- memory copy and USART1 bulk TX
 *
 * Registers the 'dma' shell command with two demo transfers,
 * after the ALIENTEK Explorer DMA experiment:
 *
 *   dma        memory-to-memory: DMA2 copies a 4 KB pattern
 *              buffer and the completion callback (IRQ path)
 *              releases the wait; memcmp verifies the copy.
 *   dma uart   the official experiment: a 4 KB ASCII marquee is
 *              streamed out of USART1 by the DT-wired DMA stream
 *              while the command polls NDTR and prints progress --
 *              the KEY0 flow of the BSP demo.
 *
 * The working buffers live in the board's external SRAM (the
 * kernel heap is what internal RAM has left after .bss -- the net
 * stack needs it -- and 8 KB of demo buffers there starve it; the
 * 1 MB FSMC window is the right home, like the audio recording).
 *
 * The UART leg borrows the console transmitter: uart_tx_dma_start()
 * hands it to DMA between shell printks (the wiring is declared on
 * the usart DT node).
 */

#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include <eas/clock.h>
#include <eas/drivers/dma.h>
#include <eas/drivers/uart.h>
#include <eas/shell.h>
#include <eas/sys/printk.h>
#include <eas/thread.h>
#include <eas/compiler.h>

#include <generated/dt_devices.h>

/* DMA2 Stream0/any channel: the memory-to-memory leg (only DMA2
 * can read memory on the source side). */
#define M2M_STREAM 0u

/* The USART1 transmitter wiring from board.dts (dma = "dma2",
 * tx-stream = <7>): uart_tx_dma_start() drives it; the progress
 * poll below watches the same stream. */
#define UART_TX_STREAM 7u

#define M2M_LEN       4096u
#define SEND_BUF_SIZE 4096u

/* Working buffers in the external FSMC SRAM, placed there by the
 * linker (.ext_ram; the board's bring-up configures the
 * controller before anything runs).  Internal RAM's leftover is
 * precious and the heap now lives in the CCM -- 8 KB of demo
 * buffers belong in the megabyte window. */
static uint8_t m2m_src[M2M_LEN] EAS_EXT_RAM;
static uint8_t m2m_dst[M2M_LEN] EAS_EXT_RAM;
static char sendbuf[SEND_BUF_SIZE] EAS_EXT_RAM;

static volatile bool m2m_done;

static void m2m_cb(const struct device *dev, uint8_t stream, int status, void *user_data)
{
	(void)dev;
	(void)stream;
	(void)user_data;

	m2m_done = (status == 0);
}

/* The marquee text of the official demo, repeated to SEND_BUF_SIZE
 * with CR/LF framing like the BSP's SEND_BUF fill loop. */
static const char marquee[] = "DMA DATA: eastra dma_stm32 memory-to-peripheral demo\r\n";

static void fill_sendbuf(char *sendbuf)
{
	unsigned k = 0, mask = 0;

	for (unsigned i = 0; i < SEND_BUF_SIZE; i++) {
		if (k >= sizeof(marquee) - 1u) {
			if (mask) {
				sendbuf[i] = '\n';
				k = 0;
			} else {
				sendbuf[i] = '\r';
				mask = 1;
			}
		} else {
			mask = 0;
			sendbuf[i] = marquee[k++];
		}
	}
}

static void dma_m2m_cmd(void)
{
	struct dma_config cfg = {
		.callback = m2m_cb,
		.direction = DMA_MEM_TO_MEM,
		.channel = 0,
		.priority = 1,
		.mem_inc = true,
		.dev_inc = true,
		.mem_width = DMA_WIDTH_BYTE,
		.dev_width = DMA_WIDTH_BYTE,
	};

	for (unsigned i = 0; i < M2M_LEN; i++)
		m2m_src[i] = (uint8_t)(i * 7u + 3u);
	memset(m2m_dst, 0, M2M_LEN);
	m2m_done = false;

	int rc = dma_config(DT_DMA2, M2M_STREAM, &cfg);

	if (rc != 0) {
		printk("dma: config failed (%d)\n", rc);
		return;
	}

	eas_tick_t t0 = eas_tick_get();

	rc = dma_start(DT_DMA2, M2M_STREAM, (uintptr_t)m2m_src, (uintptr_t)m2m_dst, M2M_LEN);
	if (rc != 0) {
		printk("dma: start failed (%d)\n", rc);
		return;
	}

	/* The callback (IRQ context) ends the wait. */
	for (uint32_t waited = 0; waited < 1000u && !m2m_done; waited += 5u)
		eas_thread_sleep(5);

	if (!m2m_done) {
		printk("dma: m2m timed out\n");
		dma_stop(DT_DMA2, M2M_STREAM);
		return;
	}

	eas_tick_t dt = eas_tick_get() - t0;

	if (memcmp(m2m_src, m2m_dst, M2M_LEN) != 0) {
		printk("dma: m2m copy VERIFY FAILED\n");
		return;
	}
	printk("dma: m2m %u bytes copied+verified in %u ticks (irq callback)\n", M2M_LEN,
	       (unsigned)dt);
}

static void dma_uart_cmd(void)
{
	static bool filled;

	if (!filled) {
		fill_sendbuf(sendbuf);
		filled = true;
	}

	/* Announce before arming: once the marquee owns the
	 * transmitter, any printk interleaves with it. */
	printk("\ndma: uart marquee streaming %u bytes...\n", SEND_BUF_SIZE);

	int rc = uart_tx_dma_start(DT_USART1, sendbuf, SEND_BUF_SIZE);

	if (rc != 0) {
		printk("dma: uart start failed (%d)\n", rc);
		return;
	}

	/* Progress loop of the official demo: watch NDTR drain on the
	 * wired stream.  No printk while it runs -- the marquee owns
	 * the transmitter; reporting waits for completion. */
	struct dma_status st;
	unsigned max_pct = 0;

	for (;;) {
		if (dma_get_status(DT_DMA2, UART_TX_STREAM, &st) != 0)
			break;

		unsigned pct = (unsigned)(SEND_BUF_SIZE - st.pending_length) * 100u / SEND_BUF_SIZE;

		if (pct > max_pct)
			max_pct = pct;
		if (!st.busy && st.pending_length == 0u)
			break;
	}

	uart_tx_dma_stop(DT_USART1);
	printk("dma: uart marquee done (drained to %u%%)\n", max_pct);
}

static void dma_cmd(struct eas_shell_cmd *self, uint32_t argc, char *argv[])
{
	(void)self;

	if (argc >= 2u && strcmp(argv[1], "uart") == 0) {
		dma_uart_cmd();
		return;
	}
	dma_m2m_cmd();
}

EAS_SHELL_CMD_ADD(dma, dma_cmd, "dma [uart]: m2m copy+verify / USART1 marquee");
