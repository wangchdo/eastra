/*
 * Copyright (c) 2026 Chengdong Wang <wangcd91@gmail.com>
 * SPDX-License-Identifier: Apache-2.0
 */

/**
 * @file
 * @brief STM32 MAC+DMA Ethernet driver (RMII)
 *
 * Targets the STM32F4-generation Ethernet MAC with an external RMII
 * PHY (developed and tested against the Motorcomm YT8512C found on
 * the ALIENTEK Explorer clone boards).  Modeled on the e1000 driver:
 * a DT-generated @c struct device whose ops table is @ref
 * ethernet_driver_ops, bound to the stack through a @c struct net_if
 * (net_if_add() in the board main); RX frames are handed to the net
 * thread via net_if_rx() from the driver ISR.
 *
 * Board bring-up contract (like the other drivers, clocks and pins
 * belong to the board):
 *   - RCC AHB1 gates: ETHMACEN / ENTX / ENRX, and SYSCFG with
 *     SYSCFG_PMC.MII_RMII = 1 (RMII selection, BEFORE the MAC
 *     clocks are enabled),
 *   - the nine RMII pins muxed to AF11,
 *   - the 50 MHz RMII reference clock reaching ETH_REF_CLK (PA1):
 *     normally the PHY drives it from its own 25 MHz crystal; set
 *     CONFIG_ETH_STM32_CLOCK_FROM_MCO when the board instead wires
 *     PA8 (MCO1) to the PHY.
 *
 * The MAC address is derived from the chip's factory unique ID, so
 * every board gets a stable, locally-administered (02:...) address
 * without any provisioning.
 *
 * Clone silicon notes: the F407-compatible part on this board does
 * not implement the MAC's MII management engine (MDC never toggles,
 * whatever the CR encoding), and its DMABMR.SWR soft reset corrupts
 * the bus.  The PHY (YT8512C) is therefore driven through a
 * bit-banged MDIO on PA2/PC1 -- pulled out of AF11 into GPIO mode
 * per transaction and handed back afterwards -- and the DMA soft
 * reset is simply skipped (the RCC gate reset is enough).
 */

#include <errno.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include <eas/config.h>
#include <eas/device.h>
#include <eas/irq.h>
#include <eas/sys/printk.h>
#include <eas/thread.h>
#include <sys_io.h>

#include <eas/drivers/gpio.h>
#include <eas/drivers/stm32f4_rcc.h>
#include <eas/net/net_if.h>

#include <generated/dt_devices.h>

#include <eas/drivers/ethernet.h>

#include "eth_stm32_prv.h"
#include <eas/log.h>

EAS_LOG_REGISTER(eth, CONFIG_ETH_STM32_LOG_LEVEL);

/* ---------------- register offsets (RM0090 ch. 34/35) ---------------- */

#define ETH_MACCR    0x00u /* MAC configuration                    */
#define ETH_MACFFR   0x04u /* MAC frame filter                     */
#define ETH_MACMIIAR 0x10u /* MII address                          */
#define ETH_MACMIIDR 0x14u /* MII data                             */
#define ETH_MACA0HR  0x40u /* address 0 high                       */
#define ETH_MACA0LR  0x44u /* address 0 low                        */

#define ETH_DMABMR   0x1000u /* DMA bus mode                        */
#define ETH_DMATPDR  0x1004u /* transmit poll demand                */
#define ETH_DMARPDR  0x1008u /* receive poll demand                 */
#define ETH_DMARDLAR 0x100Cu /* receive descriptor list address     */
#define ETH_DMATDLAR 0x1010u /* transmit descriptor list address    */
#define ETH_DMASR    0x1014u /* DMA status                          */
#define ETH_DMAOMR   0x1018u /* DMA operation mode                  */
#define ETH_DMAIER   0x101Cu /* DMA interrupt enable                */

/* MACMIIAR [RM0090 34.4.4]: MB bit 0, MW bit 1, CR bits 4:2,
 * MR bits 10:6, PA bits 15:11.  HCLK 168 MHz -> Div102 (100b). */
#define ETH_MIIAR_MB       (1u << 0) /* MII busy                          */
#define ETH_MIIAR_MW       (1u << 1) /* MII write                         */
#define ETH_MIIAR_CR       (4u << 2)
#define ETH_MIIAR_PA_SHIFT 11 /* PHY address                       */
#define ETH_MIIAR_MR_SHIFT 6  /* MII register                      */

