/*
 * Copyright (c) 2026 Chengdong Wang <wangcd91@gmail.com>
 *   SPDX-License-Identifier: Apache-2.0
 */

/**
 * @file
 * @brief Target-side FP/SIMD context test (part of test_kernel)
 *
 * Runs on the real board under the live scheduler and timer.  Invoked
 * as part of the "test_kernel" shell command.
 *
 * With ARM64_FP_SUPPORT the FP/SIMD registers are per-thread state:
 * every exception saves them into the frame of the context it
 * interrupted, and the exit path restores those of the thread it
 * returns to.  Nothing in the kernel's own code uses them, so the
 * path is exercised deliberately here.
 *
 * Three worker threads each load q0-q31 with a pattern of their own
 * and pick a rounding mode (fpcr), block -- a context switch -- and
 * check that all of it is still theirs.  While one sleeps the others
 * run and load theirs, so without the save/restore every worker comes
 * back to somebody else's registers.
 *
 * The register choreography is inline assembly: C offers no way to
 * keep values in named registers across a call.  The load and the
 * store are two asm statements with the blocking call in between.
 */

#include <eas/config.h>
#include <eas/thread.h>
#include <eas/sys/printk.h>

#include <stdint.h>

#include "test_kernel.h"

EAS_TEST_DEFINE_COUNTER();

#if defined(__aarch64__) && defined(CONFIG_ARM64_FP_SUPPORT)

/* Same for all three workers, above the shell thread (10): a woken
 * worker preempts the shell at once, and the workers meet only by
 * blocking. */
#define PRIO_WORKER 20
#define FP_WORKERS  3
#define FP_ROUNDS   8

/* v0-v31 as the compiler's inline-asm clobber list spells them.  fpcr is
 * not in it: GCC allocates no system register, and rejects one as a
 * clobber ("unknown register name").  The test changes fpcr behind the
 * compiler's back, which is safe here because nothing between the load
 * and the store computes in floating point: the kernel is built without
 * those registers, and the worker's own code is all integer. */
#define FP_CLOBBERS                                                                             \
	"v0", "v1", "v2", "v3", "v4", "v5", "v6", "v7", "v8", "v9", "v10", "v11", "v12", "v13", \
		"v14", "v15", "v16", "v17", "v18", "v19", "v20", "v21", "v22", "v23", "v24",    \
		"v25", "v26", "v27", "v28", "v29", "v30", "v31"

struct fp_ctx {
	uint64_t pattern[64]; /* two words per q register: this worker's own */
	uint64_t seen[64];    /* what the registers held after the switch */
	uint32_t fpcr;        /* rounding mode to leave in fpcr across it */
	uint32_t bad_regs;    /* bit n: qn came back changed */
	unsigned int fpcr_bad;
	volatile int done;
};

static struct eas_thread fp_threads[FP_WORKERS];
static char fp_stacks[FP_WORKERS][2048];
static struct fp_ctx fp_ctxs[FP_WORKERS];

/* q0-q31 <- pattern, fpcr <- the worker's rounding mode. */
static void fp_load(const struct fp_ctx *ctx)
{
	__asm__ volatile("ldp q0, q1, [%0]\n"
			 "ldp q2, q3, [%0, #32]\n"
			 "ldp q4, q5, [%0, #64]\n"
			 "ldp q6, q7, [%0, #96]\n"
			 "ldp q8, q9, [%0, #128]\n"
			 "ldp q10, q11, [%0, #160]\n"
			 "ldp q12, q13, [%0, #192]\n"
			 "ldp q14, q15, [%0, #224]\n"
			 "ldp q16, q17, [%0, #256]\n"
			 "ldp q18, q19, [%0, #288]\n"
			 "ldp q20, q21, [%0, #320]\n"
			 "ldp q22, q23, [%0, #352]\n"
			 "ldp q24, q25, [%0, #384]\n"
			 "ldp q26, q27, [%0, #416]\n"
			 "ldp q28, q29, [%0, #448]\n"
			 "ldp q30, q31, [%0, #480]\n"
			 "msr fpcr, %1"
			 :
			 : "r"(ctx->pattern), "r"((uint64_t)ctx->fpcr)
			 : FP_CLOBBERS);
}

/* seen <- q0-q31; returns fpcr as it is now. */
static uint32_t fp_store(struct fp_ctx *ctx)
{
	uint64_t fpcr;

	__asm__ volatile("stp q0, q1, [%1]\n"
			 "stp q2, q3, [%1, #32]\n"
			 "stp q4, q5, [%1, #64]\n"
			 "stp q6, q7, [%1, #96]\n"
			 "stp q8, q9, [%1, #128]\n"
			 "stp q10, q11, [%1, #160]\n"
			 "stp q12, q13, [%1, #192]\n"
			 "stp q14, q15, [%1, #224]\n"
			 "stp q16, q17, [%1, #256]\n"
			 "stp q18, q19, [%1, #288]\n"
			 "stp q20, q21, [%1, #320]\n"
			 "stp q22, q23, [%1, #352]\n"
			 "stp q24, q25, [%1, #384]\n"
			 "stp q26, q27, [%1, #416]\n"
			 "stp q28, q29, [%1, #448]\n"
			 "stp q30, q31, [%1, #480]\n"
			 "mrs %0, fpcr"
			 : "=&r"(fpcr)
			 : "r"(ctx->seen)
			 : FP_CLOBBERS);

	return (uint32_t)fpcr;
}

