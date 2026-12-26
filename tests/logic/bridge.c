// SPDX-License-Identifier: GPL-2.0-only
/*
 * bridge.c - the logic tier's program for what the BCM2711's host bridge module
 * reads from the device tree (tests/README.md), and for the interrupts, which
 * both Broadcom modules read with the same function. No register is touched.
 *
 *     LogicBridge tree=<file> <step>...
 *
 * The steps are those of describe.h.
 */

#include "hostbridge/bcm2711/bcm2711.c"

#include <emu68test/logic.h>

#include "describe.h"

static const struct LogicStep steps[] = {
    {"version", step_version},
    {"tree", step_tree},
    {"describe", step_describe},
    {"interrupts", step_interrupts},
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
