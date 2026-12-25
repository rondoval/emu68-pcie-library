// SPDX-License-Identifier: GPL-2.0-only
/*
 * core.c - the logic tier's program for pcie.library itself (tests/README.md):
 * which nodes of a device tree it offers to a host bridge module, and what it
 * makes of a bridge's windows. The bridge is a struct PCIHostBridge the steps
 * fill; no configuration space is read, so there is one made-up device.
 *
 *     LogicCore <step>...
 *
 *     tree=<file>            the blob to serve
 *     attach                 pcie_attach_tree() from the root; every module opens and declines
 *     outbound=<bus>,<68k>,<size>
 *                            the bridge's memory window (its CPU address is OUTBOUND_CPU)
 *     inbound=<bus high>,<bus low>,<68k>,<size high>,<size low>
 *                            an inbound window (its CPU address is the 68k's plus INBOUND_CPU_HIGH)
 *     ram=<start>,<end>      one more block of Fast RAM in Exec's list
 *     build                  pcie_ctrl_build_regions(), and the choice of the memory window
 *     pool                   pcie_limit_dma_pool() over the blocks of ram=
 *     tags                   GetBoardAttrsA() of the device
 *     unknown-tag            the same for a tag that does not exist, asked as PRM_DMAOffset is
 *     translate=<address>    pci_logic_to_physic_addr(), and pci_physic_to_logic_addr() of its answer
 */

#include <stdio.h>
#include <string.h>

/* pci_types.h has a 64-bit size_t of its own, which the C library's headers above do not go with */
#define size_t pcie_size_t
#include "pcie.library/src/pcie_main.c"
#undef size_t

#include <exec/execbase.h>
#include <pci_auto.h>

#include <emu68test/kv.h>
#include <emu68test/logic.h>

const UBYTE endOfCode = 0; /* the module's linker script defines it otherwise */

enum CoreLvo : LONG
{
    LVO_CLOSE_LIBRARY = -414,
    LVO_OPEN_LIBRARY = -552,
    LVO_OBTAIN_SEMAPHORE = -564,
    LVO_RELEASE_SEMAPHORE = -570,
    LVO_OBTAIN_SEMAPHORE_SHARED = -678,
    LVO_HB_ATTACH = -30,
};

#define HOSTBRIDGE_SLOTS 11u     /* past HBSetIntMask, -66 */
#define OPCODE_JMP_ABSOLUTE 0x4EF9u
#define OUTBOUND_CPU_HIGH 6u     /* the CM4's window: host 0x6_00000000 */
#define INBOUND_CPU_HIGH 1u      /* not the 68k address, so a mix-up of the two shows */
#define INBOUND_MAX 2u
#define RAM_BLOCKS_MAX 6u
#define OFFERS_MAX 32u
#define WINDOW_NUMBERS 3u        /* outbound= */
#define INBOUND_NUMBERS 5u       /* inbound= */
#define TAG_UNKNOWN 0x6EDA01FF   /* beside PRM_DMAOffset, and nobody's */
#define TEST_VENDOR 0x1234u
#define UNTOUCHED 0x5A5A5A5Au    /* what a variable holds before a question */

/* The library and the one device. */
struct Core
{
    struct PCIELibBase base;
    struct Library *DeviceTreeBase; /* the served tree, NULL before tree= */
    struct PCIHostBridge hb;
    struct PCIWindow outbound;
    struct PCIWindow inbound[INBOUND_MAX];
    struct pci_controller ctrl;
    struct pci_bus bus;
    struct pci_device device;
    struct pci_dev board;           /* what a driver holds */
    struct MemHeader ram[RAM_BLOCKS_MAX];
    ULONG ramCount;
};

/* The modules opened and the nodes offered to them, in the order asked. */
static char offers[OFFERS_MAX][LOGIC_VALUE_TEXT];
static ULONG offerCount;
static char openedModule[HOSTBRIDGE_NAME_MAX];
static struct Library *moduleBase;
static LONG openModules;
static LONG semaphoreNesting;

/**
 * stub_open_library() - OpenLibrary(): every host bridge module there could be.
 * @name: the library's name.
 *
 * Return: the one fake module.
 */
static struct Library *stub_open_library(CONST_STRPTR name asm("a1"))
{
    strlcpy(openedModule, (const char *)name, sizeof(openedModule));
    openModules++;
    return moduleBase;
}

/**
 * stub_close_library() - CloseLibrary(), counted.
 * @library: the module.
 */
static void stub_close_library(struct Library *library asm("a1"))
{
    (void)library;
    openModules--;
}