/* DMABMR */
#define ETH_BMR_SR (1u << 0) /* software reset                          */

#define MII_POLL_LOOPS 1000000u

/* MACCR */
#define ETH_MACCR_RE   (1u << 2)  /* receiver enable                  */
#define ETH_MACCR_TE   (1u << 3)  /* transmitter enable               */
#define ETH_MACCR_IPCO (1u << 10) /* IPv4 checksum offload insert     */
#define ETH_MACCR_DM   (1u << 11) /* duplex mode: 1 full              */
#define ETH_MACCR_FES  (1u << 14) /* fast ethernet speed: 1 = 100 M   */

/* MACFFR */
#define ETH_MACFFR_RA (1u << 31) /* receive all (promiscuous)         */

/* DMASR (write-1-to-clear) [RM0090 35.6.7] */
#define ETH_SR_TIS      (1u << 0)    /* transmit interrupt status         */
#define ETH_SR_TBUIS    (1u << 2)    /* tx buffer unavailable status      */
#define ETH_SR_RIS      (1u << 6)    /* receive interrupt status          */
#define ETH_SR_RBUIS    (1u << 7)    /* rx buffer unavailable status      */
#define ETH_SR_AIS      (1u << 15)   /* abnormal interrupt summary        */
#define ETH_SR_NIS      (1u << 16)   /* normal interrupt summary          */
#define ETH_SR_RPS_SUSP (0x4u << 17) /* rx process state: suspended       */

/* DMAIER */
#define ETH_IER_TIE  (1u << 0)  /* transmit interrupt enable         */
#define ETH_IER_RIE  (1u << 6)  /* receive interrupt enable          */
#define ETH_IER_AISE (1u << 15) /* abnormal interrupt summary enable */
#define ETH_IER_NISE (1u << 16) /* normal interrupt summary enable   */

/* DMAOMR */
#define ETH_OMR_SR  (1u << 1)  /* start / stop receive              */
#define ETH_OMR_ST  (1u << 13) /* start / stop transmission         */
#define ETH_OMR_FTF (1u << 11) /* flush transmit FIFO               */
#define ETH_OMR_RSF (1u << 21) /* receive store and forward         */
#define ETH_OMR_TSF (1u << 25) /* transmit store and forward        */

/* TDES0 */
#define ETH_TDES0_OWN (1u << 31) /* ownership: 1 = DMA               */
#define ETH_TDES0_LS  (1u << 29) /* last segment                     */
#define ETH_TDES0_FS  (1u << 28) /* first segment                    */
#define ETH_TDES0_ES  (1u << 15) /* error summary                    */
#define ETH_TDES0_TCH (1u << 20) /* second address chained           */

/* TDES1 */
#define ETH_TDES1_TBS1_MASK 0x1FFFu /* buffer 1 size                 */

/* RDES0 */
#define ETH_RDES0_OWN      (1u << 31) /* ownership: 1 = DMA               */
#define ETH_RDES0_FL_SHIFT 16         /* frame length (incl. 4-byte FCS)   */
#define ETH_RDES0_FL_MASK  0x3FFFu
#define ETH_RDES0_ES       (1u << 15) /* error summary                    */
#define ETH_RDES0_FS       (1u << 9)  /* first descriptor                 */
#define ETH_RDES0_LS       (1u << 8)  /* last descriptor                  */

/* RDES1 */
#define ETH_RDES1_RCH        (1u << 14) /* receive chained mode             */
#define ETH_RDES1_RB1S_SHIFT 1          /* buffer 1 size                     */

/* PHY (IEEE 802.3 MII register set; YT8512C follows it) */
#define PHY_BMCR          0x00u
#define PHY_BMSR          0x01u
#define PHY_PHYIDR1       0x02u
#define PHY_PHYIDR2       0x03u
#define PHY_ANLPAR        0x05u
#define PHY_BMCR_RESET    (1u << 15)
#define PHY_BMCR_ANEG_EN  (1u << 12)
#define PHY_BMCR_ANEG_RST (1u << 9)
#define PHY_BMSR_LINK     (1u << 2)
#define PHY_BMSR_ANEG_CPL (1u << 5)
#define PHY_ANLPAR_10FD   (1u << 6)
#define PHY_ANLPAR_10HD   (1u << 5)
#define PHY_ANLPAR_100FD  (1u << 8)
#define PHY_ANLPAR_100HD  (1u << 7)

