/*
 * Copyright (c) 2026 Chengdong Wang <wangcd91@gmail.com>
 * SPDX-License-Identifier: Apache-2.0
 */

/**
 * @file
 * @brief SD card stack interface: business API + host contract
 *
 * One header, two audiences, the shape of Linux's MMC core
 * (<linux/mmc/core.h> and <linux/mmc/host.h> under one roof):
 *
 *   business code (samples, a future FATFS port's disk layer)
 *   calls the API at the bottom and owns the card context:
 *
 *     static struct sd_card card;
 *
 *     sd_init(DT_ALIAS_SDCARD0, &card);
 *     sd_read_blocks(&card, buf, 0, 1);
 *     sd_get_info(&card, &info);
 *
 *   host drivers (drivers/sd: a native SDIO controller, a
 *   bit-banged SPI-mode host) implement the host contract below
 *   (@ref sd_host_ops) and hang it on their device's
 *   @c dev->api -- the one and only ops table in the stack, so
 *   the @ref sd_init() binding is a single pointer assignment.
 *
 *   the card protocol (subsys/sd/sd_card.c) drives the SD spec
 *   through that contract and carries no global state: one @ref
 *   sd_card per host, any mix of hosts side by side (they may
 *   even share one slot -- the pins are claimed per session, at
 *   each bring-up's first set_clock).
 *
 * The naming is bus-agnostic throughout: a host may be a native
 * SDIO controller or an SPI-mode bit-bang, so nothing here says
 * "sdio".
 */

#ifndef EAS_SD_SD_H
#define EAS_SD_SD_H

#include <errno.h>
#include <stdbool.h>
#include <stdint.h>

#include <eas/device.h>