/**
 * stub_attach() - HBAttach(): note the node, and decline it.
 * @node: the node offered.
 *
 * Return: NULL.
 */
static struct PCIHostBridge *stub_attach(APTR node asm("a0"))
{
    struct ExecBase *SysBase = logic_exec();
    struct Library *DeviceTreeBase = OpenResource((CONST_STRPTR) "devicetree.resource");

    if (offerCount < OFFERS_MAX)
        snprintf(offers[offerCount++], LOGIC_VALUE_TEXT, "%s %s", (const char *)DT_GetKeyName(node), openedModule);
    return NULL;
}

/**
 * stub_obtain() - ObtainSemaphore() and ObtainSemaphoreShared(), counted.
 */
static void stub_obtain(void)
{
    semaphoreNesting++;
}

/**
 * stub_release() - ReleaseSemaphore(), counted.
 */
static void stub_release(void)
{
    semaphoreNesting--;
}

/**
 * model() - Add a function to the harness's fake exec, which has not all this library calls.
 * @lvo: its offset.
 * @code: the stub.
 */
static void model(LONG lvo, APTR code)
{
    UBYTE *slot = (UBYTE *)logic_exec() + lvo;

    *(UWORD *)slot = OPCODE_JMP_ABSOLUTE;
    memcpy(slot + sizeof(UWORD), &code, sizeof(code));
}

/**
 * core_create() - Make the library, a bridge without windows and a device behind it.
 *
 * Return: the state, which lasts as long as the program.
 */
static struct Core *core_create(void)
{
    static const struct FakeFunction moduleFunctions[] = {{LVO_HB_ATTACH, (APTR)stub_attach}};
    static struct Core core;
    struct ExecBase *exec = logic_exec();

    moduleBase = fake_library_create("the hostbridge module", HOSTBRIDGE_SLOTS, sizeof(struct Library), NULL,
                                     moduleFunctions, LOGIC_COUNT_OF(moduleFunctions));
    model(LVO_OPEN_LIBRARY, (APTR)stub_open_library);
    model(LVO_CLOSE_LIBRARY, (APTR)stub_close_library);
    model(LVO_OBTAIN_SEMAPHORE, (APTR)stub_obtain);
    model(LVO_OBTAIN_SEMAPHORE_SHARED, (APTR)stub_obtain);
    model(LVO_RELEASE_SEMAPHORE, (APTR)stub_release);

    /* Exec's memory list holds the blocks of ram= and nothing else */
    _NewMinList((struct MinList *)&exec->MemList);

    core.base.sysBase = exec;
    _NewMinList(&core.base.controllers);
    core.hb.hb_StructSize = sizeof(core.hb);
    core.hb.hb_Name = (CONST_STRPTR) "test";
    core.hb.hb_Outbound = &core.outbound;
    core.hb.hb_Inbound = core.inbound;
    core.ctrl.sysBase = exec;
    core.ctrl.hb = &core.hb;
    core.bus.controller = &core.ctrl;
    core.device.bus = &core.bus;
    core.board.reserved = &core.device;
    core.board.vendor = TEST_VENDOR;
    return &core;
}

/**
 * step_tree() - Serve a blob.
 * @context: the state.
 * @prefix: the step's prefix.
 * @operands: the file.
 *
 * Return: FALSE for a file that is no tree.
 */
static BOOL step_tree(void *context, const char *prefix, const char *operands)
{
    struct Core *core = context;

    (void)prefix;
    core->DeviceTreeBase = operands != NULL ? logic_devicetree_file(operands) : NULL;
    return core->DeviceTreeBase != NULL;
}

/**
 * step_attach() - Look for host bridges, and print the nodes offered to a module: offer.N.
 * @context: the state.
 * @prefix: the step's prefix.
 * @operands: none.
 *
 * Return: FALSE for operands, or without a tree.
 */
static BOOL step_attach(void *context, const char *prefix, const char *operands)
{
    struct Core *core = context;
    struct Library *DeviceTreeBase = core->DeviceTreeBase;

    if (operands != NULL || DeviceTreeBase == NULL)
        return FALSE;
    pcie_attach_tree(&core->base, DeviceTreeBase, DT_OpenKey((CONST_STRPTR) "/"));
    for (ULONG i = 0; i < offerCount; i++)
    {
        char key[LOGIC_KEY_TEXT];

        logic_key(key, prefix, ".offer.%lu", (unsigned long)i);
        kv_str(key, offers[i]);
    }
    return TRUE;
}