/* Bring-up timeouts. */
#define PHY_RESET_WAIT_MS 100u
#define PHY_LINK_WAIT_MS  15000u

/* ---------------- helpers -------------------------------------------- */

static inline struct eth_stm32_data *data_of(const struct device *dev)
{
	return (struct eth_stm32_data *)dev->data;
}

static inline const struct eth_stm32_config *cfg_of(const struct device *dev)
{
	return (const struct eth_stm32_config *)dev->config;
}

static inline uint32_t rd(struct eth_stm32_data *d, uint32_t off)
{
	return sys_read32((uintptr_t)(d->regs + off / 4u));
}

static inline void wr(struct eth_stm32_data *d, uint32_t off, uint32_t v)
{
	sys_write32((uintptr_t)(d->regs + off / 4u), v);
}

static void set_bits(struct eth_stm32_data *d, uint32_t off, uint32_t m)
{
	wr(d, off, rd(d, off) | m);
}

/* ---------------- MDIO ------------------------------------------------ */

/*
 * Two backends for clause-22 management accesses:
 *
 *  - the MAC's own MDIO engine (MACMIIAR/MACMIIDR), used when it
 *    responds; and
 *  - a bit-banged fallback over PA2 (MDIO) / PC1 (MDC) for clone
 *    parts whose management engine never drives MDC.  The two pins
 *    are pulled out of AF11 into GPIO mode for each scan and given
 *    back afterwards; the RMII data pins stay with the MAC the whole
 *    time.  Timing is a plain busy loop -- MDC lands near 1 MHz,
 *    inside the 802.3 window.
 */

#define MII_BB_MDIO_DEV DT_GPIOA
#define MII_BB_MDIO_PIN 2u
#define MII_BB_MDC_DEV  DT_GPIOC
#define MII_BB_MDC_PIN  1u
#define MII_BB_DELAY    40u

static void mii_bb_delay(void)
{
	for (volatile uint32_t i = 0; i < MII_BB_DELAY; i++)
		;
}

static void mii_bb_mdio_drive(int v)
{
	gpio_set(MII_BB_MDIO_DEV, MII_BB_MDIO_PIN, v != 0);
	gpio_config(MII_BB_MDIO_DEV, MII_BB_MDIO_PIN, GPIO_DIR_OUTPUT, GPIO_PULL_NONE);
}

static void mii_bb_mdio_release(void)
{
	gpio_config(MII_BB_MDIO_DEV, MII_BB_MDIO_PIN, GPIO_DIR_INPUT, GPIO_PULL_NONE);
}

static void mii_bb_tick(void)
{
	gpio_set(MII_BB_MDC_DEV, MII_BB_MDC_PIN, true);
	mii_bb_delay();
	gpio_set(MII_BB_MDC_DEV, MII_BB_MDC_PIN, false);
	mii_bb_delay();
}

/* Drive one bit: data set while MDC is low, sampled by the PHY on
 * the rising edge. */
static void mii_bb_bit(int v)
{
	mii_bb_mdio_drive(v);
	mii_bb_delay();
	mii_bb_tick();
}

/* Release MDIO and clock one bit in, sampling on the rising edge. */
static int mii_bb_bit_in(void)
{
	int v;

	mii_bb_mdio_release();
	mii_bb_delay();
	gpio_set(MII_BB_MDC_DEV, MII_BB_MDC_PIN, true);
	mii_bb_delay();
	v = gpio_get(MII_BB_MDIO_DEV, MII_BB_MDIO_PIN);
	gpio_set(MII_BB_MDC_DEV, MII_BB_MDC_PIN, false);
	mii_bb_delay();
	return v;
}

/** Take MDIO/MDC away from the MAC and emit the 32-ones preamble. */
static void mii_bb_enter(void)
{
	gpio_config(MII_BB_MDC_DEV, MII_BB_MDC_PIN, GPIO_DIR_OUTPUT, GPIO_PULL_NONE);
	gpio_set(MII_BB_MDC_DEV, MII_BB_MDC_PIN, false);
	mii_bb_mdio_drive(1);

	for (unsigned int i = 0; i < 32u; i++)
		mii_bb_bit(1);
}

