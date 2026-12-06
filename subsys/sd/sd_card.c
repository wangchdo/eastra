/*
 * Copyright (c) 2026 Chengdong Wang <wangcd91@gmail.com>
 * SPDX-License-Identifier: Apache-2.0
 */

/**
 * @file
 * @brief SD memory card protocol (host-controller independent)
 *
 * The SD physical layer specification's card bring-up and block
 * I/O, spoken entirely through the host request interface
 * (include/eas/sd/sd.h) -- the same sequence Zephyr's
 * subsys/sd and NuttX's mmcsd_sdio walk:
 *
 *   CMD0 reset, CMD8 voltage echo (separates spec-2.0+ cards),
 *   ACMD41 OCR polling (busy bit ends power-up, CCS bit separates
 *   SDHC from SDSC), CMD2 CID, CMD3 RCA, CMD9 CSD (capacity
 *   decode), CMD7 select, then ACMD6 4-bit bus, clock raise, and
 *   CMD16 block length on SDSC.
 *
 * In SPI mode the flow trims to what the SD spec's SPI chapter
 * defines: CMD8/CMD55/ACMD41 answers are R1 (plus a 4-byte
 * payload for CMD8/ACMD41), CID and CSD arrive as 16-byte data
 * reads (CMD10/CMD9), there is no RCA/select/bus-width business,
 * and busy periods ride the card holding MISO low (absorbed by
 * the host's data phase).
 *
 * Block reads/writes use CMD17/24 for a single block and
 * CMD18/25 + CMD12 for multiples.  Addresses are logical
 * 512-byte block numbers; SDSC cards (byte-addressed) are
 * translated by multiplying with the block size, matching the
 * CMD16 block length forced there.
 */

#include <errno.h>
#include <stdbool.h>
#include <stdint.h>

#include <eas/sd/sd.h>

/* ---------------- card commands ----------------------------------- */

#define CMD_GO_IDLE       0u  /* CMD0: reset to idle, no response    */
#define CMD_ALL_SEND_CID  2u  /* CMD2: long response (CID, native)   */
#define CMD_SEND_REL_ADDR 3u  /* CMD3: short (RCA + status)          */
#define CMD_SET_DWIDTH    6u  /* ACMD6: short, arg 2 = 4-bit bus     */
#define CMD_SEL_DESEL     7u  /* CMD7: short, arg RCA (0 deselects)  */
#define CMD_SEND_IF_COND  8u  /* CMD8: short (R7, voltage echo)      */
#define CMD_SEND_CSD      9u  /* CMD9: long native / SPI data read   */
#define CMD_STOP_TRANS    12u /* CMD12: abort multi-block transfer   */
#define CMD_SEND_STATUS   13u /* CMD13: short, arg RCA               */
#define CMD_SET_BLOCKLEN  16u /* CMD16: short, arg block length      */
#define CMD_READ_SINGLE   17u /* CMD17: short, data in               */
#define CMD_READ_MULTI    18u /* CMD18: short, data in, CMD12 ends   */
#define CMD_WRITE_SINGLE  24u /* CMD24: short, data out              */
#define CMD_WRITE_MULTI   25u /* CMD25: short, data out, CMD12 ends  */
#define CMD_SEND_CID      10u /* CMD10: SPI CID as 16-byte data read */
#define CMD_READ_OCR      58u /* CMD58: SPI R1 + 4-byte OCR          */
#define CMD_APP           55u /* CMD55: next command is application  */
#define ACMD_SEND_OP_COND 41u /* ACMD41: OCR polling (R3 / SPI R1)   */

/* SD spec constants. */
#define OCR_BUSY (1u << 31) /* power-up finished when clear         */
#define OCR_HCS  (1u << 30) /* host supports high capacity          */
#define OCR_CCS  (1u << 30) /* card is SDHC/SDXC                    */
/* Narrow window 3.2 .. 3.5 V (Zephyr's SPI-mode choice); some cards
 * stall in idle forever on the full 2.7 .. 3.6 V window. */
#define OCR_VOLTAGE_WINDOW 0x00300000u
#define CMD8_CHECK_PATTERN 0xAAu
#define CMD8_VOLTAGE_27_36 (1u << 8)
/* SPI polling is slow (~0.5ms/try); give the card its 1 s,
 * plus margin */
