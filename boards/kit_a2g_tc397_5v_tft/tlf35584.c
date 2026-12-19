/* SPDX-License-Identifier: Apache-2.0 */
#include <eas/config.h>
#include "tc3xx_soc.h"
#include "tricore.h"
#include "tc3xx_tlf35584.h"

#define QSPI_CLC        0x00u
#define QSPI_PISEL      0x04u
#define QSPI_GLOBALCON  0x10u
#define QSPI_GLOBALCON1 0x14u
#define QSPI_ECON(cs)   (0x20u + 4u * ((cs) % 8u))
#define QSPI_STATUS     0x40u
#define QSPI_SSOC       0x48u
#define QSPI_FLAGSCLEAR 0x54u
#define QSPI_BACONENTRY 0x60u
#define QSPI_DATAENTRY  0x64u
#define QSPI_RXEXIT     0x90u

#define QSPI_MASTER      ((1u << 29) | (15u << 10) | 19u) /* fPER, TQ = 20 clocks */
#define QSPI_RESET_FIFOS (1u << 30)
#define QSPI_RUN         (1u << 24)
#define QSPI_ERRORS      0x1ffu
#define QSPI_RX_LEVEL    (7u << 19)
/* 16 bits, MSB first, single frame. Allow 16 quanta idle and four lead/trail. */
#define QSPI_FRAME ((15u << 23) | (1u << 21) | (3u << 16) | (3u << 10) | (2u << 1) | 1u)

#define TLF_WRITE        0x8000u
#define TLF_PROTCFG      0x03u
#define TLF_SYSPCFG0     0x04u
#define TLF_WDCFG0       0x06u
#define TLF_RSYSPCFG0    0x0bu
#define TLF_RWDCFG0      0x0du
#define TLF_PROTSTAT     0x28u
#define TLF_LOCKED       0x01u
#define TLF_WWDEN        0x08u
#define TLF_CONFIG_COUNT 7u

static void reg_update(uintptr_t reg, uint32_t mask, uint32_t value)
{
	tc_write32(reg, (tc_read32(reg) & ~mask) | value);
}

static uintptr_t port_base(struct tc3xx_qspi_pin pin)
{
	return 0xf003a000u + 0x100u * pin.port;
}

static void pin_pad(struct tc3xx_qspi_pin pin)
{
	uintptr_t pdr = port_base(pin) + 0x40u + 4u * (pin.pin / 8u);
	unsigned int shift = 4u * (pin.pin % 8u);
	reg_update(pdr, 0xfu << shift, (uint32_t)pin.pad << shift);
}

static void pin_mode(struct tc3xx_qspi_pin pin, bool input)
{
	uintptr_t iocr = port_base(pin) + 0x10u + 4u * (pin.pin / 4u);
	unsigned int shift = 8u * (pin.pin % 4u);
	uint32_t mode = input ? 0x10u : (0x80u | (pin.select << 3));
	reg_update(iocr, 0xf8u << shift, mode << shift);
}

static bool qspi_init(const struct tc3xx_tlf35584_config *cfg)
{
	uintptr_t base = cfg->base;
	uint32_t key = tricore_cpu_endinit_clear();
	reg_update(base + QSPI_CLC, 1u, 0); /* DISR */
	tricore_cpu_endinit_set(key);
	uint32_t start = tc_read32(TC3XX_STM0_TIM0);
	while (tc_read32(base + QSPI_CLC) & 2u) { /* DISS */
		if (tc_read32(TC3XX_STM0_TIM0) - start >= CONFIG_TC3XX_STM_HZ / 1000u)
			return false;
	}

	tc_write32(base + QSPI_GLOBALCON, QSPI_MASTER | QSPI_RESET_FIFOS);
	tc_write32(base + QSPI_GLOBALCON, QSPI_MASTER);
	tc_write32(base + QSPI_GLOBALCON1, (1u << 28) | (1u << 26)); /* Single RX/TX FIFO moves */
	tc_write32(base + QSPI_PISEL, cfg->miso.select);
	tc_write32(base + QSPI_ECON(cfg->chip_select), 0x501u); /* Mode 0, software parity */
	tc_write32(base + QSPI_SSOC, 1u << (16u + cfg->chip_select));
	tc_write32(base + QSPI_FLAGSCLEAR, QSPI_ERRORS);

	key = tricore_cpu_endinit_clear();
	pin_pad(cfg->cs);
	pin_pad(cfg->mosi);
	pin_pad(cfg->miso);
	pin_pad(cfg->sclk);
	tricore_cpu_endinit_set(key);
	pin_mode(cfg->miso, true);
	pin_mode(cfg->mosi, false);
	pin_mode(cfg->sclk, false);
	pin_mode(cfg->cs, false);
	tc_write32(base + QSPI_GLOBALCON, QSPI_MASTER | QSPI_RUN);
	return true;
}