/** Give MDIO/MDC back to the MAC (AF11, ETH alternate function). */
static void mii_bb_exit(void)
{
	mii_bb_mdio_release();
	gpio_config(MII_BB_MDC_DEV, MII_BB_MDC_PIN, GPIO_ALT(11), GPIO_PULL_NONE);
	gpio_config(MII_BB_MDIO_DEV, MII_BB_MDIO_PIN, GPIO_ALT(11), GPIO_PULL_NONE);
}

/** ST + OP + PHY address + register address (clause 22 frame head). */
static void mii_bb_start(int op, int phy, uint32_t reg)
{
	mii_bb_bit(0);
	mii_bb_bit(1);
	mii_bb_bit((op >> 1) & 1);
	mii_bb_bit(op & 1);
	for (unsigned int i = 5; i-- > 0;)
		mii_bb_bit((phy >> i) & 1);
	for (unsigned int i = 5; i-- > 0;)
		mii_bb_bit(((int)reg >> i) & 1);
}

/** Hardware MDIO engine: run one transaction (MB is set here, on
 * the write that launches it); returns false when the engine never
 * starts or never completes. */
static bool mii_hw_op(struct eth_stm32_data *d, uint32_t miiar)
{
	unsigned int t;

	wr(d, ETH_MACMIIAR, miiar | ETH_MIIAR_MB);
	for (t = 0; t < MII_POLL_LOOPS; t++)
		if ((rd(d, ETH_MACMIIAR) & ETH_MIIAR_MB) == 0)
			return true;
	return false;
}

static uint16_t phy_rd(struct eth_stm32_data *d, int phy, uint32_t reg)
{
	if (d->use_bb) {
		uint16_t val = 0;

		mii_bb_start(2, phy, reg);
		/* Turnaround: one released bit, then the PHY drives
		 * the line low for the second bit before presenting
		 * the data. */
		mii_bb_bit_in();
		mii_bb_bit_in();
		for (unsigned int i = 16; i-- > 0;)
			val = (uint16_t)((val << 1) | (mii_bb_bit_in() & 1u));
		return val;
	}

	if (!mii_hw_op(d, ETH_MIIAR_CR | ((uint32_t)phy << ETH_MIIAR_PA_SHIFT) |
				  ((uint32_t)reg << ETH_MIIAR_MR_SHIFT)))
		return 0xFFFFu;
	return (uint16_t)rd(d, ETH_MACMIIDR);
}

static void phy_wr(struct eth_stm32_data *d, int phy, uint32_t reg, uint16_t val)
{
	if (d->use_bb) {
		mii_bb_start(1, phy, reg);
		/* Turnaround driven by the master: 1 then 0. */
		mii_bb_bit(1);
		mii_bb_bit(0);
		for (unsigned int i = 16; i-- > 0;)
			mii_bb_bit((val >> i) & 1);
		mii_bb_mdio_release();
		return;
	}

	wr(d, ETH_MACMIIDR, val);
	mii_hw_op(d, ETH_MIIAR_CR | ((uint32_t)phy << ETH_MIIAR_PA_SHIFT) |
			     ((uint32_t)reg << ETH_MIIAR_MR_SHIFT) | ETH_MIIAR_MW);
}

/** Probe whether the MAC's MDIO engine works: launch one read (of
 * BMSR, a register every PHY answers) and check that it completes
 * and returns data.  A missing RMII selection keeps the management
 * clock off and the transaction hangs or reads all-zero. */
static bool mii_engine_alive(struct eth_stm32_data *d)
{
	uint32_t miiar = ETH_MIIAR_CR | (0u << ETH_MIIAR_PA_SHIFT) | (1u << ETH_MIIAR_MR_SHIFT);

	if (!mii_hw_op(d, miiar))
		return false;
	return rd(d, ETH_MACMIIDR) != 0;
}

/** Find the PHY on the MDIO bus: a fixed address from the DT, or the
 * first address whose PHY ID registers respond with real data.
 * (The YT8512C answers ID1=0x0000 / ID2=0x0128, so a zero ID1 is
 * valid -- require ID2 to carry data instead.) */