#define ACMD41_BUSY_TRIES 5000u

/* SPI-mode R1 flag: the card is still in the idle state (clears
 * once ACMD41 initialization completes). */
#define R1_IDLE (1u << 0)

/** Send CMD55 so the next command reaches the card as an
 *  application command (ACMD*). */
static int card_app_cmd(struct sd_card *card, uint32_t rca)
{
	struct sd_host_req req = {
		.opcode = CMD_APP,
		.arg = rca << 16,
		.resp = SD_RESP_SHORT,
	};

	return sd_host_request(card, &req);
}

/** Poll the card status until it reports the transfer state (the
 *  programming busy period after a native write ends there).  In
 *  SPI mode the host absorbs the busy period while CS is still
 *  asserted, so there is nothing to poll. */
static int card_wait_ready(struct sd_card *card)
{
	if (card->is_spi)
		return 0;

	for (unsigned t = 0u; t < 100000u; t++) {
		struct sd_host_req req = {
			.opcode = CMD_SEND_STATUS,
			.arg = card->rca << 16,
			.resp = SD_RESP_SHORT,
			.raw = true,
		};
		int rc = sd_host_request(card, &req);

		if (rc == 0 && ((req.response[0] >> 9) & 0xFu) == 4u)
			return 0;
	}
	return -ETIMEDOUT;
}

/* ---------------- bring-up ---------------------------------------- */

static int card_identify_once(struct sd_card *card);
static int sd_card_init(struct sd_card *card);

/** One identification pass: reset, voltage probe, OCR polling,
 *  CID/CSD decode, select, bus/clock setup, block length.
 *  Returns 0 with card->ready set, or a negative errno. */
