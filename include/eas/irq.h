/*
 * Copyright (c) 2026 Chengdong Wang <wangcd91@gmail.com>
 * SPDX-License-Identifier: Apache-2.0
 */

/**
 * @file
 * @brief Kernel interrupt dispatch interface
 *
 * A single flat IRQ number space managed by the kernel.  Each arch port
 * maps its hardware interrupt sources (timer, software, external, etc.)
 * into this space via constants defined in <arch_irq.h>.  Drivers
 * and kernel subsystems attach handlers with eas_irq_attach() (or
 * eas_irq_connect() for a hardware line); the
 * arch trap entry calls eas_irq_dispatch() for every interrupt.
 *
 * The table is statically allocated and indexed by IRQ number, so
 * dispatch is O(1).  Unregistered IRQs are silently ignored (optionally
 * logged in debug builds).
 *
 * IRQ number allocation:
 *
 *   0 .. EAS_IRQ_ARCH_BASE-1            reserved / kernel-internal
 *   EAS_IRQ_ARCH_BASE .. EAS_NR_IRQS-1  arch-defined (timer, ext, PLIC, ...)
 *
 * The arch layer's <arch_irq.h> defines EAS_IRQ_ARCH_BASE and the
 * individual IRQ source numbers within the arch range.
 */

#ifndef EAS_IRQ_H
#define EAS_IRQ_H

#include <stdint.h>
#include <stdbool.h>
#include <eas/config.h>

#ifdef __cplusplus
extern "C" {
#endif

/**
 * Default total number of IRQ slots in the dispatch table.  An arch or
 * board may override this via Kconfig / -D if it needs more.
 */
#ifndef CONFIG_NR_IRQS
#define CONFIG_NR_IRQS 64
#endif

/** Total number of IRQ slots. */
#define EAS_NR_IRQS CONFIG_NR_IRQS

/**
 * @brief Interrupt service routine signature.
 *
 * @param irq  The IRQ number that fired.
 * @param arg  User-provided argument registered with the handler.
 */
typedef void (*eas_irq_handler_t)(int irq, void *arg);

/**
 * @brief Attach a handler to kernel IRQ @p irq.
 *
 * If a handler was already attached for @p irq it is replaced.
 *
 * @param irq     IRQ number to attach to.
 * @param handler ISR function.
 * @param arg     Opaque argument passed to the handler when invoked.
 *
 * @return 0 on success, -EINVAL if @p irq is out of range.
 */
int eas_irq_attach(int irq, eas_irq_handler_t handler, void *arg);

/**
 * @brief Connect a hardware interrupt source to a driver handler.
 *
 * The kernel-facing API for drivers: registers @p handler for the
 * hardware line @p hw_irq and enables the line at the interrupt
 * controller, hiding the arch-specific translation (e.g. PLIC source
 * id -> kernel IRQ number) and controller programming behind the
 * arch port.  Drivers never touch the arch IRQ headers directly.
 *
 * The handler is registered before the line is enabled, so no
 * interrupt can fire before @p handler is in place.
 *
 * @param hw_irq  Hardware interrupt source (arch-defined numbering,
 *                e.g. a PLIC source id on RISC-V).
 * @param prio    Interrupt-controller priority for the line (0 uses
 *                the controller default; the PLIC treats 0 as "never
 *                interrupt", so callers pass >= 1).
 * @param handler ISR function.
 * @param arg     Opaque argument passed to the handler when invoked.
 *
 * @return 0 on success, -EINVAL if the translated IRQ is out of range.
 */
int eas_irq_connect(unsigned int hw_irq, unsigned int prio, eas_irq_handler_t handler, void *arg);

/**
 * @brief Disable a hardware interrupt source at the controller.
 *
 * Counterpart of @ref eas_irq_connect: masks the line only.  Any
 * attached handler stays in place, so the line can be re-enabled
 * later (e.g. via @ref eas_irq_connect) without re-attaching.
 *
 * @param hw_irq  Hardware interrupt source (arch-defined numbering).
 * @return 0 on success, -EINVAL if out of range.
 */
int eas_irq_disconnect(unsigned int hw_irq);

/**
 * @brief Detach the handler for IRQ @p irq.
 *
 * Counterpart of @ref eas_irq_attach.  The hardware line (if any) is
 * not masked; use @ref eas_irq_disconnect for that.
 *
 * @return 0 on success, -EINVAL if @p irq is out of range.
 */
int eas_irq_detach(int irq);

/**
 * @brief Dispatch an interrupt to its registered handler.
 *
 * Called by the architecture trap entry for every interrupt.  If no
 * handler is registered for @p irq the call is a no-op.
 *
 * @param irq  IRQ number to dispatch.
 */
void eas_irq_dispatch(int irq);

/**
 * @brief Check whether a handler is registered for @p irq.
 *
 * @return true if a handler is registered, false otherwise.
 */
bool eas_irq_is_registered(int irq);

#ifdef __cplusplus
}
#endif

#endif /* EAS_IRQ_H */