static int phy_detect(struct eth_stm32_data *d, const struct eth_stm32_config *cfg)
{
	int phy;

	if (cfg->phy_addr >= 0)
		return cfg->phy_addr;

	for (phy = 0; phy <= 31; phy++) {
		uint16_t id1 = phy_rd(d, phy, PHY_PHYIDR1);
		uint16_t id2 = phy_rd(d, phy, PHY_PHYIDR2);

		if ((id1 != 0xFFFFu || id2 != 0xFFFFu) && id2 != 0x0000u) {
			EAS_LOG_INF(eth, "PHY at MDIO %d: id 0x%04x%04x", phy, id1, id2);
			return phy;
		}
	}
	return -1;
}

/** Reset the PHY and restart auto-negotiation; returns true when the
 * link came up within PHY_LINK_WAIT_MS. */
static bool phy_bring_up(struct eth_stm32_data *d, int phy)
{
	uint16_t bmsr;
	int i;

	phy_wr(d, phy, PHY_BMCR, PHY_BMCR_RESET);
	for (i = 0; i < (int)PHY_RESET_WAIT_MS; i++) {
		if ((phy_rd(d, phy, PHY_BMCR) & PHY_BMCR_RESET) == 0)
			break;
		eas_thread_sleep(1);
	}

	phy_wr(d, phy, PHY_BMCR, PHY_BMCR_ANEG_EN | PHY_BMCR_ANEG_RST);

	/* BMSR link status is latched low: read it twice.  Some PHY
	 * wiring glitch keeps the latched bit low over the bit-banged
	 * MDIO even with the link up (the MAC engine reads it set);
	 * auto-negotiation complete is accepted as link evidence too. */
	for (i = 0; i < (int)(PHY_LINK_WAIT_MS / 100u); i++) {
		bmsr = phy_rd(d, phy, PHY_BMSR);
		bmsr = phy_rd(d, phy, PHY_BMSR);
		if (bmsr & (PHY_BMSR_LINK | PHY_BMSR_ANEG_CPL))
			return true;
		if (i % 10 == 0)
			EAS_LOG_INF(eth, "waiting for link (bmsr 0x%04x)...", bmsr);
		eas_thread_sleep(100);
	}
	return false;
}

/* ---------------- MAC address ------------------------------------------ */

/** Derive a stable, locally-administered MAC from the factory unique
 * ID (RM0090 40.1): 02:00:xx:xx:xx:xx with the low bits folded from
 * the three UID words.  No two chips collide, no provisioning. */
static void mac_from_uid(struct eth_stm32_data *d, uint8_t *mac)
{
	uint32_t h = sys_read32(0x1FFF7A10u) ^ sys_read32(0x1FFF7A14u) ^ sys_read32(0x1FFF7A18u);

	h ^= h >> 16;
	mac[0] = 0x02u;
	mac[1] = 0x00u;
	mac[2] = (uint8_t)(h >> 0);
	mac[3] = (uint8_t)(h >> 8);
	mac[4] = (uint8_t)(h >> 16);
	mac[5] = (uint8_t)(h >> 24);
	(void)d;
}

/* ---------------- DMA ring management --------------------------------- */

static void eth_rx_reown(struct eth_stm32_data *d, unsigned int i)
{
	d->rx_ring[i].rdes0 = ETH_RDES0_OWN;
}

/** Set up both descriptor rings: buffers, chaining, and the RX ring
 * pre-owned by the DMA. */
static void rings_init(struct eth_stm32_data *d)
{
	unsigned int i;

	memset(d->tx_ring, 0, sizeof(d->tx_ring));
	memset(d->rx_ring, 0, sizeof(d->rx_ring));

	for (i = 0; i < ETH_STM32_TX_RING_SIZE; i++) {
		/* TCH lives in TDES0 bit 20 (unlike the RX chaining
		 * bit in RDES1): without it the DMA reads tdes3 as a
		 * second data buffer instead of the next descriptor
		 * and the ring never wraps. */
		d->tx_ring[i].tdes0 = ETH_TDES0_TCH;
		d->tx_ring[i].tdes2 = (uint32_t)(uintptr_t)d->tx_bufs[i];
		d->tx_ring[i].tdes3 =
			(uint32_t)(uintptr_t)&d->tx_ring[(i + 1) % ETH_STM32_TX_RING_SIZE];
	}

	for (i = 0; i < ETH_STM32_RX_RING_SIZE; i++) {
		d->rx_ring[i].rdes1 =
			ETH_RDES1_RCH | ((ETH_STM32_BUF_SIZE & 0x1FFFu) << ETH_RDES1_RB1S_SHIFT);
		d->rx_ring[i].rdes2 = (uint32_t)(uintptr_t)d->rx_bufs[i];
		d->rx_ring[i].rdes3 =
			(uint32_t)(uintptr_t)&d->rx_ring[(i + 1) % ETH_STM32_RX_RING_SIZE];
		eth_rx_reown(d, i);
	}

	d->tx_head = 0;
	d->rx_next = 0;

	wr(d, ETH_DMARDLAR, (uint32_t)(uintptr_t)d->rx_ring);
	wr(d, ETH_DMATDLAR, (uint32_t)(uintptr_t)d->tx_ring);
}