/**
 * step_outbound() - Give the bridge its memory window.
 * @context: the state.
 * @prefix: the step's prefix.
 * @operands: PCI address, 68k address, size.
 *
 * Return: FALSE for other operands.
 */
static BOOL step_outbound(void *context, const char *prefix, const char *operands)
{
    struct Core *core = context;
    ULONG numbers[WINDOW_NUMBERS];

    (void)prefix;
    if (!logic_numbers(operands, numbers, WINDOW_NUMBERS))
        return FALSE;
    core->outbound = (struct PCIWindow){.pw_BusAddr = {0, numbers[0]}, .pw_CPUAddr = {OUTBOUND_CPU_HIGH, 0},
                                        .pw_Virtual = (APTR)numbers[1], .pw_Size = {0, numbers[2]}};
    core->hb.hb_OutboundCount = 1;
    return TRUE;
}

/**
 * step_inbound() - Give the bridge one more inbound window.
 * @context: the state.
 * @prefix: the step's prefix.
 * @operands: PCI address (two longwords), 68k address, size (two longwords).
 *
 * Return: FALSE for other operands.
 */
static BOOL step_inbound(void *context, const char *prefix, const char *operands)
{
    struct Core *core = context;
    ULONG numbers[INBOUND_NUMBERS];

    (void)prefix;
    if (!logic_numbers(operands, numbers, INBOUND_NUMBERS) || core->hb.hb_InboundCount == INBOUND_MAX)
        return FALSE;
    core->inbound[core->hb.hb_InboundCount++] = (struct PCIWindow){
        .pw_BusAddr = {numbers[0], numbers[1]}, .pw_CPUAddr = {INBOUND_CPU_HIGH, numbers[2]},
        .pw_Virtual = (APTR)numbers[2], .pw_Size = {numbers[3], numbers[4]}};
    return TRUE;
}

/**
 * step_ram() - Add a block of Fast RAM to Exec's list.
 * @context: the state.
 * @prefix: the step's prefix.
 * @operands: its start and its end, exclusive.
 *
 * Return: FALSE for other operands, or one block too many.
 */
static BOOL step_ram(void *context, const char *prefix, const char *operands)
{
    struct Core *core = context;
    struct ExecBase *SysBase = core->base.sysBase;
    ULONG numbers[2];

    (void)prefix;
    if (!logic_numbers(operands, numbers, 2) || core->ramCount == RAM_BLOCKS_MAX)
        return FALSE;
    struct MemHeader *block = &core->ram[core->ramCount++];
    block->mh_Attributes = MEMF_FAST | MEMF_PUBLIC;
    block->mh_Lower = (APTR)numbers[0];
    block->mh_Upper = (APTR)numbers[1];
    AddTail(&SysBase->MemList, &block->mh_Node);
    return TRUE;
}

/**
 * step_build() - Build the controller's regions, and print how many there are.
 * @context: the state.
 * @prefix: the step's prefix.
 * @operands: none.
 *
 * Return: FALSE for operands.
 */
static BOOL step_build(void *context, const char *prefix, const char *operands)
{
    struct Core *core = context;
    const s32 result = pcie_ctrl_build_regions(&core->ctrl);

    logic_print_flag(prefix, ".built", result == 0);
    if (result == 0)
        pciauto_config_init(&core->ctrl);
    logic_print_number(prefix, ".regions", core->ctrl.region_count);
    return operands == NULL;
}

/**
 * step_pool() - Limit the library's DMA pool, and print the blocks it has left: block.N.
 * @context: the state.
 * @prefix: the step's prefix.
 * @operands: none.
 *
 * Return: FALSE for operands.
 */
static BOOL step_pool(void *context, const char *prefix, const char *operands)
{
    struct Core *core = context;
    struct dma_mem_ctx *ctx = &core->base.dma_ctx;

    for (ctx->count = 0; ctx->count < core->ramCount; ctx->count++)
    {
        struct MemHeader *block = &core->ram[ctx->count];
        ctx->regions[ctx->count] = (struct dma_mem_region){(ULONG)block->mh_Lower, (ULONG)block->mh_Upper, block};
    }
    struct ExecBase *SysBase = core->base.sysBase;
    AddTailMinList(&core->base.controllers, &core->ctrl.node);
    pcie_limit_dma_pool(&core->base);
    logic_print_number(prefix, ".blocks", ctx->count);
    for (u32 i = 0; i < ctx->count; i++)
    {
        char key[LOGIC_KEY_TEXT];

        logic_key(key, prefix, ".block.%lu", (unsigned long)i);
        kv_hex(key, ctx->regions[i].start);
    }
    return operands == NULL;
}

