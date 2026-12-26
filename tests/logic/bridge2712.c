// SPDX-License-Identifier: GPL-2.0-only
/*
 * bridge2712.c - the logic tier's program for what only the BCM2712's host
 * bridge module reads from the device tree (tests/README.md). A program of its
 * own, because each module defines brcm_pcie_soc. No register is touched.
 *
 *     LogicBridge2712 tree=<file> <step>...
 *
 *     tree=<file>    the blob to serve. Always the first step.
 *     resets=<path>  bcm2712_describe_resets() of the node: the 68k addresses of
 *                    the calibration block and of the reset controller's bank,
 *                    and the bridge's bit there
 */

#include "hostbridge/bcm2712/bcm2712.c"

#include <emu68test/kv.h>
#include <emu68test/logic.h>

static struct Library *DeviceTreeBase; /* the served tree, NULL before tree= */

/**
 * step_tree() - Serve a blob.
 * @context: unused.
 * @prefix: the step's prefix.
 * @operands: the file.
 *
 * Return: FALSE for a file that is no tree.
 */
static BOOL step_tree(void *context, const char *prefix, const char *operands)
{
    (void)context;
    (void)prefix;
    DeviceTreeBase = operands != NULL ? logic_devicetree_file(operands) : NULL;
    return DeviceTreeBase != NULL;
}

/**
 * step_resets() - Look up a node's resets, and print where they are.
 * @context: unused.
 * @prefix: the step's prefix.
 * @operands: the node's path.
 *
 * Return: FALSE without a tree or a node there.
 */
static BOOL step_resets(void *context, const char *prefix, const char *operands)
{
    static struct brcm_pcie pcie;
    APTR node = DeviceTreeBase != NULL && operands != NULL ? DT_OpenKey((CONST_STRPTR)operands) : NULL;
    char key[LOGIC_KEY_TEXT];

    (void)context;
    if (node == NULL)
        return FALSE;
    bcm2712_describe_resets(&pcie, DeviceTreeBase, node);
    logic_key(key, prefix, ".rescal");
    kv_hex(key, (ULONG)pcie.soc.rescal);
    logic_key(key, prefix, ".bank");
    kv_hex(key, (ULONG)pcie.soc.bridge_reset);
    logic_key(key, prefix, ".bit");
    kv_hex(key, pcie.soc.bridge_reset_bit);
    return TRUE;
}

/**
 * print_state() - After each step: nothing, the steps print what they found.
 * @context: unused.
 * @prefix: the step's prefix.
 */
static void print_state(const void *context, const char *prefix)
{
    (void)context;
    (void)prefix;
}

static const struct LogicStep steps[] = {
    {"tree", step_tree},
    {"resets", step_resets},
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