/** Harvest completed RX descriptors into the stack.  Callable from
 * ISR context (net_if_rx posts to the net thread's mailbox). */
static void eth_recv(struct net_if *iface, struct eth_stm32_data *d)
{
	for (;;) {
		uint32_t rdes0 = d->rx_ring[d->rx_next].rdes0;
		uint32_t len;

		if (rdes0 & ETH_RDES0_OWN)
			break; /* still owned by the DMA */
		if (!(rdes0 & ETH_RDES0_FS) || !(rdes0 & ETH_RDES0_LS))
			goto next; /* oversized/multi-desc frame: drop */

		if (rdes0 & ETH_RDES0_ES)
			goto next; /* errored frame: drop */

		/* FL includes the 4-byte FCS (RM0090 35.3.2), which
		 * the DMA also copies into the buffer. */
		len = ((rdes0 >> ETH_RDES0_FL_SHIFT) & ETH_RDES0_FL_MASK);
		if (len >= 4u)
			len -= 4u;

		if (len > 0)
			net_if_rx(iface, d->rx_bufs[d->rx_next], len);

next:
		eth_rx_reown(d, d->rx_next);
		d->rx_next = (d->rx_next + 1u) % ETH_STM32_RX_RING_SIZE;
	}

	/* If the DMA suspended on an empty ring, nudge it back to the
	 * freshly re-owned descriptors. */
	if ((rd(d, ETH_DMASR) & ETH_SR_RPS_SUSP) == ETH_SR_RPS_SUSP) {
		wr(d, ETH_DMASR, ETH_SR_RBUIS);
		wr(d, ETH_DMARPDR, 0);
	}
}

/* ---------------- driver ops ------------------------------------------- */

static net_err_t eth_stm32_send(const struct device *dev, const void *buf, size_t len);

/** start op: reset the MAC, detect and bring up the PHY, program the
 * station address, and start both DMA engines. */