/**
 * step_tags() - Ask for the tags that speak of addresses, and for one behind them.
 * @context: the state.
 * @prefix: the step's prefix.
 * @operands: none.
 *
 * Return: FALSE for operands.
 */
static BOOL step_tags(void *context, const char *prefix, const char *operands)
{
    struct Core *core = context;
    ULONG low = UNTOUCHED, host = UNTOUCHED, vendor = UNTOUCHED;
    ULONG offset[] = {UNTOUCHED, UNTOUCHED, UNTOUCHED}; /* the last is behind the answer */
    ULONG window[] = {UNTOUCHED, UNTOUCHED, UNTOUCHED};
    struct TagItem tags[] = {
        {PRM_PCIMemWindowLow, (ULONG)&low}, {PRM_PCIToHostOffset, (ULONG)&host},
        {PRM_DMAOffset, (ULONG)offset},     {PRM_DMAWindow, (ULONG)window},
        {PRM_Vendor, (ULONG)&vendor},       {TAG_DONE, 0},
    };
    char key[LOGIC_KEY_TEXT];
    char text[LOGIC_VALUE_TEXT];

    logic_print_number(prefix, ".count", LibGetBoardAttrsA(&core->board, tags, &core->base));
    logic_key(key, prefix, ".low");
    kv_hex(key, low);
    logic_key(key, prefix, ".host");
    kv_hex(key, host);
    snprintf(text, sizeof(text), "0x%lx%08lx", (unsigned long)offset[0], (unsigned long)offset[1]);
    logic_print_text(prefix, ".dma", text);
    logic_key(key, prefix, ".start");
    kv_hex(key, window[0]);
    logic_key(key, prefix, ".end");
    kv_hex(key, window[1]);
    logic_print_flag(prefix, ".intact", offset[2] == UNTOUCHED && window[2] == UNTOUCHED && vendor == TEST_VENDOR);
    return operands == NULL;
}

/**
 * step_unknown_tag() - Ask as a driver does, for a tag this library does not know.
 * @context: the state.
 * @prefix: the step's prefix.
 * @operands: none.
 *
 * Return: FALSE for operands.
 */
static BOOL step_unknown_tag(void *context, const char *prefix, const char *operands)
{
    struct Core *core = context;
    bus_addr_t offset = 0;
    struct TagItem tags[] = {{TAG_UNKNOWN, (ULONG)&offset}, {TAG_DONE, 0}};

    logic_print_number(prefix, ".count", LibGetBoardAttrsA(&core->board, tags, &core->base));
    logic_print_flag(prefix, ".zero", offset == 0);
    return operands == NULL;
}

/**
 * step_translate() - Translate an address there and back.
 * @context: the state.
 * @prefix: the step's prefix.
 * @operands: the 68k address.
 *
 * Return: FALSE for other operands.
 */
static BOOL step_translate(void *context, const char *prefix, const char *operands)
{
    struct Core *core = context;
    ULONG address;
    char key[LOGIC_KEY_TEXT];

    if (!logic_numbers(operands, &address, 1))
        return FALSE;
    APTR bus = LibLogicToPhysic((APTR)address, &core->board, &core->base);
    logic_key(key, prefix, ".bus");
    kv_hex(key, (ULONG)bus);
    logic_key(key, prefix, ".back");
    kv_hex(key, (ULONG)LibPhysicToLogic(bus, &core->board, &core->base));
    return TRUE;
}

/**
 * print_state() - After each step: whether everything obtained was given back.
 * @context: the state.
 * @prefix: the step's prefix.
 */
static void print_state(const void *context, const char *prefix)
{
    (void)context;
    logic_print_flag(prefix, ".balanced", openModules == 0 && semaphoreNesting == 0 && logic_forbids() == 0);
}

static const struct LogicStep steps[] = {
    {"tree", step_tree},           {"attach", step_attach}, {"outbound", step_outbound},
    {"inbound", step_inbound},     {"ram", step_ram},       {"build", step_build},
    {"tags", step_tags},           {"unknown-tag", step_unknown_tag},
    {"translate", step_translate}, {"pool", step_pool},
};

static const struct LogicProgram program = {"core", steps, LOGIC_COUNT_OF(steps), print_state};

/**
 * main() - Make each step.
 * @argc: the argument count.
 * @argv: the steps.
 *
 * Return: logic_main()'s.
 */
int main(int argc, char **argv)
{
    return logic_main(&program, core_create(), argc, argv);
}
