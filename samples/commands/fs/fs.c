/*
 * Copyright (c) 2026 Chengdong Wang <wangcd91@gmail.com>
 * SPDX-License-Identifier: Apache-2.0
 */

/**
 * @file
 * @brief "fs" shell command -- FATFS-on-SD exercise
 *
 * One command, subcommand-style, over drive 0 (the board's SD card
 * slot through subsys/fs/fatfs_disk.c):
 *
 *   fs mkfs            format the card (FAT/FAT32, FM_ANY)
 *   fs mount           force-mount now (other commands lazy-mount)
 *   fs ls [path]       list a directory
 *   fs cat <path>      dump a text file
 *   fs write <p> <t>   create/overwrite <p> with the words <t>
 *   fs rm <path>       delete a file or (empty) directory
 *   fs mkdir <path>    create a directory
 *   fs info            volume sizes + card geometry
 *
 * The card comes up lazily inside the first volume access, so a
 * boot without a card just means every command reports the mount
 * error.
 */

#include <errno.h>
#include <stdbool.h>
#include <string.h>

#include <ff.h>
#include <eas/init.h>
#include <eas/shell.h>
#include <eas/sys/printk.h>
#include <eas/compiler.h>

/* Shell-thread stack is tight: volume object and I/O buffers are
 * static, and the shell commands serialize on one thread anyway.
 * They also total ~5.7 KB, so they live in the external FSMC SRAM
 * (.ext_ram; NOLOAD, never cleared at boot -- hence fs_bss_clear
 * below, since the FatFS objects expect zero-initialization). */
static FATFS s_fs EAS_EXT_RAM;
static DIR s_dir EAS_EXT_RAM;
static FIL s_fil EAS_EXT_RAM;
static uint8_t s_buf[512] EAS_EXT_RAM;
static uint8_t s_mkfs_work[4096] EAS_EXT_RAM;

/* Clear the NOLOAD .ext_ram objects once before main(): APP runs
 * long after dt_init_early() configured the FSMC bank. */
static int fs_bss_clear(void)
{
	memset(&s_fs, 0, sizeof(s_fs));
	memset(&s_dir, 0, sizeof(s_dir));
	memset(&s_fil, 0, sizeof(s_fil));
	return 0;
}
EAS_SYS_INIT(fs_bss_clear, APP, 0);

static FRESULT ensure_mounted(void)
{
	/* Registration is idempotent; the volume access behind each
	 * operation brings the card up (disk_initialize). */
	return f_mount(&s_fs, "", 0);
}

static const char *fr_name(FRESULT fr)
{
	static const char *names[] = {
		"OK",
		"DISK_ERR",
		"INT_ERR",
		"NOT_READY",
		"NO_FILE",
		"NO_PATH",
		"INVALID_NAME",
		"DENIED",
		"EXIST",
		"INVALID_OBJECT",
		"WRITE_PROTECTED",
		"INVALID_DRIVE",
		"NOT_ENABLED",
		"NO_FILESYSTEM",
		"MKFS_ABORTED",
		"TIMEOUT",
		"LOCKED",
		"NOT_ENOUGH_CORE",
		"TOO_MANY_OPEN_FILES",
		"INVALID_PARAMETER",
	};
	return fr < sizeof(names) / sizeof(names[0]) ? names[fr] : "?";
}

static const char *basename_of(const char *path)
{
	const char *base = strrchr(path, '/');

	return base != NULL ? base + 1 : path;
}

static void cmd_ls(const char *path)
{
	FRESULT fr = f_opendir(&s_dir, path);

	if (fr != FR_OK) {
		printk("fs: opendir %s: %s (%d)\n", path, fr_name(fr), fr);
		return;
	}

	for (;;) {
		FILINFO fno;
		UINT n = 0;

		fr = f_readdir(&s_dir, &fno);
		if (fr != FR_OK || fno.fname[0] == '\0')
			break;

		printk("  %-12s %8u  %s\n", fno.fname, (unsigned)fno.fsize,
		       (fno.fattrib & AM_DIR) != 0u ? "DIR" : "");
		n++;
		(void)n;
	}
	(void)f_closedir(&s_dir);
	printk("fs: %s listed\n", path);
}

static void cmd_cat(const char *path)
{
	FRESULT fr = f_open(&s_fil, path, FA_READ);

	if (fr != FR_OK) {
		printk("fs: open %s: %s (%d)\n", path, fr_name(fr), fr);
		return;
	}

	for (;;) {
		UINT got = 0;

		fr = f_read(&s_fil, s_buf, sizeof(s_buf) - 1u, &got);
		if (fr != FR_OK) {
			printk("\nfs: read %s: %s (%d)\n", path, fr_name(fr), fr);
			(void)f_close(&s_fil);
			return;
		}
		if (got == 0u)
			break;
		/* Text assumed: NUL-terminate the chunk for printk.
		 * Binary output goes through 'sd read' instead. */
		s_buf[got] = '\0';
		printk("%s", (const char *)s_buf);
	}
	(void)f_close(&s_fil);
	printk("\n");
}

