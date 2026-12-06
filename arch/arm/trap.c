/*
 * Copyright (c) 2026 Chengdong Wang <wangcd91@gmail.com>
 * SPDX-License-Identifier: Apache-2.0
 */

/**
 * @file
 * @brief ARMv7-M exception dispatchers (C side)
 *
 * Everything the asm entry in head.S calls: SVC (syscall) decode,
 * SysTick and NVIC dispatch into the kernel IRQ table, and the
 * fault printer.  Scheduling requests never switch directly -- they
 * set g_switch_target and let the asm exit tail pend PendSV.
 */

#include <eas/config.h>
#include <eas/arch.h>
#include <eas/fatal.h>
#include <eas/irq.h>
#include <eas/syscall.h>
#include <eas/sys/printk.h>

#include "cortexm.h"
#ifdef CONFIG_ARMV8_M
#include "armv8m.h"
#endif
#include "cortexm_context.h"
#include "cortexm_irq.h"

#include "sched.h"

/* ---------------- SVC / syscall --------------------------------- */

void cortexm_svc_dispatch(uint32_t *frame)
{
	/* The asm entry passes the stacked basic frame; the syscall
	 * number rides r3 and the argument r0 (see syscall.c).
	 * Hardware stacks the return pc past the svc instruction, so
	 * no fixup is needed here. */
	uint32_t nr = frame[CORTEXM_HW_R3];

	g_isr_nest_count++;

	switch (nr) {
		case EAS_SYS_YIELD:
			ksched_resched();
			break;
		case EAS_SYS_START:
			g_switch_target = (struct eas_thread *)frame[CORTEXM_HW_R0];
			break;
		default:
			printk("[arm] unknown syscall %u\n", nr);
			break;
	}

	g_isr_nest_count--;
}

/* ---------------- SysTick --------------------------------------- */

void cortexm_systick_dispatch(void)
{
	g_isr_nest_count++;
	eas_irq_dispatch(EAS_IRQ_ARM_SYS_TICK);
	g_isr_nest_count--;
}

/* ---------------- external interrupts --------------------------- */

void cortexm_irq_dispatch(unsigned int hw_irq)
{
	g_isr_nest_count++;
	eas_irq_dispatch(EAS_IRQ_ARM_EXT_BASE + hw_irq);
	g_isr_nest_count--;
}

/* ---------------- faults ---------------------------------------- */

/**
 * Print the fault context, then stop the system through eas_panic().
 * @p exc_return's bit 2 told the asm entry which stack holds the
 * frame (already resolved, passed as @p frame).
 */
void cortexm_fault(uint32_t *frame, uint32_t exc_return)
{
	uint32_t cfsr = sys_read32(CORTEXM_SCB_CFSR);
	uint32_t hfsr = sys_read32(CORTEXM_SCB_HFSR);

	printk("\n[arm] fault: exc_return=%08x\n", exc_return);
	printk("[arm] pc=%08x lr=%08x xpsr=%08x\n", frame[CORTEXM_HW_PC], frame[CORTEXM_HW_LR],
	       frame[CORTEXM_HW_PSR]);
	printk("[arm] r0=%08x r1=%08x r2=%08x r3=%08x r12=%08x\n", frame[CORTEXM_HW_R0],
	       frame[CORTEXM_HW_R1], frame[CORTEXM_HW_R2], frame[CORTEXM_HW_R3],
	       frame[CORTEXM_HW_R12]);
	printk("[arm] frame=%08x cfsr=%08x hfsr=%08x bfar=%08x mmfar=%08x\n", (uint32_t)frame, cfsr,
	       hfsr, sys_read32(CORTEXM_SCB_BFAR), sys_read32(CORTEXM_SCB_MMFAR));
#ifdef CONFIG_ARMV8_M
	/* v8-M Mainline: the secure-fault status is the only fault
	 * class CFSR does not cover; interesting even on a kernel
	 * that runs secure-only (attribution-unit violations on
	 * speculative accesses show up here). */
	printk("[arm] sfsr=%08x sfar=%08x\n", sys_read32(ARMV8M_SCB_SFSR),
	       sys_read32(ARMV8M_SCB_SFAR));
#endif

	struct eas_thread *cur = g_current_thread;

	if (cur != NULL)
		printk("[arm] faulted thread: %s (stack %08x..%08x sp-saved %08x)\n",
		       eas_thread_get_name(cur), (uint32_t)eas_thread_get_stack_base(cur),
		       (uint32_t)eas_thread_get_stack_base(cur) +
			       (uint32_t)eas_thread_get_stack_size(cur),
		       (uint32_t)eas_thread_sp_get(cur));
	else
		printk("[arm] faulted before any thread was current\n");

	/* The common stop (kernel/fatal.c): the board hook runs, and every
	 * interrupt is masked before the wait. */
	eas_panic("fatal exception (context above)");
}
