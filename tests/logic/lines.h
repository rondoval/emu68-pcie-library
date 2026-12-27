/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef LINES_H
#define LINES_H

/*
 * Two steps of LogicBridge and LogicBridge2712: where the bridge's interrupts go.
 *
 *     libraries=<which>  the interrupt library this Emu68 has: "interrupt" (interrupt.library,
 *                        as without the step), "gic400" (gic400.library alone) or "none"
 *     lines=<path>       the node's interrupts taken as the module takes them
 *                        (brcm_irq_open()), two servers on INTA, and all of it given back
 */

#include <exec/types.h>

BOOL step_libraries(void *context, const char *prefix, const char *operands);
BOOL step_lines(void *context, const char *prefix, const char *operands);

#endif /* LINES_H */