static void fp_worker(void *arg)
{
	struct fp_ctx *ctx = arg;

	for (int round = 0; round < FP_ROUNDS; round++) {
		fp_load(ctx);
		eas_thread_sleep(1);
		if (fp_store(ctx) != ctx->fpcr)
			ctx->fpcr_bad++;

		for (int r = 0; r < 32; r++) {
			if (ctx->seen[2 * r] != ctx->pattern[2 * r] ||
			    ctx->seen[2 * r + 1] != ctx->pattern[2 * r + 1])
				ctx->bad_regs |= 1u << r;
		}
	}

	/* Leave this thread with the default rounding mode. */
	__asm__ volatile("msr fpcr, xzr");

	ctx->done = 1;
}

static void test_registers_survive_a_switch(void)
{
	int finished = 0;
	unsigned int fpcr_bad = 0;
	uint32_t bad_regs = 0;

	for (int w = 0; w < FP_WORKERS; w++) {
		struct fp_ctx *ctx = &fp_ctxs[w];

		/* Every register gets a word that names both the worker and
		 * the register, so a mismatch can be attributed. */
		for (int r = 0; r < 32; r++) {
			ctx->pattern[2 * r] =
				0x5A00000000000000ull | ((uint64_t)w << 32) | (uint64_t)(2 * r);
			ctx->pattern[2 * r + 1] =
				0xA500000000000000ull | ((uint64_t)w << 32) | (uint64_t)(2 * r + 1);
		}
		/* fpcr.RMode (bits 23:22): 00 round-to-nearest is the default,
		 * 01/10/11 are towards +inf / -inf / zero -- one each. */
		ctx->fpcr = (uint32_t)(w + 1) << 22;
		ctx->bad_regs = 0;
		ctx->fpcr_bad = 0;
		ctx->done = 0;

		/* Each worker outranks the shell and runs as soon as it is
		 * created: it loads its registers and blocks, and only then
		 * is the next one created. */
		eas_thread_create(&fp_threads[w], "fp", PRIO_WORKER, fp_stacks[w],
				  sizeof(fp_stacks[w]), fp_worker, ctx);
	}

	eas_tick_t deadline = eas_tick_get() + EAS_MS_TO_TICKS(500);
	for (;;) {
		finished = 0;
		for (int w = 0; w < FP_WORKERS; w++)
			finished += fp_ctxs[w].done;
		if (finished == FP_WORKERS || (int32_t)(eas_tick_get() - deadline) >= 0)
			break;
		eas_thread_sleep(10);
	}

	for (int w = 0; w < FP_WORKERS; w++) {
		const struct fp_ctx *ctx = &fp_ctxs[w];

		fpcr_bad += ctx->fpcr_bad;
		bad_regs |= ctx->bad_regs;
		if (ctx->bad_regs != 0 || ctx->fpcr_bad != 0) {
			printk("  worker %d came back with: fpcr changed %u time(s), registers", w,
			       ctx->fpcr_bad);
			for (int r = 0; r < 32; r++) {
				if (ctx->bad_regs & (1u << r))
					printk(" q%d", r);
			}
			printk("\n");
		}
	}

	TEST_ASSERT_EQ(finished, FP_WORKERS, "FP workers did not finish");
	TEST_ASSERT_EQ(fpcr_bad, 0, "fpcr (rounding mode) changed across a context switch");
	TEST_ASSERT_EQ(bad_regs, 0, "FP/SIMD registers changed across a context switch");
	printk("  q0-q31 and fpcr survive a context switch (%d workers x %d switches) OK\n",
	       FP_WORKERS, FP_ROUNDS);
}

int test_fp_run(void)
{
	EAS_TEST_RESET();
	printk("\n[test_fp] running...\n");

	test_registers_survive_a_switch();

	if (EAS_TEST_FAILURES() == 0)
		printk("[test_fp] ALL PASSED\n");
	else
		printk("[test_fp] %d FAILURE(S)\n", EAS_TEST_FAILURES());

	return EAS_TEST_FAILURES();
}

#else /* this build does not carry the FP/SIMD registers per thread */

int test_fp_run(void)
{
	EAS_TEST_RESET();
	printk("\n[test_fp] skipped: this build does not use the FP/SIMD registers\n");
	return 0;
}

#endif
