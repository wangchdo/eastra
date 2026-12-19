/* SPDX-License-Identifier: Apache-2.0 */
#include <eas/arch.h>
#include <eas/shell.h>
#include <eas/sys/printk.h>
#include <eas/thread.h>
#include "test_kernel.h"
#include "tc3xx_soc.h"
#include "tricore.h"

static struct eas_thread worker;
static char worker_stack[2048];
static volatile unsigned int completed;

__attribute__((noinline)) unsigned int test_tricore_free_csa(void)
{
	unsigned int key = arch_irq_lock();

	tc_dsync();
	uint32_t link = tc_fcx() & TC_PCXI_MASK;
	unsigned int count = 0;

	while (link != 0 && count <= CONFIG_TRICORE_CSA_COUNT) {
		link = tc_csa_addr(link)[0] & TC_PCXI_MASK;
		count++;
	}
	arch_irq_restore(key);
	return count;
}

static void return_worker(void *arg)
{
	(void)arg;
	completed++;
}

static void wake_worker(void *arg)
{
	(void)arg;
	eas_thread_sleep(5);
	completed++;
}

static bool preemption_check(int priority)
{
	completed = 0;
	if (eas_thread_create(&worker, "tc_wake", priority, worker_stack, sizeof(worker_stack),
			      wake_worker, NULL) == NULL)
		return false;
	register uint32_t upper __asm__("d8") = 0x12345678;
	register uint32_t lower __asm__("d4") = 0x87654321;
	uint32_t start = tc_read32(TC3XX_STM0_TIM0);

	/* No yield or sleep: only STM interrupt preemption can run the worker.
	 * Keep both CSA register classes live throughout the spin. */
	while (completed == 0 && tc_read32(TC3XX_STM0_TIM0) - start < CONFIG_TC3XX_STM_HZ / 10) {
		__asm__ volatile("" : "+d"(upper), "+d"(lower));
	}
	__asm__ volatile("" : "+d"(upper), "+d"(lower));
	bool ok = completed == 1 && upper == 0x12345678 && lower == 0x87654321;

	eas_thread_delete(&worker);
	eas_thread_sleep(10);
	return ok;
}

static void test_tricore_cmd(struct eas_shell_cmd *self, uint32_t argc, char *argv[])
{
	(void)self;
	(void)argc;
	(void)argv;
	int priority = eas_thread_get_priority(eas_thread_current());
	bool ok = true;

	printk("[test_tricore] CSA reuse and interrupt preemption\n");
	eas_thread_sleep(20); /* allow the idle reaper to settle before counting */
	unsigned int before = test_tricore_free_csa();

	completed = 0;
	for (unsigned int i = 0; i < 1000; i++) {
		/* Higher priority worker exits before create returns. Immediate reuse
		 * deliberately exercises the not-yet-reaped static-TCB path. */
		if (eas_thread_create(&worker, "tc_return", priority + 1, worker_stack,
				      sizeof(worker_stack), return_worker, NULL) == NULL ||
		    completed != i + 1) {
			ok = false;
			break;
		}
	}
	eas_thread_delete(&worker);
	eas_thread_sleep(20);
	for (unsigned int i = 0; i < 1000; i++) {
		/* This worker never runs: deleting it must release its initial pair. */
		if (eas_thread_create(&worker, "tc_delete", priority - 1, worker_stack,
				      sizeof(worker_stack), return_worker, NULL) == NULL) {
			ok = false;
			break;
		}
		eas_thread_delete(&worker);
	}
	unsigned int after = test_tricore_free_csa();

	ok = ok && before == after;
	printk("[test_tricore] CSA free before=%u after=%u %s\n", before, after,
	       ok ? "PASS" : "FAIL");
	bool preempt_ok = preemption_check(priority + 1);

	printk("[test_tricore] IRQ preemption and D4/D8 %s\n", preempt_ok ? "PASS" : "FAIL");
	printk("[test_tricore] %s\n", ok && preempt_ok ? "ALL PASSED" : "FAILED");
}

EAS_SHELL_CMD_ADD(test_tricore, test_tricore_cmd, "TriCore CSA lifetime and IRQ context tests");