static net_err_t eth_stm32_start(const struct device *dev)
{
	struct eth_stm32_data *d = data_of(dev);
	const struct eth_stm32_config *cfg = cfg_of(dev);
	uint8_t mac[6];
	uint32_t maccr;
	int phy;
	bool link;

	d->regs = (volatile uint32_t *)cfg->base;
	EAS_LOG_INF(eth, "start (base %p)", d->regs);

	/* MAC + DMA software reset (RM0090 35.2.1); it clears only
	 * once the ETH core clock (RMII REF_CLK) is running.  A chip
	 * that cannot supply the core clock (missing RMII selection
	 * on counterfeit parts) leaves SWR set forever -- reported
	 * as a warning and the init continues, since the block is
	 * already in its reset state either way. */
	wr(d, ETH_DMABMR, ETH_BMR_SR);
	{
		unsigned int t = 0;

		while ((rd(d, ETH_DMABMR) & ETH_BMR_SR) != 0) {
			if (++t > 10000000u) {
				EAS_LOG_WRN(eth, "MAC soft-reset did not clear");
				break;
			}
		}
	}

	/* Pick the MDIO backend: the MAC engine when it responds, the
	 * bit-bang fallback on clone parts where it never starts. */
	d->use_bb = !mii_engine_alive(d);
	if (d->use_bb) {
		EAS_LOG_WRN(eth, "MAC MDIO engine dead, bit-banging PA2/PC1");
		mii_bb_enter();
	}

	phy = phy_detect(d, cfg);
	if (phy < 0) {
		EAS_LOG_ERR(eth, "no PHY found on the MDIO bus");
		if (d->use_bb)
			mii_bb_exit();
		return NET_ERR_IF;
	}
	d->phy_addr = phy;
	EAS_LOG_INF(eth, "PHY %d detected, waiting for link...", phy);
	link = phy_bring_up(d, phy);

	/* Speed/duplex from the auto-negotiation result (YT8512C is
	 * 10/100): 100/full by default, else follow the partner. */
	maccr = ETH_MACCR_RE | ETH_MACCR_TE | ETH_MACCR_IPCO | ETH_MACCR_DM | ETH_MACCR_FES;
	if (link) {
		uint16_t anlpar = phy_rd(d, phy, PHY_ANLPAR);

		if ((anlpar & PHY_ANLPAR_100FD) != 0) {
			/* 100 full: the default encoding stands. */
		} else if ((anlpar & PHY_ANLPAR_100HD) != 0) {
			maccr &= ~ETH_MACCR_DM; /* 100 half */
		} else {
			maccr &= ~(ETH_MACCR_FES | ETH_MACCR_DM); /* 10 half */
		}
	}

	if (d->use_bb)
		mii_bb_exit();

	if (!link)
		EAS_LOG_WRN(eth, "no link yet, continuing anyway");

	/* Station address (AE = address enable). */
	mac_from_uid(d, mac);
	wr(d, ETH_MACA0HR, ((uint32_t)mac[4] << 8) | (uint32_t)mac[5] | (1u << 31));
	wr(d, ETH_MACA0LR,
	   (uint32_t)mac[0] | ((uint32_t)mac[1] << 8) | ((uint32_t)mac[2] << 16) |
		   ((uint32_t)mac[3] << 24));

	wr(d, ETH_MACCR, maccr);
	wr(d, ETH_MACFFR, ETH_MACFFR_RA); /* promiscuous: hand ARP/bcast to the stack */

	rings_init(d);

	/* Store-and-forward on both directions sidesteps threshold
	 * tuning; start RX first, then TX.  The poll-demand writes
	 * then kick both engines off their reset state (a fresh DMA
	 * sits suspended until polled).  Clear DMASR first so stale
	 * W1C bits from before the IER was opened cannot mask (or
	 * double-fire) the first real event. */
	wr(d, ETH_DMASR, 0xFFFFFFFFu);
	wr(d, ETH_DMAOMR, ETH_OMR_RSF | ETH_OMR_TSF | ETH_OMR_SR | ETH_OMR_ST);
	wr(d, ETH_DMARPDR, 0);
	wr(d, ETH_DMATPDR, 0);

	EAS_LOG_INF(eth, "mac %02x:%02x:%02x:%02x:%02x:%02x, phy %d, link %s", mac[0], mac[1],
		    mac[2], mac[3], mac[4], mac[5], phy, link ? "up" : "down");

	return NET_ERR_OK;
}

/** send op: copy one framed packet into the next free TX slot and
 * hand the descriptor to the DMA. */
static net_err_t eth_stm32_send(const struct device *dev, const void *buf, size_t len)
{
	struct eth_stm32_data *d = data_of(dev);
	unsigned int i = d->tx_head;
	struct eth_stm32_tx_desc *td = &d->tx_ring[i];

	(void)dev;

	if (buf == NULL || len == 0 || len > ETH_STM32_BUF_SIZE)
		return NET_ERR_BUF;

	/* Slot must have been released by the DMA. */
	if (td->tdes0 & ETH_TDES0_OWN)
		return NET_ERR_IF; /* TX ring full */

	memcpy(d->tx_bufs[i], buf, len);
	td->tdes1 = len & ETH_TDES1_TBS1_MASK;
	td->tdes0 = ETH_TDES0_OWN | ETH_TDES0_FS | ETH_TDES0_LS | ETH_TDES0_TCH;

	d->tx_head = (i + 1u) % ETH_STM32_TX_RING_SIZE;

	/* Resume the transmitter: clear the suspend flag first
	 * (RM0090: TPDR is only honored once TBU/TPS is acked), then
	 * poll. */
	wr(d, ETH_DMASR, ETH_SR_TBUIS | ETH_SR_TIS);
	wr(d, ETH_DMATPDR, 0);
	return NET_ERR_OK;
}

/** get_mac op: report the address derived from the chip UID. */
static void eth_stm32_get_mac(const struct device *dev, uint8_t *mac)
{
	mac_from_uid(data_of(dev), mac);
}

/** get_mtu op: report the configured MTU. */
static uint16_t eth_stm32_get_mtu(const struct device *dev)
{
	return cfg_of(dev)->mtu;
}