static int card_identify_once(struct sd_card *card)
{
	struct sd_host_req req = {0};
	bool v2 = false;
	int rc;

	/* Identification rate first: the bus powers up with the
	 * card clock (<= 400 kHz per spec). */
	rc = sd_host_set_clock(card, 400000u);
	if (rc != 0) {
		return rc;
	}

	req.opcode = CMD_GO_IDLE;
	req.resp = SD_RESP_NONE;
	rc = sd_host_request(card, &req);
	if (rc != 0) {
		return rc;
	}

	/* CMD8: only spec-2.0+ cards answer the voltage echo; a
	 * timeout means an SDSC v1 card (or no card at all). */
	req.opcode = CMD_SEND_IF_COND;
	req.arg = CMD8_VOLTAGE_27_36 | CMD8_CHECK_PATTERN;
	req.resp = card->is_spi ? SD_RESP_R7 : SD_RESP_SHORT;
	req.raw = true;
	rc = sd_host_request(card, &req);
	if (rc == 0 && (req.response[0] & 0xFFu) == CMD8_CHECK_PATTERN) {
		v2 = true;
	} else if (rc != -ETIMEDOUT && rc != 0) {
		return rc;
	} else {
	}

	/* ACMD41: poll until the card finishes its power-up.  HCS in
	 * the argument tells the card the host can serve high
	 * capacity; CCS in the OCR tells us it is.
	 *
	 * The busy indication differs by mode: native ACMD41 returns
	 * an R3 whose OCR busy bit (31) clears when done; SPI mode
	 * answers R1-only, and the in-idle bit (R1 bit 0) clears when
	 * done -- no OCR payload there.  On the native bus R3 has no
	 * CRC, so a marginal CMD line can flip its payload bits: the
	 * ready state must hold for two consecutive reads before the
	 * card is trusted. */
	card->type = v2 ? SD_CARD_SDSC_V2 : SD_CARD_SDSC_V1;

	/* Probing ACMD41 (arg 0) first: some cards never leave the
	 * busy state when the initializing ACMD41 arrives without a
	 * probe ahead of it (Zephyr documents the same sequence).
	 * Its response is ignored -- it only starts the card's
	 * power-up engine. */
	rc = card_app_cmd(card, 0u);
	if (rc == 0) {
		struct sd_host_req probe = {
			.opcode = ACMD_SEND_OP_COND,
			.resp = card->is_spi ? SD_RESP_SHORT : SD_RESP_R3,
			.raw = true,
		};

		(void)sd_host_request(card, &probe);
	}
	for (volatile unsigned d = 0u; d < 20000u; d++)
		; /* ~100 us at 168 MHz */

	req.opcode = ACMD_SEND_OP_COND;
	req.arg = OCR_VOLTAGE_WINDOW | (v2 ? OCR_HCS : 0u);
	req.resp = card->is_spi ? SD_RESP_SHORT : SD_RESP_R3;
	req.raw = true;
	unsigned ready = 0u;

	for (unsigned t = 0u; t < ACMD41_BUSY_TRIES; t++) {
		rc = card_app_cmd(card, 0u);
		if (rc != 0) {
			return rc;
		}
		rc = sd_host_request(card, &req);
		if (rc != 0) {
			return rc;
		}
		uint32_t word = req.response[0];
		bool done = card->is_spi ? ((word & R1_IDLE) == 0u) : ((word & OCR_BUSY) == 0u);

		if (done) {
			if (++ready >= 2u)
				break;
		} else {
			ready = 0u;
		}
	}
	if (ready < 2u) {
		return -ETIMEDOUT; /* never left the busy state */
	}

	if (card->is_spi) {
		/* SPI mode reads the OCR (and with it CCS) through
		 * CMD58, R1 + 4 bytes. */
		req.opcode = CMD_READ_OCR;
		req.arg = 0u;
		req.resp = SD_RESP_R3;
		req.raw = true;
		rc = sd_host_request(card, &req);
		if (rc != 0) {
			return rc;
		}
	}
	if (v2 && (req.response[0] & OCR_CCS) != 0u)
		card->type = SD_CARD_SDHC;

	/* CID: identification data (manufacturer, product, serial).
	 * Native: CMD2 with a 136-bit R2 response in RESP1..4.  SPI:
	 * CMD10 with the CID as a 16-byte big-endian data read. */
	if (card->is_spi) {
		uint8_t cid[16];

		req.opcode = CMD_SEND_CID;
		req.arg = 0u;
		req.resp = SD_RESP_SHORT;
		req.raw = true;
		req.buf = cid;
		req.bytes = sizeof(cid);
		req.read = true;
		rc = sd_host_request(card, &req);
		if (rc != 0) {
			return rc;
		}
		card->mid = cid[0];
		card->oid = ((uint16_t)cid[1] << 8) | cid[2];
		for (unsigned i = 0u; i < 5u; i++)
			card->pnm[i] = cid[3u + i];
		card->pnm[5] = '\0';
		card->psn = ((uint32_t)cid[8] << 24) | ((uint32_t)cid[9] << 16) |
			    ((uint32_t)cid[10] << 8) | cid[11];
	} else {
		req.opcode = CMD_ALL_SEND_CID;
		req.arg = 0u;
		req.resp = SD_RESP_LONG;
		req.raw = true;
		req.buf = NULL;
		rc = sd_host_request(card, &req);
		if (rc != 0) {
			return rc;
		}
		card->mid = req.response[0] >> 24;
		card->oid = (req.response[0] >> 8) & 0xFFFFu;
		card->pnm[0] = (uint8_t)req.response[0];
		card->pnm[1] = req.response[1] >> 24;
		card->pnm[2] = req.response[1] >> 16;
		card->pnm[3] = req.response[1] >> 8;
		card->pnm[4] = (uint8_t)req.response[1];
		card->pnm[5] = '\0';
		card->psn = ((req.response[1] & 0xFFu) << 24) | (req.response[2] >> 8);
	}

	if (!card->is_spi) {
		/* New RCA: moves the card from identification into
		 * data transfer mode.  R6 carries the RCA in the
		 * upper half -- skip R1-style error-bit checking
		 * there.  (SPI mode has no RCA; CS is the selection.) */
		req.opcode = CMD_SEND_REL_ADDR;
		req.arg = 0u;
		req.resp = SD_RESP_SHORT;
		req.raw = true;
		req.buf = NULL;
		rc = sd_host_request(card, &req);
		if (rc != 0) {
			return rc;
		}
		card->rca = req.response[0] >> 16;
		if (card->rca == 0u) {
			return -EIO;
		}
	}

	/* CSD: the geometry source (capacity decode differs between
	 * CSD v1.0 on SDSC and v2.0 on SDHC/SDXC).  Native: CMD9
	 * long response; SPI: CMD9 with a 16-byte data read. */
	if (card->is_spi) {
		uint8_t csd[16];

		req.opcode = CMD_SEND_CSD;
		req.arg = 0u;
		req.resp = SD_RESP_SHORT;
		req.raw = true;
		req.buf = csd;
		req.bytes = sizeof(csd);
		req.read = true;
		rc = sd_host_request(card, &req);
		if (rc != 0) {
			return rc;
		}
		for (unsigned i = 0u; i < 4u; i++)
			card->csd[i] = ((uint32_t)csd[4u * i] << 24) |
				       ((uint32_t)csd[4u * i + 1u] << 16) |
				       ((uint32_t)csd[4u * i + 2u] << 8) | csd[4u * i + 3u];
	} else {
		req.opcode = CMD_SEND_CSD;
		req.arg = card->rca << 16;
		req.resp = SD_RESP_LONG;
		req.raw = true;
		rc = sd_host_request(card, &req);
		if (rc != 0) {
			return rc;
		}
		for (unsigned i = 0u; i < 4u; i++)
			card->csd[i] = req.response[i];
	}

	if ((card->csd[0] >> 30) == 1u) {
		/* CSD v2.0: C_SIZE [69:48], capacity in 512 KiB
		 * units -- always 512-byte logical blocks. */
		uint32_t csize = ((card->csd[2] & 0x3Fu) << 16) | (card->csd[2] >> 16);

		card->block_count = (csize + 1u) * 1024u;
	} else {
		/* CSD v1.0: C_SIZE [73:62], C_SIZE_MULT [49:47],
		 * READ_BL_LEN [83:80]; normalize to 512-byte blocks. */
		uint32_t read_bl_len = (card->csd[1] >> 16) & 0xFu;
		uint32_t csize = ((card->csd[1] & 0x3FFu) << 2) | (card->csd[2] >> 30);
		uint32_t cmult = (((card->csd[2] >> 16) & 0x3u) << 1) | ((card->csd[3] >> 15) & 1u);
		uint32_t shift = cmult + 2u;

		if (read_bl_len > 9u)
			shift += read_bl_len - 9u;
		card->block_count = (csize + 1u) << shift;
	}

	if (!card->is_spi) {
		/* Select the card (into transfer state), then the
		 * transfer clock and the 4-bit bus.  SPI mode has no
		 * select or width: CS is the selection, the bus is
		 * 1 bit by definition. */
		req.opcode = CMD_SEL_DESEL;
		req.arg = card->rca << 16;
		req.resp = SD_RESP_SHORT;
		req.raw = true;
		rc = sd_host_request(card, &req);
		if (rc != 0) {
			return rc;
		}

		rc = sd_host_set_clock(card, 16000000u);
		if (rc != 0) {
			return rc;
		}

		rc = sd_host_set_bus_width(card, 4u);
		if (rc != 0) {
			return rc;
		}
	} else {
		/* SPI transfer rate (the host maps it to its bit
		 * clock). */
		rc = sd_host_set_clock(card, 2000000u);
		if (rc != 0) {
			return rc;
		}
	}

	if (card->type != SD_CARD_SDHC) {
		/* SDSC addresses bytes natively; force the block
		 * length the API speaks.  SDHC ignores CMD16. */
		req.opcode = CMD_SET_BLOCKLEN;
		req.arg = SD_BLOCK_SIZE;
		req.resp = SD_RESP_SHORT;
		req.raw = false;
		rc = sd_host_request(card, &req);
		if (rc != 0) {
			return rc;
		}
	}

	card->ready = true;
	return 0;
}

