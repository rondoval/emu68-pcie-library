// SPDX-License-Identifier: GPL-2.0-only
/*
 * bridge.c - the logic tier's program for what the BCM2711's host bridge module
 * reads from the device tree (tests/README.md), and for the interrupts, which
 * both Broadcom modules read and take with the same functions. No register is touched:
 * those the bridge writes for its interrupts are RAM here.
 *
 *     LogicBridge tree=<file> <step>...
 *
 * The steps are those of describe.h and lines.h.
 */

#include "hostbridge/bcm2711/bcm2711.c"

#include <emu68test/logic.h>

#include "describe.h"
#include "lines.h"

static const struct LogicStep steps[] = {
    {"version", step_version},
    {"tree", step_tree},
    {"describe", step_describe},
    {"interrupts", step_interrupts},
    {"libraries", step_libraries},
    {"lines", step_lines},
};

static const struct LogicProgram program = {"bridge", steps, LOGIC_COUNT_OF(steps), print_state};

/**
 * main() - Make each step.
 * @argc: the argument count.
 * @argv: the steps.
 *
 * Return: logic_main()'s.
 */
int main(int argc, char **argv)
{
    return logic_main(&program, NULL, argc, argv);
}