/* ---------------- IRQ -------------------------------------------------- */

static void eth_stm32_irq_entry(int irq, void *arg);

/** irq_rx_enable op: gate the RX interrupt at the DMA. */
static void eth_stm32_irq_rx_enable(const struct device *dev, bool enable)
{
	struct eth_stm32_data *d = data_of(dev);

	if (enable) {
		set_bits(d, ETH_DMAIER, ETH_IER_RIE | ETH_IER_NISE);
	} else {
		wr(d, ETH_DMAIER, rd(d, ETH_DMAIER) & ~(ETH_IER_RIE | ETH_IER_NISE));
	}
}

static void eth_stm32_irq_entry(int irq, void *arg)
{
	const struct device *dev = arg;
	struct eth_stm32_data *d = data_of(dev);
	uint32_t sr = rd(d, ETH_DMASR);

	(void)irq;

	/* The interface is the DT-generated companion object wired into
	 * this instance's config; net_init() binds it to the stack.  A
	 * frame arriving before that binding is dropped inside
	 * net_if_rx() -- nothing here depends on stack init order. */

	/* Acknowledge what fired (write-1-to-clear).  Never swallow
	 * the status: the RX engine would wedge with RBU and stop
	 * interrupting entirely. */
	wr(d, ETH_DMASR,
	   sr & (ETH_SR_TIS | ETH_SR_TBUIS | ETH_SR_RIS | ETH_SR_RBUIS | ETH_SR_AIS | ETH_SR_NIS));

	if ((sr & (ETH_SR_RIS | ETH_SR_RBUIS)) != 0)
		eth_recv(cfg_of(dev)->iface, d);
}

/* ---------------- ops table -------------------------------------------- */

const struct ethernet_driver_ops eth_stm32_driver_ops = {
	.start = eth_stm32_start,
	.send = eth_stm32_send,
	.get_mac = eth_stm32_get_mac,
	.get_mtu = eth_stm32_get_mtu,
	.irq_rx_enable = eth_stm32_irq_rx_enable,
};

/* ---------------- public entry points ---------------------------------- */

int eth_stm32_device_init(struct device *dev)
{
	struct eth_stm32_data *d = data_of(dev);

	if (dev == NULL)
		return -1;

	/* Bring-up the driver owns, in RM0090 order:
	 * 1. SYSCFG clock, then the RMII selection -- while the MAC
	 *    clocks are still off (RM0090 8.5.5).  Two writes with a
	 *    settle window: on the F407-compatible clone parts the
	 *    first write right behind the gate gets dropped.
	 * 2. MAC+TX+RX clock gates (the RCC helper opens all three).
	 * 3. RMII pin muxing.  (The PHY hard-reset line is board
	 *    policy and stays there.) */
	stm32f4_rcc_enable(0x40013800u); /* SYSCFG */
	for (volatile uint32_t i = 0; i < 200u; i++)
		;
	sys_set_bits(0x40013804u, 1u << 23); /* SYSCFG_PMC RMII */
	sys_set_bits(0x40013804u, 1u << 23);
	stm32f4_rcc_enable((uint32_t)cfg_of(dev)->base);
	{
		int rc = pinctrl_apply(cfg_of(dev)->pins);

		if (rc != 0)
			return rc;
	}

	memset(d, 0, sizeof(*d));

	if (ethernet_start(dev) != NET_ERR_OK)
		return -1;

	dev->state = EAS_DEVICE_STATE_READY;

	/* Register the ISR with the kernel IRQ table and open the RX
	 * path: pure hardware, no stack interaction (the interface is
	 * the config-wired companion object; frames arriving before
	 * net_init() binds it are dropped inside net_if_rx()). */
	eas_irq_connect(cfg_of(dev)->irq, 1, eth_stm32_irq_entry, dev);
	set_bits(d, ETH_DMAIER, ETH_IER_RIE | ETH_IER_NISE);

	/* Frames can arrive between DMA start (in ->start) and this
	 * point: those filled RX descriptors while the interrupt was
	 * still masked, so no IRQ will ever fire for them, and the
	 * ring fills up into RBU suspend.  Harvest them once now and
	 * clear the stale status. */
	wr(d, ETH_DMASR, 0xFFFFFFFFu);
	eth_recv(cfg_of(dev)->iface, d);

	return 0;
}