int sd_init(const struct device *host_dev, struct sd_card *card)
{
	/* Bind the caller's card context to the host: the device's
	 * api IS the host contract table (the only ops table in the
	 * stack), and the SPI-mode flag rides with it. */
	const struct sd_host_ops *ops = host_dev ? host_dev->api : NULL;

	if (ops == NULL || ops->request == NULL)
		return -ENODEV;

	card->dev = host_dev;
	card->is_spi = ops->spi_mode;
	return sd_card_init(card);
}

int sd_card_init(struct sd_card *card)
{
	/* Zephyr's SD_RESTART pattern: a marginal CMD line (microSD
	 * adapters are notorious) can corrupt an unprotected R3
	 * payload or drop a response entirely, so a failed
	 * identification restarts from a fresh CMD0 reset. */
	int rc = 0;

	for (unsigned attempt = 0u; attempt < 3u; attempt++) {
		rc = card_identify_once(card);

		if (rc == 0)
			return 0;
	}
	return rc;
}

int sd_get_info(struct sd_card *card, struct sd_card_info *info)
{
	if (info == NULL)
		return -EINVAL;
	if (!card->ready)
		return -ENODEV;

	info->type = card->type;
	info->manufacturer_id = card->mid;
	info->oem_id = card->oid;
	info->name[0] = card->pnm[0];
	info->name[1] = card->pnm[1];
	info->name[2] = card->pnm[2];
	info->name[3] = card->pnm[3];
	info->name[4] = card->pnm[4];
	info->name[5] = '\0';
	info->serial = card->psn;
	info->rca = card->rca;
	info->block_size = SD_BLOCK_SIZE;
	info->block_count = card->block_count;
	return 0;
}