static bool tlf_transfer(const struct tc3xx_tlf35584_config *cfg, uint16_t command, uint16_t *reply)
{
	uint32_t start = tc_read32(TC3XX_STM0_TIM0);

	tc_write32(cfg->base + QSPI_BACONENTRY, ((uint32_t)cfg->chip_select << 28) | QSPI_FRAME);
	tc_write32(cfg->base + QSPI_DATAENTRY, command | __builtin_parity(command));
	do {
		uint32_t status = tc_read32(cfg->base + QSPI_STATUS);
		if (status & QSPI_ERRORS)
			return false;
		if (status & QSPI_RX_LEVEL) {
			*reply = (uint16_t)tc_read32(cfg->base + QSPI_RXEXIT);
			return !__builtin_parity(*reply);
		}
	} while (tc_read32(TC3XX_STM0_TIM0) - start < CONFIG_TC3XX_STM_HZ / 1000u);
	return false;
}

static bool tlf_read(const struct tc3xx_tlf35584_config *cfg, uint8_t reg, uint8_t *value)
{
	uint16_t reply;
	if (!tlf_transfer(cfg, reg << 9, &reply) || (reply & 0xfe00u) != 0x8000u)
		return false;
	*value = (uint8_t)(reply >> 1);
	return true;
}

static bool tlf_write(const struct tc3xx_tlf35584_config *cfg, uint8_t reg, uint8_t value)
{
	uint16_t command = TLF_WRITE | (reg << 9) | (value << 1);
	uint16_t reply;
	return tlf_transfer(cfg, command, &reply) && (reply & 0xfffeu) == command;
}

static bool tlf_key_sequence(const struct tc3xx_tlf35584_config *cfg, const uint8_t keys[4])
{
	for (unsigned int i = 0; i < 4; i++) {
		if (!tlf_write(cfg, TLF_PROTCFG, keys[i]))
			return false;
	}
	return true;
}

static bool tlf_stage_config(const struct tc3xx_tlf35584_config *cfg,
			     const uint8_t desired[TLF_CONFIG_COUNT])
{
	for (unsigned int i = 0; i < TLF_CONFIG_COUNT; i++) {
		uint8_t reg = TLF_SYSPCFG0 + i;
		uint8_t inverted = desired[i] ^ 0xffu;
		uint8_t value;

		/* Protected request registers read back inverted. A warm reset
		 * may leave staged values different from the active ones. */
		if (!tlf_read(cfg, reg, &value))
			return false;
		if (value != inverted && (!tlf_write(cfg, reg, desired[i]) ||
					  !tlf_read(cfg, reg, &value) || value != inverted))
			return false;
	}
	return true;
}

static void tlf_wait_config(void)
{
	uint32_t start = tc_read32(TC3XX_STM0_TIM0);
	while (tc_read32(TC3XX_STM0_TIM0) - start < CONFIG_TC3XX_STM_HZ / 10000u) {
		/* 100 us; the device specifies up to 60 us from LOCK to activation. */
	}
}

static bool tlf_apply_config(const struct tc3xx_tlf35584_config *cfg,
			     const uint8_t desired[TLF_CONFIG_COUNT])
{
	static const uint8_t unlock[] = {0xab, 0xef, 0x56, 0x12};
	static const uint8_t lock[] = {0xdf, 0x34, 0xbe, 0xca};
	uint8_t protection, value;

	if (!tlf_read(cfg, TLF_PROTSTAT, &protection))
		return false;
	if ((protection & TLF_LOCKED) &&
	    (!tlf_key_sequence(cfg, unlock) || !tlf_read(cfg, TLF_PROTSTAT, &protection) ||
	     (protection & TLF_LOCKED)))
		return false;
	/* LOCK commits the whole group, so issue it only after checking every request. */
	if (!tlf_stage_config(cfg, desired) || !tlf_key_sequence(cfg, lock))
		return false;
	tlf_wait_config();
	if (!tlf_read(cfg, TLF_PROTSTAT, &protection) || !(protection & TLF_LOCKED))
		return false;
	for (unsigned int i = 0; i < TLF_CONFIG_COUNT; i++) {
		if (!tlf_read(cfg, TLF_RSYSPCFG0 + i, &value) || value != desired[i])
			return false;
	}
	return true;
}

bool tlf35584_disable_window_watchdog(const struct tc3xx_tlf35584_config *cfg)
{
	uint8_t desired[TLF_CONFIG_COUNT];
	uint8_t value, protection;

	if (!qspi_init(cfg) || !tlf_read(cfg, TLF_RWDCFG0, &value) ||
	    !tlf_read(cfg, TLF_PROTSTAT, &protection))
		return false;
	if (!(value & TLF_WWDEN) && (protection & TLF_LOCKED))
		return true;

	/* LOCK applies all seven registers together. Preserve the active values,
	 * including FWDEN and ERR pin monitoring, even if a previous boot was interrupted. */
	for (unsigned int i = 0; i < TLF_CONFIG_COUNT; i++) {
		if (!tlf_read(cfg, TLF_RSYSPCFG0 + i, &desired[i]))
			return false;
	}
	desired[TLF_WDCFG0 - TLF_SYSPCFG0] &= ~TLF_WWDEN;

	if (tlf_apply_config(cfg, desired))
		return true;
	/* Flush stale FIFO data and retry from the original active snapshot. */
	tlf_wait_config();
	return qspi_init(cfg) && tlf_apply_config(cfg, desired);
}