static void cmd_write(uint32_t argc, char *argv[])
{
	FRESULT fr = f_open(&s_fil, argv[2], FA_CREATE_ALWAYS | FA_WRITE);

	if (fr != FR_OK) {
		printk("fs: open %s: %s (%d)\n", argv[2], fr_name(fr), fr);
		return;
	}

	UINT wrote = 0;
	UINT total = 0;

	for (uint32_t i = 3u; i < argc; i++) {
		fr = f_write(&s_fil, argv[i], strlen(argv[i]), &wrote);
		if (fr == FR_OK && i + 1u < argc)
			fr = f_write(&s_fil, " ", 1u, &wrote);
		if (fr != FR_OK)
			break;
		total += wrote;
	}
	if (argc <= 3u)
		total = 0; /* 'fs write p' creates an empty file */

	if (fr == FR_OK) {
		fr = f_write(&s_fil, "\n", 1u, &wrote);
		total += wrote;
	}
	if (fr != FR_OK) {
		printk("fs: write %s: %s (%d)\n", argv[2], fr_name(fr), fr);
	} else {
		printk("fs: wrote %u bytes to %s\n", total, argv[2]);
	}
	(void)f_close(&s_fil);
}

static void cmd_info(void)
{
	static FATFS *fs_out;
	DWORD free_clusters = 0;
	FRESULT fr = f_getfree("", &free_clusters, &fs_out);

	if (fr != FR_OK) {
		printk("fs: getfree: %s (%d)\n", fr_name(fr), fr);
		return;
	}

	/* Cluster geometry lives in the mounted volume object. */
	printk("fs: %u clusters free x %u bytes/cluster\n", (unsigned)free_clusters,
	       (unsigned)s_fs.csize * 512u);
	printk("fs: (card geometry: 'sd' command)\n");
}

static void fs_cmd(struct eas_shell_cmd *self, uint32_t argc, char *argv[])
{
	(void)self;

	if (argc < 2u) {
		printk("usage: fs mkfs|mount|ls [path]|cat <p>|write <p> <t>|"
		       "rm <p>|mkdir <p>|info\n");
		return;
	}

	if (strcmp(argv[1], "mkfs") == 0) {
		FRESULT fr = ensure_mounted();

		if (fr == FR_OK)
			fr = f_mkfs("", NULL, s_mkfs_work, sizeof(s_mkfs_work));
		printk("fs: mkfs: %s (%d)\n", fr_name(fr), fr);
		return;
	}

	if (strcmp(argv[1], "mount") == 0) {
		FRESULT fr = f_mount(&s_fs, "", 1); /* forced: mount now */

		printk("fs: mount: %s (%d)\n", fr_name(fr), fr);
		return;
	}

	if (strcmp(argv[1], "ls") == 0) {
		FRESULT fr = ensure_mounted();

		if (fr == FR_OK)
			cmd_ls(argc >= 3u ? argv[2] : "/");
		return;
	}

	if (strcmp(argv[1], "cat") == 0) {
		if (argc < 3u) {
			printk("usage: fs cat <path>\n");
			return;
		}
		if (ensure_mounted() == FR_OK)
			cmd_cat(argv[2]);
		return;
	}

	if (strcmp(argv[1], "write") == 0) {
		if (argc < 3u) {
			printk("usage: fs write <path> [words...]\n");
			return;
		}
		if (ensure_mounted() == FR_OK)
			cmd_write(argc, argv);
		return;
	}

	if (strcmp(argv[1], "rm") == 0 || strcmp(argv[1], "mkdir") == 0) {
		bool mkdir = strcmp(argv[1], "mkdir") == 0;

		if (argc < 3u) {
			printk("usage: fs %s <path>\n", argv[1]);
			return;
		}
		if (ensure_mounted() != FR_OK)
			return;
		FRESULT fr = mkdir ? f_mkdir(argv[2]) : f_unlink(argv[2]);

		printk("fs: %s %s: %s (%d)\n", argv[1], basename_of(argv[2]), fr_name(fr), fr);
		return;
	}

	if (strcmp(argv[1], "info") == 0) {
		if (ensure_mounted() == FR_OK)
			cmd_info();
		return;
	}

	printk("usage: fs mkfs|mount|ls [path]|cat <p>|write <p> <t>|"
	       "rm <p>|mkdir <p>|info\n");
}

EAS_SHELL_CMD_ADD(fs, fs_cmd, "FATFS on SD: mkfs|mount|ls|cat|write|rm|mkdir|info");