/* ---------------- block I/O --------------------------------------- */

static int card_validate(struct sd_card *card, uint32_t start, uint32_t count)
{
	if (!card->ready || count == 0u)
		return -EINVAL;
	if (start > UINT32_MAX / SD_BLOCK_SIZE || start + count > card->block_count)
		return -EINVAL;
	if (count > (0x1FFFFFFu / SD_BLOCK_SIZE))
		return -EINVAL; /* the DLEN data counter is 25 bits */
	return 0;
}

int sd_read_blocks(struct sd_card *card, uint8_t *buf, uint32_t start, uint32_t count)
{
	struct sd_host_req req = {0};
	int rc;

	rc = card_validate(card, start, count);
	if (rc != 0)
		return rc;

	req.opcode = count > 1u ? CMD_READ_MULTI : CMD_READ_SINGLE;
	/* SDHC/SDXC are block-addressed (the LBA is the argument);
	 * SDSC wants a byte address. */
	req.arg = (card->type == SD_CARD_SDHC) ? start : start * SD_BLOCK_SIZE;
	req.resp = SD_RESP_SHORT;
	req.buf = buf;
	req.bytes = count * SD_BLOCK_SIZE;
	req.read = true;
	rc = sd_host_request(card, &req);

	if (count > 1u) {
		struct sd_host_req stop = {
			.opcode = CMD_STOP_TRANS,
			.resp = SD_RESP_SHORT,
			.raw = true,
		};

		(void)sd_host_request(card, &stop);
	}
	if (rc != 0) {
		return rc;
	}
	return card_wait_ready(card);
}

int sd_write_blocks(struct sd_card *card, const uint8_t *buf, uint32_t start, uint32_t count)
{
	struct sd_host_req req = {0};
	int rc;

	rc = card_validate(card, start, count);
	if (rc != 0)
		return rc;

	req.opcode = count > 1u ? CMD_WRITE_MULTI : CMD_WRITE_SINGLE;
	/* SDHC/SDXC are block-addressed (the LBA is the argument);
	 * SDSC wants a byte address. */
	req.arg = (card->type == SD_CARD_SDHC) ? start : start * SD_BLOCK_SIZE;
	req.resp = SD_RESP_SHORT;
	req.buf = (uint8_t *)(uintptr_t)buf;
	req.bytes = count * SD_BLOCK_SIZE;
	req.read = false;
	rc = sd_host_request(card, &req);

	if (count > 1u) {
		struct sd_host_req stop = {
			.opcode = CMD_STOP_TRANS,
			.resp = SD_RESP_SHORT,
			.raw = true,
		};

		(void)sd_host_request(card, &stop);
	}
	if (rc != 0) {
		return rc;
	}
	return card_wait_ready(card);
}
