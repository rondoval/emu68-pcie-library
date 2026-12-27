// SPDX-License-Identifier: GPL-2.0-only
/*
 * describe.c - the steps that both host bridge programs have (describe.h). They call the module
 * through brcm_pcie_soc, which each program's own source file brings.
 *
 * A window prints as "<bus> <CPU> <68k> <size>", in hex. outbound.N are the windows, programmed is
 * the inbound one the bridge gets, and inbound.N are what pcie.library is told of it. pin.1 to
 * pin.4 are INTA to INTD; an interrupt prints as its number at the GIC, -1 for one that the tree
 * does not lead to a GIC for.
 */

#define __NOLIBBASE__
#include <proto/devicetree.h>
#include <exec/libraries.h>

#include <stdio.h>
#include <string.h>

#include <brcmstb.h>

#include <emu68test/kv.h>
#include <emu68test/logic.h>

#include "describe.h"

static struct Library *DeviceTreeBase; /* the served tree, NULL before tree= */
static struct brcm_pcie pcie;            /* what the last describe= filled in */

/**
 * print_window() - Print a window.
 * @prefix: the step's prefix.
 * @name: the fact's name, from its dot.
 * @window: the window.
 */
static void print_window(const char *prefix, const char *name, const struct PCIWindow *window)
{
    char text[LOGIC_VALUE_TEXT];

    snprintf(text, sizeof(text), "0x%lx%08lx 0x%lx%08lx 0x%08lx 0x%lx%08lx", (unsigned long)window->pw_BusAddr[0],
             (unsigned long)window->pw_BusAddr[1], (unsigned long)window->pw_CPUAddr[0],
             (unsigned long)window->pw_CPUAddr[1], (unsigned long)window->pw_Virtual, (unsigned long)window->pw_Size[0],
             (unsigned long)window->pw_Size[1]);
    logic_print_text(prefix, name, text);
}

/**
 * print_windows() - Print the windows of one direction.
 * @prefix: the step's prefix.
 * @name: the direction, from its dot.
 * @windows: the windows.
 * @count: how many.
 */
static void print_windows(const char *prefix, const char *name, const struct PCIWindow *windows, ULONG count)
{
    for (ULONG i = 0; i < count; i++)
    {
        char numbered[LOGIC_KEY_TEXT];

        snprintf(numbered, sizeof(numbered), "%s.%lu", name, (unsigned long)i);
        print_window(prefix, numbered, &windows[i]);
    }
}

/**
 * gic_number() - The number of an interrupt at the GIC.
 * @interrupt: the interrupt, as the bridge described it.
 *
 * Return: the number; -1 for none, or for one of another controller.
 */
static LONG gic_number(const struct dt_interrupt *interrupt)
{
    return interrupt->controller != NULL ? DT_GetGicNumber(DeviceTreeBase, interrupt) : -1;
}

/**
 * print_interrupts() - Print the bridge's interrupts.
 * @prefix: the step's prefix.
 * @bridge: the bridge.
 */
static void print_interrupts(const char *prefix, const struct brcm_pcie *bridge)
{
    char key[LOGIC_KEY_TEXT];

    logic_key(key, prefix, ".msi");
    kv_num(key, gic_number(&bridge->msi_interrupt));
    for (ULONG pin = 1; pin <= BRCM_INTX_PINS; pin++)
    {
        logic_key(key, prefix, ".pin.%lu", (unsigned long)pin);
        kv_num(key, gic_number(&bridge->pin_interrupt[pin - 1]));
    }
}

/**
 * step_tree() - Serve a blob.
 * @context: unused.
 * @prefix: the step's prefix.
 * @operands: the file.
 *
 * Return: FALSE for a file that is no tree.
 */
BOOL step_tree(void *context, const char *prefix, const char *operands)
{
    (void)context;
    (void)prefix;
    DeviceTreeBase = operands != NULL ? logic_devicetree_file(operands) : NULL;
    return DeviceTreeBase != NULL;
}

/**
 * step_describe() - Describe a node as the program's module does, and print what it found.
 * @context: unused.
 * @prefix: the step's prefix.
 * @operands: the node's path.
 *
 * Return: FALSE without a tree or a node there.
 */
BOOL step_describe(void *context, const char *prefix, const char *operands)
{
    APTR node = DeviceTreeBase != NULL && operands != NULL ? DT_OpenKey((CONST_STRPTR)operands) : NULL;

    (void)context;
    if (node == NULL)
        return FALSE;

    /* What brcm_pcie_attach() sets before it asks */
    memset(&pcie, 0, sizeof(pcie));
    pcie.hb.hb_Outbound = pcie.outbound;
    pcie.hb.hb_Inbound = &pcie.inbound;
    pcie.hb.hb_InboundCount = 1;

    const BOOL found = brcm_pcie_soc.describe(&pcie, DeviceTreeBase, node) == 0;
    logic_print_flag(prefix, ".found", found);
    if (!found)
        return TRUE;

    char key[LOGIC_KEY_TEXT];
    logic_key(key, prefix, ".registers");
    kv_hex(key, (ULONG)pcie.reg_base);
    print_windows(prefix, ".outbound", pcie.hb.hb_Outbound, pcie.hb.hb_OutboundCount);
    print_window(prefix, ".programmed", &pcie.inbound);
    print_windows(prefix, ".inbound", pcie.hb.hb_Inbound, pcie.hb.hb_InboundCount);
    print_windows(prefix, ".message", pcie.hb.hb_MsgWindows, pcie.hb.hb_MsgWindowCount);
    print_interrupts(prefix, &pcie);
    return TRUE;
}

/**
 * step_interrupts() - Read a node's interrupts, and print them.
 * @context: unused.
 * @prefix: the step's prefix.
 * @operands: the node's path.
 *
 * Return: FALSE without a tree or a node there.
 */
BOOL step_interrupts(void *context, const char *prefix, const char *operands)
{
    struct brcm_pcie bridge = {0};
    APTR node = DeviceTreeBase != NULL && operands != NULL ? DT_OpenKey((CONST_STRPTR)operands) : NULL;

    (void)context;
    if (node == NULL)
        return FALSE;
    brcm_pcie_describe_interrupts(&bridge, DeviceTreeBase, node);
    print_interrupts(prefix, &bridge);
    return TRUE;
}

/**
 * step_version() - Choose the version of devicetree.resource.
 * @context: unused.
 * @prefix: unused.
 * @operands: the version.
 *
 * Return: FALSE for no number, or after tree=.
 */
BOOL step_version(void *context, const char *prefix, const char *operands)
{
    ULONG version;

    (void)context;
    (void)prefix;
    if (DeviceTreeBase != NULL || !logic_numbers(operands, &version, 1))
        return FALSE;
    logic_devicetree_version((UWORD)version);
    return TRUE;
}

/**
 * served_tree() - The resource that serves the tree of tree=.
 *
 * Return: its base, NULL before tree=.
 */
struct Library *served_tree(void)
{
    return DeviceTreeBase;
}

/**
 * described() - The bridge of the last describe=.
 *
 * Return: the bridge.
 */
const struct brcm_pcie *described(void)
{
    return &pcie;
}

/**
 * print_state() - After each step: nothing, the steps print what they found.
 * @context: unused.
 * @prefix: unused.
 */
void print_state(const void *context, const char *prefix)
{
    (void)context;
    (void)prefix;
}
