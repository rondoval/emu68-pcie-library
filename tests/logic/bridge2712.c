// SPDX-License-Identifier: GPL-2.0-only
/*
 * bridge2712.c - the logic tier's program for what the BCM2712's host bridge
 * module reads from the device tree (tests/README.md). A program of its own,
 * because each module defines brcm_pcie_soc.
 *
 *     LogicBridge2712 tree=<file> <step>...
 *
 * The steps of describe.h and lines.h, and:
 *
 *     register=<address>,<value>  what a register outside the bridge reads as; any other
 *                                 reads as 0. Before describe=
 *     details                     what the last describe= found that only this module has:
 *                                 the calibration block, the reset controller's bank and the
 *                                 bridge's bit there, what drives the slot's power, the lanes
 */

#include <exec/types.h>
#include <iomem.h>

#include <emu68test/kv.h>
#include <emu68test/logic.h>

#include "describe.h"
#include "lines.h"

#define REGISTERS_MAX 4u /* the slot's power needs three */

/* The registers register= made. */
static struct
{
    ULONG address;
    ULONG value;
} registers[REGISTERS_MAX];
static ULONG registerCount;

/**
 * test_read32() - Read a register of the test's.
 * @address: its address.
 *
 * Return: its value, 0 for one the test did not make.
 */
static u32 test_read32(const void *address)
{
    for (ULONG i = 0; i < registerCount; i++)
    {
        if (registers[i].address == (ULONG)address)
            return registers[i].value;
    }
    return 0;
}

/* Nothing answers at the RP1's registers here, and describe() reads three of them */
#undef mmio_read32
#define mmio_read32(address) test_read32(address)
#include "hostbridge/bcm2712/bcm2712.c"

/**
 * step_register() - Make a register.
 * @context: unused.
 * @prefix: unused.
 * @operands: its address and its value.
 *
 * Return: FALSE for other operands, or for one too many.
 */
static BOOL step_register(void *context, const char *prefix, const char *operands)
{
    ULONG numbers[2];

    (void)context;
    (void)prefix;
    if (registerCount == REGISTERS_MAX || !logic_numbers(operands, numbers, LOGIC_COUNT_OF(numbers)))
        return FALSE;
    registers[registerCount].address = numbers[0];
    registers[registerCount].value = numbers[1];
    registerCount++;
    return TRUE;
}

/**
 * step_details() - Print what only this module finds.
 * @context: unused.
 * @prefix: the step's prefix.
 * @operands: none.
 *
 * Return: FALSE with operands.
 */
static BOOL step_details(void *context, const char *prefix, const char *operands)
{
    const struct brcm_soc *soc = &described()->soc;

    (void)context;
    if (operands != NULL)
        return FALSE;
    logic_print_number(prefix, ".rescal", (ULONG)soc->rescal);
    logic_print_number(prefix, ".bank", (ULONG)soc->bridge_reset);
    logic_print_number(prefix, ".bit", soc->bridge_reset_bit);
    logic_print_number(prefix, ".slot_power", (ULONG)soc->slot_power);
    logic_print_number(prefix, ".lanes", soc->num_lanes);
    logic_print_number(prefix, ".generation", described()->gen);
    return TRUE;
}

static const struct LogicStep steps[] = {
    {"version", step_version},
    {"tree", step_tree},
    {"describe", step_describe},
    {"interrupts", step_interrupts},
    {"libraries", step_libraries},
    {"lines", step_lines},
    {"register", step_register},
    {"details", step_details},
};

static const struct LogicProgram program = {"bridge2712", steps, LOGIC_COUNT_OF(steps), print_state};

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