#ifdef __cplusplus
extern "C" {
#endif

/** Block size the API speaks; forced on the card with CMD16. */
#define SD_BLOCK_SIZE 512u

/** Card family reported in @ref sd_card_info.type. */
#define SD_CARD_SDSC_V1 1u /* standard capacity, spec < 2.0     */
#define SD_CARD_SDSC_V2 2u /* standard capacity, spec >= 2.0    */
#define SD_CARD_SDHC    3u /* high capacity (SDHC/SDXC)         */

/** Card identification and geometry, from CID/CSD. */
struct sd_card_info {
	unsigned type;           /**< SD_CARD_* family               */
	uint8_t manufacturer_id; /**< CID MID                          */
	uint16_t oem_id;         /**< CID OID (ASCII pair)             */
	char name[6];            /**< CID product name, NUL-terminated */
	uint32_t serial;         /**< CID PSN                          */
	uint32_t rca;            /**< relative card address            */
	uint32_t block_size;     /**< always 512                       */
	uint32_t block_count;    /**< logical 512-byte blocks          */
};

/* ---------------- host contract ------------------------------------ */

/** Expected response kind for one command. */
enum sd_resp_type {
	SD_RESP_NONE = 0, /* no response expected (CMD0 native)    */
	SD_RESP_SHORT,    /* 48-bit (R1/R6; native CMD8 uses R7)   */
	SD_RESP_LONG,     /* 136-bit (R2: CID/CSD, native only)    */
	SD_RESP_R3,       /* ACMD41: native R3 / SPI R1 + 4 bytes  */
	SD_RESP_R7        /* CMD8: native R7 / SPI R1 + 4 bytes    */
};

/** One host request: a command, optionally followed by a block
 *  data phase.  @p response always receives RESP1..RESP4 for a
 *  responded command (an SPI-mode host normalizes its R1-based
 *  responses into the same shape: R3/R7 payloads assemble into
 *  @c response[0]). */
struct sd_host_req {
	uint8_t opcode;
	uint32_t arg;
	enum sd_resp_type resp;
	/* skip R1 error-bit validation (R6/R7/status-style responses) */
	bool raw;
	uint32_t response[4];
	uint8_t *buf;   /* NULL: command only                   */
	uint32_t bytes; /* data-phase length when @p buf set    */
	bool read;      /* data direction when @p buf != NULL   */
};

/** Host controller contract -- the whole card protocol ever sees
 *  of the bus hardware.  A host device's @c dev->api points at
 *  its filled-in table. */
struct sd_host_ops {
	/** @brief Send one command (+ optional data phase). */
	int (*request)(const struct device *dev, struct sd_host_req *req);

	/** @brief Run the card clock at @p hz: powers the card
	 *         interface up on the way, and (re-)claims the bus
	 *         pins for this host -- the first call of every
	 *         card bring-up, so hosts sharing one slot hand
	 *         the pins over here.  An SPI host maps @p hz to
	 *         its bit rate. */
	int (*set_clock)(const struct device *dev, unsigned hz);

	/** @brief Native bus width: 1 or 4.  SPI-mode hosts have
	 *        no concept of this and may return 0 unconditionally
	 *        (the card protocol never asks in SPI mode). */
	int (*set_bus_width)(const struct device *dev, unsigned bits);

	/** SPI-mode transport: responses are R1-based, CID/CSD
	 *  arrive as data reads, no RCA/select/bus-width -- the
	 *  protocol trims its flow accordingly.  Set by SPI-mode
	 *  hosts; native controllers leave it false. */
	bool spi_mode;
};

/* ---------------- card context ------------------------------------- */

/** Card context: the protocol layer's state, one per host.
 *  Caller-owned -- allocate it statically (or wherever the disk
 *  layer wants it) and hand it to @ref sd_init.  @p dev is the
 *  host device; its @c dev->api IS the host contract table, so
 *  there is no separate ops pointer to cache. */
struct sd_card {
	const struct device *dev;
	/** SPI-mode transfer (short responses, token data, no
	 *  RCA/select). */
	bool is_spi;
	unsigned type;        /**< SD_CARD_* family                  */
	uint32_t rca;         /**< relative card address (native)    */
	uint32_t csd[4];      /**< raw CSD                           */
	uint32_t block_count; /**< logical 512-byte blocks           */
	uint8_t mid;          /**< CID manufacturer ID               */
	uint16_t oid;         /**< CID OEM/application ID            */
	char pnm[6];          /**< CID product name, NUL-terminated  */
	uint32_t psn;         /**< CID product serial number         */
	bool ready;           /**< card identified and selected      */
};

/** The bound host's contract table (through dev->api). */
static inline const struct sd_host_ops *sd_card_host(const struct sd_card *card)
{
	return card->dev->api;
}

/** Send one command (+ optional data phase) through the host. */
static inline int sd_host_request(struct sd_card *card, struct sd_host_req *req)
{
	return sd_card_host(card)->request(card->dev, req);
}

/** Run the card clock at @p hz (see @ref sd_host_ops). */
static inline int sd_host_set_clock(struct sd_card *card, unsigned hz)
{
	return sd_card_host(card)->set_clock(card->dev, hz);
}

/** Native bus width (see @ref sd_host_ops). */
static inline int sd_host_set_bus_width(struct sd_card *card, unsigned bits)
{
	return sd_card_host(card)->set_bus_width(card->dev, bits);
}

/* ---------------- business API ------------------------------------- */

/**
 * @brief Bind @p card to a host device and run the card
 *        identification sequence.
 *
 * @param host_dev A host device (any driver implementing the
 *                 host contract -- a native SDIO controller or
 *                 a bit-banged SPI-mode host; DT alias macros
 *                 name them).
 * @param card Caller-owned card context, zeroed before the call.
 * @return 0, or a negative errno (-ENODEV when no card answers,
 *         -ETIMEDOUT when one never leaves the busy state).
 */
int sd_init(const struct device *host_dev, struct sd_card *card);

/**
 * @brief Fill @p info with the card's identification and
 *        geometry (the card must be initialized).
 * @return 0, or a negative errno.
 */
int sd_get_info(struct sd_card *card, struct sd_card_info *info);

/**
 * @brief Read @p count 512-byte blocks from LBA @p start into
 *        @p buf.
 * @return 0, or a negative errno.
 */
int sd_read_blocks(struct sd_card *card, uint8_t *buf, uint32_t start, uint32_t count);

/**
 * @brief Write @p count 512-byte blocks at LBA @p start from
 *        @p buf.  Destructive: no erase guards.
 * @return 0, or a negative errno.
 */
int sd_write_blocks(struct sd_card *card, const uint8_t *buf, uint32_t start, uint32_t count);

#ifdef __cplusplus
}
#endif

#endif /* EAS_SD_SD_H */
