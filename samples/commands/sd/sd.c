/*
 * Copyright (c) 2026 Chengdong Wang <wangcd91@gmail.com>
 * SPDX-License-Identifier: Apache-2.0
 */

/**
 * @file
 * @brief SD card sample
 *
 * Registers the 'sd' shell command -- the official demo's SD card
 * experiment (å®žéªŒ38) with printk in place of the LCD:
 *
 *   sd                    bring the card up and print its type,
 *                         IDs, capacity and geometry
 *   sd read <sec> [cnt]   hexdump <cnt> sectors from <sec>
 *                         (default 1, capped at 4)
 *   sd write <sec> [cnt]  write the i*3 test pattern over <cnt>
 *                         sectors from <sec> -- DESTRUCTIVE, and
 *                         never write all-0xFF data at a card
 *                         (the official demo's warning)
 *
 * Block I/O rides the SD card device class (eas/sd/sd.h):
 * the ops this sample calls are exactly what a FATFS port's
 * disk_read()/disk_write() would call.  Card detection is by
 * command timeout, so a boot without a card just means 'sd'
 * reports -ETIMEDOUT.
 */

#include <stdbool.h>
#include <string.h>

#include <eas/sd/sd.h>
#include <eas/shell.h>
#include <eas/sys/printk.h>
#include <eas/compiler.h>

#include <generated/dt_devices.h>

#define MAX_DUMP_BLOCKS 4u

/* The wired cards, by board alias: any mix of hosts (a native
 * SDIO controller, a bit-banged SPI-mode host) can live here --
 * the board's aliases decide, the protocol serves them all.  The
 * card contexts are caller-owned, one per host device. */
static struct sd_card s_cards[] = {
#ifdef DT_ALIAS_SDCARD0
	{
		.dev = DT_ALIAS_SDCARD0,
	},
#endif
#ifdef DT_ALIAS_SDCARD1
	{
		.dev = DT_ALIAS_SDCARD1,
	},
#endif
};

#define CARD_COUNT (sizeof(s_cards) / sizeof(s_cards[0]))

/* Block I/O rides the first card; the bare 'sd' command brings
 * every card up so each host gets exercised. */
#define SD_CARD (&s_cards[0])

/* Shell-thread stack is tight: the I/O buffer is static, and the
 * shell commands serialize on one thread anyway.  It sits in the
 * external FSMC SRAM (.ext_ram, NOLOAD): every command path fills
 * it through the card ops before reading it back, so it needs no
 * boot-time clearing. */
static uint8_t sdbuf[MAX_DUMP_BLOCKS * SD_BLOCK_SIZE] EAS_EXT_RAM;

/* The kernel libc has no stdlib: parse decimal by hand. */
static unsigned parse_dec(const char *s)
{
	unsigned v = 0u;

	for (; *s >= '0' && *s <= '9'; s++)
		v = v * 10u + (unsigned)(*s - '0');
	return v;
}

/* The card bring-up runs once per boot per card, on first use --
 * every command path goes through here, so 'sd read' alone works
 * too. */
static bool card_up[CARD_COUNT];

static int card_bring_up(unsigned idx)
{
	struct sd_card_info info;
	struct sd_card *card = &s_cards[idx];
	int rc;

	if (idx >= CARD_COUNT)
		return -EINVAL;
	if (card_up[idx])
		return 0;

	rc = sd_init(card->dev, card);
	if (rc != 0) {
		printk("sd%u: card init failed (%d)\n", idx, rc);
		return rc;
	}

	rc = sd_get_info(card, &info);
	if (rc != 0) {
		printk("sd%u: get_info failed (%d)\n", idx, rc);
		return rc;
	}

	static const char *type_name[] = {
		"?",
		"SDSC V1",
		"SDSC V2",
		"SDHC/SDXC",
	};

	printk("sd%u: %s, MID %02x OID %04x, name '%s', serial %08x\n", idx, type_name[info.type],
	       info.manufacturer_id, info.oem_id, info.name, info.serial);
	printk("sd%u: rca %u, %u blocks x %u bytes = %u MB\n", idx, info.rca, info.block_count,
	       info.block_size, (unsigned)(((uint64_t)info.block_count * info.block_size) >> 20));
	card_up[idx] = true;
	return 0;
}

static void sd_dump(const uint8_t *buf, uint32_t bytes)
{
	for (uint32_t i = 0u; i < bytes; i++) {
		printk("%02x ", buf[i]);

		if ((i & 0xFu) == 0xFu || i + 1u == bytes)
			printk("\n");
	}
}

static void sd_cmd(struct eas_shell_cmd *self, uint32_t argc, char *argv[])
{
	(void)self;

	if (argc >= 2u && strcmp(argv[1], "read") == 0) {
		uint32_t sec = argc >= 3u ? parse_dec(argv[2]) : 0u;
		uint32_t cnt = argc >= 4u ? parse_dec(argv[3]) : 1u;
		int rc;

		if (cnt == 0u || cnt > MAX_DUMP_BLOCKS) {
			printk("sd: block count 1..%u\n", MAX_DUMP_BLOCKS);
			return;
		}
		if (card_bring_up(0u) != 0)
			return;

		rc = sd_read_blocks(SD_CARD, sdbuf, sec, cnt);

		if (rc != 0) {
			printk("sd: read %u.. failed (%d)\n", sec, rc);
			return;
		}
		printk("sd: sector %u (%u blocks):\n", sec, cnt);
		sd_dump(sdbuf, cnt * SD_BLOCK_SIZE);
		return;
	}

	if (argc >= 2u && strcmp(argv[1], "write") == 0) {
		uint32_t sec = argc >= 3u ? parse_dec(argv[2]) : 0u;
		uint32_t cnt = argc >= 4u ? parse_dec(argv[3]) : 1u;
		int rc;

		if (cnt == 0u || cnt > MAX_DUMP_BLOCKS) {
			printk("sd: block count 1..%u\n", MAX_DUMP_BLOCKS);
			return;
		}
		if (card_bring_up(0u) != 0)
			return;

		printk("sd: writing the i*3 pattern over %u blocks at %u -- data is lost!\n", cnt,
		       sec);

		for (uint32_t i = 0u; i < cnt * SD_BLOCK_SIZE; i++)
			sdbuf[i] = (uint8_t)(i * 3u);

		rc = sd_write_blocks(SD_CARD, sdbuf, sec, cnt);

		if (rc != 0)
			printk("sd: write failed (%d)\n", rc);
		else
			printk("sd: write over\n");
		return;
	}

	/* 'sd': bring-up + identification of every wired card.
	 * The walk hands the shared slot to the last host probed
	 * -- and a failed native-host session leaves its pin mux
	 * behind, so re-claim the bus for card 0 (a full re-run of
	 * its bring-up) to keep the IO commands below working. */
	for (unsigned i = 0u; i < CARD_COUNT; i++)
		(void)card_bring_up(i);
	if (CARD_COUNT > 1u && card_up[0])
		(void)sd_init(SD_CARD->dev, SD_CARD);
}

EAS_SHELL_CMD_ADD(sd, sd_cmd,
		  "sd [read <sec> [cnt]|write <sec> [cnt]]: card info, sector hexdump, "
		  "test-pattern write (destructive)");
