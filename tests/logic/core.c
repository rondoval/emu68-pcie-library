// SPDX-License-Identifier: GPL-2.0-only
/*
 * core.c - the logic tier's program for pcie.library itself (tests/README.md):
 * which nodes of a device tree it offers to a host bridge module, and what it
 * makes of a bridge's windows. The bridge is a struct PCIHostBridge the steps
 * fill. Behind it is one made-up device, whose configuration space has base
 * address registers and nothing else.
 *
 *     LogicCore <step>...
 *
 *     tree=<file>            the blob to serve
 *     module=<size>,<flags>  the modules take the nodes attach offers them, and return a struct
 *                            PCIHostBridge of that size with these hb_Flags; behind it are bytes
 *                            that are not the module's
 *     attach                 pcie_attach_tree() from the root. Every module opens and declines, but
 *                            for module=: then the bridges attached, with the flags of the first
 *     outbound=<bus>,<68k>,<size>
 *                            the bridge's memory window (its CPU address is OUTBOUND_CPU)
 *     outbound-flags=<flags> its pw_Flags. After outbound=
 *     outbound-high=<bus high>
 *                            the upper half of its PCI address. After outbound=
 *     inbound=<bus high>,<bus low>,<68k>,<size high>,<size low>
 *                            an inbound window (its CPU address is the 68k's plus INBOUND_CPU_HIGH)
 *     ram=<start>,<end>      one more block of Fast RAM in Exec's list
 *     build                  pcie_ctrl_build_regions(), and the choice of the memory window
 *     pool                   pcie_limit_dma_pool() over the blocks of ram=
 *     tags                   GetBoardAttrsA() of the device
 *     unknown-tag            the same for a tag that does not exist, asked as PRM_DMAOffset is
 *     translate=<address>    pci_logic_to_physic_addr(), and pci_physic_to_logic_addr() of its answer
 *
 * What the device gets (pci_auto.c):
 *
 *     buses=<library>,<first>,<last>
 *                            the library's number of the root bus, and the bridge's hb_FirstBus and
 *                            hb_LastBus
 *     bridge                 the device is a PCI-to-PCI bridge: its bus number registers while the
 *                            bus behind it is scanned, and afterwards; and the bus number the module
 *                            is asked for
 *     bar=<index>,<low>,<high>
 *                            the device has this base address register: what it reads after all
 *                            ones were written to it, and the same of the upper half of a 64-bit
 *                            one (else 0). Index 6 is the expansion ROM's
 *     configure              pciauto_config_device(), after build: the command register, each
 *                            base address register (register.N) and the BARs that got an address
 *                            (bar.N)
 *
 *     kept=<index>,<bus high>,<bus low>,<size>
 *                            the device has a BAR at that PCI address, which nobody here placed
 *                            there; prints its 68k address. After build
 *
 * Where the message interrupts come from (pci_msg.c). The calls a step makes into the host bridge
 * module and into interrupt.library are printed as call.N:
 *
 *     slots=<count>          the bridge offers that many message slots of its own
 *     receiver=<node>        the module reports this node as hb_MsgBlock. After tree=
 *     window=<bus high>,<bus low>,<size>
 *                            and these PCI addresses as hb_MsgWindow; both steps or neither
 *     intlib=<lines>,<address high>,<address low>
 *                            there is an interrupt.library, whose controller for the node of
 *                            receiver= has that many message lines, the values from
 *                            BLOCK_FIRST_VALUE on, written to that address; no lines: it has no
 *                            controller for the node
 *     choose                 pci_msg_choose()
 *     unchoose               pci_msg_release()
 *     any=<count>            pci_msg_alloc_any(): the messages it got, message.N as
 *                            "<number> <address> <value>"
 *     block=<count>          pci_msg_alloc_block(), the same
 *     give=<first>,<count>   pci_msg_free() of messages of the last answer
 *     server=<index>         pci_msg_add_server() for a message of the last answer
 *     unserver=<index>       pci_msg_rem_server()
 *     mask=<index>,<masked>  pci_msg_set_mask()
 */

#include <stdio.h>
#include <string.h>

/* pci_types.h has a 64-bit size_t of its own, which the C library's headers above do not go with */
#define size_t pcie_size_t
#include "pcie.library/src/pcie_main.c"
#undef size_t

#include <exec/execbase.h>
#include <pci_auto.h>
#include <pci_bar.h>
#include <pci_msg.h>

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
    LVO_HB_DETACH = -36,
    LVO_HB_MAP_CONFIG = -42,
    LVO_HB_BUS_READY = -48,
    LVO_HB_ADD_INT_SERVER = -54,
    LVO_HB_REM_INT_SERVER = -60,
    LVO_HB_SET_INT_MASK = -66,
    LVO_ADD_INTERRUPT_SERVER = -36,
    LVO_REM_INTERRUPT_SERVER = -42,
    LVO_ENABLE_INTERRUPT = -48,
    LVO_DISABLE_INTERRUPT = -54,
    LVO_ALLOC_INTERRUPT_MESSAGES = -90,
    LVO_FREE_INTERRUPT_MESSAGES = -96,
};

#define INTERRUPT_SLOTS 16u      /* past FreeInterruptMessages, -96 */
#define BLOCK_LINES_MAX 32u      /* message lines the fake controller can have */
#define BLOCK_FIRST_NUMBER 1024u /* the library's number of its line 0 */
#define BLOCK_FIRST_VALUE 8u     /* what a device writes for line 0 */
#define SLOT_ADDRESS_LOW 0xFFFFFFFCu /* the bridge's own slots: one address, */
#define SLOT_FIRST_VALUE 0x6540u /* and this value for slot 0 */
#define CALLS_MAX 48u
#define WINDOW_MSG_NUMBERS 3u    /* window= */
#define INTLIB_NUMBERS 3u        /* intlib= */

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
#define CONFIG_LONGWORDS 1024u   /* one function's configuration space */
#define BARS 6u                  /* of a device that is no bridge */
#define BAR_ROM BARS             /* bar='s index of the expansion ROM */
#define BAR_NUMBERS 3u           /* bar= */
#define KEPT_NUMBERS 4u          /* kept= */
#define BAR_TYPE_BITS 0xFu       /* the bits of a base address register that writes do not change */
#define MODULE_NUMBERS 2u        /* module= */
#define MODULE_BYTES 64u         /* room for a structure longer than today's */
#define NOT_THE_MODULES 0xA5     /* the bytes behind the module's structure */
#define BUSES_NUMBERS 3u         /* buses= */
#define UNTOUCHED 0x5A5A5A5Au    /* what a variable holds before a question */

/* The library and the one device. */
struct Core
{
    struct PCIELibBase base;
    struct Library *DeviceTreeBase; /* the served tree, NULL before tree= */
    struct PCIWindow outbound;
    struct PCIWindow inbound[INBOUND_MAX];
    struct pci_controller ctrl;
    struct pci_bus bus;
    struct pci_device device;
    struct pci_dev board;           /* what a driver holds */
    struct MemHeader ram[RAM_BLOCKS_MAX];
    ULONG ramCount;
    struct PCIWindow messageWindow;
    struct InterruptMessage messages[MSI_MAX_VECTORS]; /* the last answer of any= or block= */
    ULONG messageCount;
    struct Interrupt server;        /* what server= adds */
};

/* The fake interrupt.library and its one controller with message lines. */
static struct Library *interruptBase;
static BOOL interruptPresent;
static ULONG blockLines;        /* 0: no controller for the node */
static ULONG blockUsed;         /* bit n: line n is set aside */
static ULONG blockAddress[2];   /* high, low */
static APTR blockKey;           /* the node the last request named */

/* The device's configuration space, little-endian, and what bar= gave it. */
static ULONG configSpace[CONFIG_LONGWORDS];
static ULONG barResponse[BARS + 1]; /* the register after all ones were written; 0: there is none */
static ULONG barFixed[BARS + 1];    /* the bits of it that writes do not change */

/* What a step called, in order. */
static char calls[CALLS_MAX][LOGIC_VALUE_TEXT];
static ULONG callCount;

/**
 * note() - Record a call into the host bridge module or interrupt.library.
 * @name: which.
 * @first: its first number.
 * @second: its second.
 */
static void note(const char *name, ULONG first, ULONG second)
{
    if (callCount < CALLS_MAX)
        snprintf(calls[callCount++], LOGIC_VALUE_TEXT, "%s %lu %lu", name, (unsigned long)first, (unsigned long)second);
}

/* The modules opened and the nodes offered to them, in the order asked. */
static char offers[OFFERS_MAX][LOGIC_VALUE_TEXT];
static ULONG offerCount;
static char openedModule[HOSTBRIDGE_NAME_MAX];
static struct Library *moduleBase;
static LONG openModules;
static LONG attachedBridges;

/* What module= has the modules return: a structure of theirs, which need not be as long as ours. */
static union
{
    struct PCIHostBridge hb;
    UBYTE bytes[MODULE_BYTES];
} moduleBridge;
static BOOL moduleTakes;
static struct PCIWindow moduleInbound; /* there has to be one */
static ULONG mappedBus;                /* the bus number of the last HBMapConfig() */
static LONG semaphoreNesting;

/**
 * stub_open_library() - OpenLibrary(): every host bridge module there could be.
 * @name: the library's name.
 *
 * Return: the one fake module; for interrupt.library the fake one of intlib=, NULL before that step.
 */
static struct Library *stub_open_library(CONST_STRPTR name asm("a1"))
{
    if (strcmp((const char *)name, INTERRUPTNAME) == 0)
    {
        if (interruptPresent)
            openModules++;
        return interruptPresent ? interruptBase : NULL;
    }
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
 * stub_attach() - HBAttach(): note the node, and decline it unless module= came before.
 * @node: the node offered.
 *
 * Return: NULL, or the bridge of module=.
 */
static struct PCIHostBridge *stub_attach(APTR node asm("a0"))
{
    struct ExecBase *SysBase = logic_exec();
    struct Library *DeviceTreeBase = OpenResource((CONST_STRPTR) "devicetree.resource");

    if (offerCount < OFFERS_MAX)
        snprintf(offers[offerCount++], LOGIC_VALUE_TEXT, "%s %s", (const char *)DT_GetKeyName(node), openedModule);
    if (!moduleTakes)
        return NULL;
    attachedBridges++;
    return &moduleBridge.hb;
}

/**
 * stub_detach() - HBDetach(), counted.
 * @bridge: the bridge.
 */
static void stub_detach(struct PCIHostBridge *bridge asm("a0"))
{
    if (bridge == &moduleBridge.hb)
        attachedBridges--;
}

/**
 * stub_bus_ready() - HBBusReady().
 * @bridge: the bridge.
 */
static void stub_bus_ready(struct PCIHostBridge *bridge asm("a0"))
{
    (void)bridge;
}

/**
 * bar_register() - Find a base address register in the configuration space.
 * @index: its number, or BAR_ROM.
 *
 * Return: the register.
 */
static ULONG *bar_register(ULONG index)
{
    return &configSpace[(index == BAR_ROM ? PCI_ROM_ADDRESS : PCI_BASE_ADDRESS_0 + index * sizeof(ULONG)) / sizeof(ULONG)];
}

/**
 * stub_map_config() - HBMapConfig(): the one device's configuration space.
 * @bridge: the bridge.
 * @bus: the bus number.
 * @devfn: the device and function.
 *
 * The library asks before each access, so this is where the registers drop the bits of the last
 * write that they do not have.
 *
 * Return: the configuration space.
 */
static APTR stub_map_config(struct PCIHostBridge *bridge asm("a0"), ULONG bus asm("d0"), ULONG devfn asm("d1"))
{
    (void)bridge;
    (void)devfn;
    mappedBus = bus;
    for (ULONG i = 0; i <= BAR_ROM; i++)
    {
        ULONG *bar = bar_register(i);

        *bar = le32(barResponse[i] & (le32(*bar) | barFixed[i]));
    }
    return configSpace;
}

/**
 * stub_hb_add() - HBAddIntServer(), recorded.
 * @bridge: the bridge.
 * @source: the source.
 * @server: the server.
 *
 * Return: PCIHB_OK.
 */
static LONG stub_hb_add(struct PCIHostBridge *bridge asm("a0"), ULONG source asm("d0"), struct Interrupt *server asm("a1"))
{
    (void)bridge;
    (void)server;
    note("bridge-add", source, 0);
    return PCIHB_OK;
}

/**
 * stub_hb_rem() - HBRemIntServer(), recorded.
 * @bridge: the bridge.
 * @source: the source.
 * @server: the server.
 */
static void stub_hb_rem(struct PCIHostBridge *bridge asm("a0"), ULONG source asm("d0"), struct Interrupt *server asm("a1"))
{
    (void)bridge;
    (void)server;
    note("bridge-rem", source, 0);
}

/**
 * stub_hb_mask() - HBSetIntMask(), recorded.
 * @bridge: the bridge.
 * @source: the source.
 * @masked: whether it is held back; a BOOL, so only the low word counts.
 */
static void stub_hb_mask(struct PCIHostBridge *bridge asm("a0"), ULONG source asm("d0"), ULONG masked asm("d1"))
{
    (void)bridge;
    note("bridge-mask", source, (UWORD)masked != 0);
}

/**
 * block_find_run() - Find a free block of the fake controller's lines.
 * @count: how many, a power of two.
 * @lines: receives them.
 *
 * The first line's value is a multiple of @count, as the library asks of a controller.
 *
 * Return: @count, or 0 when no such block is free.
 */
static ULONG block_find_run(ULONG count, ULONG *lines)
{
    for (ULONG first = (count - BLOCK_FIRST_VALUE % count) % count; first + count <= blockLines; first += count)
    {
        const ULONG mask = (count == BLOCK_LINES_MAX ? 0xFFFFFFFFUL : (1UL << count) - 1) << first;

        if ((blockUsed & mask) != 0)
            continue;
        for (ULONG index = 0; index < count; index++)
            lines[index] = first + index;
        return count;
    }
    return 0;
}

/**
 * block_find_any() - Find free lines of the fake controller.
 * @count: how many are wanted.
 * @lines: receives them.
 *
 * Return: how many were found, at most @count.
 */
static ULONG block_find_any(ULONG count, ULONG *lines)
{
    ULONG found = 0;

    for (ULONG line = 0; line < blockLines && found < count; line++)
    {
        if ((blockUsed & 1UL << line) == 0)
            lines[found++] = line;
    }
    return found;
}

/**
 * stub_alloc_messages() - AllocInterruptMessages() of the fake controller, recorded.
 * @key: the controller's node.
 * @count: how many.
 * @flags: INTMF_ flags.
 * @messages: receives them.
 *
 * Return: INTERR_OK, INTERR_NO_CONTROLLER without lines, INTERR_NO_MESSAGES.
 */
static LONG stub_alloc_messages(APTR key asm("a0"), ULONG count asm("d0"), ULONG flags asm("d1"),
                                struct InterruptMessage *messages asm("a1"))
{
    ULONG lines[BLOCK_LINES_MAX];

    note("alloc", count, flags);
    blockKey = key;
    if (blockLines == 0)
        return INTERR_NO_CONTROLLER;

    const ULONG found = (flags & INTMF_BLOCK) != 0 ? block_find_run(count, lines) : block_find_any(count, lines);

    if (found < count)
        return INTERR_NO_MESSAGES;

    for (ULONG index = 0; index < count; index++)
    {
        blockUsed |= 1UL << lines[index];
        messages[index].im_Number = BLOCK_FIRST_NUMBER + lines[index];
        messages[index].im_Flags = INTF_EDGE;
        messages[index].im_AddressHigh = blockAddress[0];
        messages[index].im_AddressLow = blockAddress[1];
        messages[index].im_Data = BLOCK_FIRST_VALUE + lines[index];
    }
    return INTERR_OK;
}

/**
 * stub_free_messages() - FreeInterruptMessages() of the fake controller, recorded.
 * @messages: the messages.
 * @count: how many.
 *
 * Return: INTERR_OK.
 */
static LONG stub_free_messages(CONST struct InterruptMessage *messages asm("a0"), ULONG count asm("d0"))
{
    for (ULONG index = 0; index < count; index++)
    {
        note("free", messages[index].im_Number, 0);
        blockUsed &= ~(1UL << (messages[index].im_Number - BLOCK_FIRST_NUMBER));
    }
    return INTERR_OK;
}

/**
 * stub_add_server() - AddInterruptServer(), recorded.
 * @number: the line.
 * @flags: INTF_ flags.
 * @server: the server.
 *
 * Return: INTERR_OK.
 */
static LONG stub_add_server(ULONG number asm("d0"), ULONG flags asm("d1"), struct Interrupt *server asm("a1"))
{
    (void)server;
    note("add", number, flags);
    return INTERR_OK;
}

/**
 * stub_rem_server() - RemInterruptServer(), recorded.
 * @number: the line.
 * @server: the server.
 *
 * Return: INTERR_OK.
 */
static LONG stub_rem_server(ULONG number asm("d0"), struct Interrupt *server asm("a1"))
{
    (void)server;
    note("rem", number, 0);
    return INTERR_OK;
}

/**
 * stub_enable() - EnableInterrupt(), recorded.
 * @number: the line.
 *
 * Return: INTERR_OK.
 */
static LONG stub_enable(ULONG number asm("d0"))
{
    note("enable", number, 0);
    return INTERR_OK;
}

/**
 * stub_disable() - DisableInterrupt(), recorded.
 * @number: the line.
 *
 * Return: INTERR_OK.
 */
static LONG stub_disable(ULONG number asm("d0"))
{
    note("disable", number, 0);
    return INTERR_OK;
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
    static const struct FakeFunction moduleFunctions[] = {
        {LVO_HB_ATTACH, (APTR)stub_attach},
        {LVO_HB_DETACH, (APTR)stub_detach},
        {LVO_HB_MAP_CONFIG, (APTR)stub_map_config},
        {LVO_HB_BUS_READY, (APTR)stub_bus_ready},
        {LVO_HB_ADD_INT_SERVER, (APTR)stub_hb_add},
        {LVO_HB_REM_INT_SERVER, (APTR)stub_hb_rem},
        {LVO_HB_SET_INT_MASK, (APTR)stub_hb_mask},
    };
    static const struct FakeFunction interruptFunctions[] = {
        {LVO_ADD_INTERRUPT_SERVER, (APTR)stub_add_server},
        {LVO_REM_INTERRUPT_SERVER, (APTR)stub_rem_server},
        {LVO_ENABLE_INTERRUPT, (APTR)stub_enable},
        {LVO_DISABLE_INTERRUPT, (APTR)stub_disable},
        {LVO_ALLOC_INTERRUPT_MESSAGES, (APTR)stub_alloc_messages},
        {LVO_FREE_INTERRUPT_MESSAGES, (APTR)stub_free_messages},
    };
    static struct Core core;
    struct ExecBase *exec = logic_exec();

    moduleBase = fake_library_create("the hostbridge module", HOSTBRIDGE_SLOTS, sizeof(struct Library), NULL,
                                     moduleFunctions, LOGIC_COUNT_OF(moduleFunctions));
    interruptBase = fake_library_create(INTERRUPTNAME, INTERRUPT_SLOTS, sizeof(struct Library), NULL, interruptFunctions,
                                        LOGIC_COUNT_OF(interruptFunctions));
    model(LVO_OPEN_LIBRARY, (APTR)stub_open_library);
    model(LVO_CLOSE_LIBRARY, (APTR)stub_close_library);
    model(LVO_OBTAIN_SEMAPHORE, (APTR)stub_obtain);
    model(LVO_OBTAIN_SEMAPHORE_SHARED, (APTR)stub_obtain);
    model(LVO_RELEASE_SEMAPHORE, (APTR)stub_release);

    /* Exec's memory list holds the blocks of ram= and nothing else */
    _NewMinList((struct MinList *)&exec->MemList);

    core.base.sysBase = exec;
    _NewMinList(&core.base.controllers);
    core.ctrl.bridge.hb_StructSize = sizeof(core.ctrl.bridge);
    core.ctrl.bridge.hb_Name = (CONST_STRPTR) "test";
    core.ctrl.bridge.hb_Outbound = &core.outbound;
    core.ctrl.bridge.hb_Inbound = core.inbound;
    core.ctrl.bridge.hb_MsgAddress[1] = SLOT_ADDRESS_LOW;
    core.ctrl.bridge.hb_MsgData = SLOT_FIRST_VALUE;
    core.ctrl.sysBase = exec;
    core.ctrl.host = moduleBase;
    core.ctrl.module_bridge = &core.ctrl.bridge;
    core.bus.controller = &core.ctrl;
    core.device.bus = &core.bus;
    core.device.header_type = PCI_HEADER_TYPE_NORMAL;
    core.device.bars_num = BARS;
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
    /* A bridge that was refused is not left attached, nor its module open */
    logic_print_number(prefix, ".attached", (ULONG)attachedBridges);
    openModules -= attachedBridges;
    if (!_IsMinListEmpty(&core->base.controllers))
    {
        const struct pci_controller *ctrl = (struct pci_controller *)core->base.controllers.mlh_Head;
        char key[LOGIC_KEY_TEXT];

        logic_key(key, prefix, ".flags");
        kv_hex(key, ctrl->bridge.hb_Flags);
        logic_print_flag(prefix, ".own", ctrl->module_bridge == &moduleBridge.hb);
    }
    return TRUE;
}

/**
 * step_module() - Have the modules take the nodes they are offered.
 * @context: the state.
 * @prefix: the step's prefix.
 * @operands: the size of the structure they return, and its flags.
 *
 * Return: FALSE for other operands.
 */
static BOOL step_module(void *context, const char *prefix, const char *operands)
{
    ULONG numbers[MODULE_NUMBERS];

    (void)context;
    (void)prefix;
    if (!logic_numbers(operands, numbers, MODULE_NUMBERS) || numbers[0] > MODULE_BYTES)
        return FALSE;
    moduleBridge.hb = (struct PCIHostBridge){.hb_StructSize = (UWORD)numbers[0], .hb_Name = (CONST_STRPTR) "module",
                                             .hb_InboundCount = 1, .hb_Inbound = &moduleInbound, .hb_Flags = numbers[1]};
    memset(&moduleBridge.bytes[numbers[0]], NOT_THE_MODULES, MODULE_BYTES - numbers[0]);
    moduleTakes = TRUE;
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
    core->ctrl.bridge.hb_OutboundCount = 1;
    return TRUE;
}

/**
 * step_outbound_flags() - Say what kind of window the bridge's is.
 * @context: the state.
 * @prefix: the step's prefix.
 * @operands: its pw_Flags.
 *
 * Return: FALSE for other operands.
 */
static BOOL step_outbound_flags(void *context, const char *prefix, const char *operands)
{
    struct Core *core = context;

    (void)prefix;
    return logic_numbers(operands, &core->outbound.pw_Flags, 1);
}

/**
 * step_outbound_high() - Put the bridge's window above 4 GiB on the PCI bus.
 * @context: the state.
 * @prefix: the step's prefix.
 * @operands: the upper half of its PCI address.
 *
 * Return: FALSE for other operands.
 */
static BOOL step_outbound_high(void *context, const char *prefix, const char *operands)
{
    struct Core *core = context;

    (void)prefix;
    return logic_numbers(operands, &core->outbound.pw_BusAddr[0], 1);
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
    if (!logic_numbers(operands, numbers, INBOUND_NUMBERS) || core->ctrl.bridge.hb_InboundCount == INBOUND_MAX)
        return FALSE;
    core->inbound[core->ctrl.bridge.hb_InboundCount++] = (struct PCIWindow){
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
 * step_buses() - Say which bus numbers the bridge has, and which the library gave it.
 * @context: the state.
 * @prefix: the step's prefix.
 * @operands: the library's number of the root bus, the bridge's, and the bridge's last.
 *
 * Return: FALSE for other operands.
 */
static BOOL step_buses(void *context, const char *prefix, const char *operands)
{
    struct Core *core = context;
    ULONG numbers[BUSES_NUMBERS];

    (void)prefix;
    if (!logic_numbers(operands, numbers, BUSES_NUMBERS))
        return FALSE;
    core->ctrl.bus_number_base = numbers[0];
    core->bus.bus_number = numbers[0];
    core->device.bdf = PCI_BDF(numbers[0], 0, 0);
    core->ctrl.bridge.hb_FirstBus = (UBYTE)numbers[1];
    core->ctrl.bridge.hb_LastBus = (UBYTE)numbers[2];
    return TRUE;
}

/**
 * print_bus_registers() - Print a PCI-to-PCI bridge's bus numbers: primary, secondary, subordinate.
 * @core: the state.
 * @prefix: the step's prefix.
 * @suffix: the fact's name.
 */
static void print_bus_registers(struct Core *core, const char *prefix, const char *suffix)
{
    u8 primary, secondary, subordinate;
    char text[LOGIC_VALUE_TEXT];

    pci_read_config8(&core->device, PCI_PRIMARY_BUS, &primary);
    pci_read_config8(&core->device, PCI_SECONDARY_BUS, &secondary);
    pci_read_config8(&core->device, PCI_SUBORDINATE_BUS, &subordinate);
    snprintf(text, sizeof(text), "%u %u %u", primary, secondary, subordinate);
    logic_print_text(prefix, suffix, text);
}

/**
 * step_bridge() - Set up the device as the bridge to one more bus.
 * @context: the state.
 * @prefix: the step's prefix.
 * @operands: none.
 *
 * Return: FALSE for operands.
 */
static BOOL step_bridge(void *context, const char *prefix, const char *operands)
{
    struct Core *core = context;
    struct pci_bus behind = {.controller = &core->ctrl, .parent = &core->bus, .pci_bridge = &core->device,
                             .bus_number = core->bus.bus_number + 1, .bus_number_last_sub = core->bus.bus_number + 1};

    /* A bridge has two base address registers; its bus numbers are where a device has the third */
    core->device.bars_num = 2;
    for (ULONG i = 2; i < BARS; i++)
        barResponse[i] = ~0UL;
    pciauto_prescan_setup_bridge(&behind);
    print_bus_registers(core, prefix, ".scanning");
    pciauto_postscan_setup_bridge(&behind);
    print_bus_registers(core, prefix, ".scanned");
    logic_print_number(prefix, ".mapped", mappedBus);
    return operands == NULL;
}

/**
 * step_bar() - Give the device a base address register.
 * @context: the state.
 * @prefix: the step's prefix.
 * @operands: its number, and what its two halves read after all ones were written.
 *
 * Return: FALSE for other operands, or a number there is not.
 */
static BOOL step_bar(void *context, const char *prefix, const char *operands)
{
    ULONG numbers[BAR_NUMBERS];

    (void)context;
    (void)prefix;
    if (!logic_numbers(operands, numbers, BAR_NUMBERS) || numbers[0] > BAR_ROM)
        return FALSE;
    barResponse[numbers[0]] = numbers[1];
    barFixed[numbers[0]] = numbers[0] == BAR_ROM ? 0 : BAR_TYPE_BITS;
    if (numbers[2] != 0)
    {
        if (numbers[0] + 1 >= BARS)
            return FALSE;
        barResponse[numbers[0] + 1] = numbers[2];
    }
    return TRUE;
}

/**
 * step_kept() - Give the device a BAR that already has an address, and print where the 68k sees it.
 * @context: the state.
 * @prefix: the step's prefix.
 * @operands: its number, its PCI address (two longwords), its size.
 *
 * Return: FALSE for other operands.
 */
static BOOL step_kept(void *context, const char *prefix, const char *operands)
{
    struct Core *core = context;
    ULONG numbers[KEPT_NUMBERS];
    char key[LOGIC_KEY_TEXT];

    if (!logic_numbers(operands, numbers, KEPT_NUMBERS) || numbers[0] >= BARS)
        return FALSE;
    struct pci_bar_info *bar = &core->device.bars[numbers[0]];
    bar->present = TRUE;
    bar->type = PCI_REGION_MEM;
    bar->bus_addr = (pci_addr_t)pci_window_u64(&numbers[1]);
    bar->size = numbers[3];
    bar->virt_addr = pci_bus_to_virt(&core->device, bar->bus_addr, bar->size, PCI_REGION_TYPE, PCI_REGION_MEM);
    logic_key(key, prefix, ".virtual");
    kv_hex(key, (ULONG)bar->virt_addr);
    return TRUE;
}

/**
 * step_configure() - Configure the device, and print what it got.
 * @context: the state.
 * @prefix: the step's prefix.
 * @operands: none.
 *
 * Return: FALSE for operands.
 */
static BOOL step_configure(void *context, const char *prefix, const char *operands)
{
    struct Core *core = context;
    char key[LOGIC_KEY_TEXT];
    u16 command;

    logic_print_flag(prefix, ".configured", pciauto_config_device(&core->device) >= 0);
    pci_read_config16(&core->device, PCI_COMMAND, &command);
    logic_key(key, prefix, ".command");
    kv_hex(key, command);
    for (ULONG i = 0; i < BARS; i++)
    {
        const struct pci_bar_info *bar = &core->device.bars[i];

        logic_key(key, prefix, ".register.%lu", (unsigned long)i);
        kv_hex(key, le32(*bar_register(i)));
        if (!bar->present)
            continue;
        logic_key(key, prefix, ".bar.%lu", (unsigned long)i);
        kv_hex(key, (ULONG)bar->virt_addr);
    }
    return operands == NULL;
}

/**
 * print_state() - After each step: whether everything obtained was given back.
 * @context: the state.
 * @prefix: the step's prefix.
 */
static void print_state(const void *context, const char *prefix)
{
    const struct Core *core = context;

    for (ULONG i = 0; i < callCount; i++)
    {
        char key[LOGIC_KEY_TEXT];

        logic_key(key, prefix, ".call.%lu", (unsigned long)i);
        kv_str(key, calls[i]);
    }
    logic_print_number(prefix, ".calls", callCount);
    callCount = 0;
    /* interrupt.library stays open while another block takes the messages */
    logic_print_flag(prefix, ".balanced",
                     openModules == (core->ctrl.interrupt_base != NULL ? 1 : 0) && semaphoreNesting == 0 && logic_forbids() == 0);
}

/**
 * step_slots() - Give the bridge message slots of its own.
 * @context: the state.
 * @prefix: unused.
 * @operands: how many.
 *
 * Return: FALSE for no number.
 */
static BOOL step_slots(void *context, const char *prefix, const char *operands)
{
    struct Core *core = context;
    ULONG count;

    (void)prefix;
    if (!logic_numbers(operands, &count, 1))
        return FALSE;
    core->ctrl.bridge.hb_MsgSlots = (UWORD)count;
    return TRUE;
}

/**
 * step_receiver() - Have the module report an interrupt controller that can receive the messages.
 * @context: the state.
 * @prefix: unused.
 * @operands: the controller's node.
 *
 * Return: FALSE without a tree or a node there.
 */
static BOOL step_receiver(void *context, const char *prefix, const char *operands)
{
    struct Core *core = context;
    struct Library *DeviceTreeBase = core->DeviceTreeBase;

    (void)prefix;
    core->ctrl.bridge.hb_MsgBlock = DeviceTreeBase != NULL && operands != NULL ? DT_OpenKey((CONST_STRPTR)operands) : NULL;
    return core->ctrl.bridge.hb_MsgBlock != NULL;
}

/**
 * step_window() - Give the bridge a window to the receiver of receiver=.
 * @context: the state.
 * @prefix: unused.
 * @operands: the PCI address, high and low, and the size.
 *
 * Return: FALSE for other operands.
 */
static BOOL step_window(void *context, const char *prefix, const char *operands)
{
    struct Core *core = context;
    ULONG numbers[WINDOW_MSG_NUMBERS];

    (void)prefix;
    if (!logic_numbers(operands, numbers, LOGIC_COUNT_OF(numbers)))
        return FALSE;
    core->messageWindow.pw_BusAddr[0] = numbers[0];
    core->messageWindow.pw_BusAddr[1] = numbers[1];
    core->messageWindow.pw_Size[1] = numbers[2];
    core->ctrl.bridge.hb_MsgWindow = &core->messageWindow;
    return TRUE;
}

/**
 * step_intlib() - Make interrupt.library present, with its controller for the node.
 * @context: unused.
 * @prefix: unused.
 * @operands: the controller's message lines, and the address they are written to, high and low.
 *
 * Return: FALSE for other operands or more lines than the fake has.
 */
static BOOL step_intlib(void *context, const char *prefix, const char *operands)
{
    ULONG numbers[INTLIB_NUMBERS];

    (void)context;
    (void)prefix;
    if (!logic_numbers(operands, numbers, LOGIC_COUNT_OF(numbers)) || numbers[0] > BLOCK_LINES_MAX)
        return FALSE;
    interruptPresent = TRUE;
    blockLines = numbers[0];
    blockAddress[0] = numbers[1];
    blockAddress[1] = numbers[2];
    return TRUE;
}

/**
 * step_choose() - Select what receives the controller's messages, and print it.
 * @context: the state.
 * @prefix: the step's prefix.
 * @operands: none.
 *
 * Return: FALSE without a tree, or for operands.
 */
static BOOL step_choose(void *context, const char *prefix, const char *operands)
{
    struct Core *core = context;
    struct ExecBase *SysBase = logic_exec();
    struct Library *DeviceTreeBase = core->DeviceTreeBase;
    char key[LOGIC_KEY_TEXT];

    (void)SysBase;
    if (DeviceTreeBase == NULL || operands != NULL)
        return FALSE;
    blockKey = NULL;
    pci_msg_choose(&core->ctrl, DeviceTreeBase);
    logic_key(key, prefix, ".source");
    kv_str(key, core->ctrl.interrupt_base != NULL ? "block" : "bridge");

    CONST_STRPTR receiver = NULL;
    struct TagItem tags[] = {{PRM_MessageController, (ULONG)&receiver}, {TAG_DONE, 0}};

    LibGetBoardAttrsA(&core->board, tags, &core->base);
    logic_key(key, prefix, ".receiver");
    kv_str(key, receiver != NULL ? (const char *)receiver : "none");
    logic_print_number(prefix, ".slots", core->ctrl.slot_count);
    logic_key(key, prefix, ".asked");
    kv_str(key, blockKey != NULL ? (const char *)DT_GetKeyName(blockKey) : "nobody");
    return TRUE;
}

/**
 * step_unchoose() - Give up the controller's source of messages.
 * @context: the state.
 * @prefix: unused.
 * @operands: none.
 *
 * Return: FALSE for operands.
 */
static BOOL step_unchoose(void *context, const char *prefix, const char *operands)
{
    struct Core *core = context;

    (void)prefix;
    pci_msg_release(&core->ctrl);
    return operands == NULL;
}

/**
 * print_messages() - Print the messages of the last answer: message.N.
 * @core: the state.
 * @prefix: the step's prefix.
 */
static void print_messages(const struct Core *core, const char *prefix)
{
    for (ULONG i = 0; i < core->messageCount; i++)
    {
        char key[LOGIC_KEY_TEXT];
        char text[LOGIC_VALUE_TEXT];
        const struct InterruptMessage *message = &core->messages[i];

        logic_key(key, prefix, ".message.%lu", (unsigned long)i);
        snprintf(text, sizeof(text), "%lu 0x%lx%08lx 0x%lx", (unsigned long)message->im_Number,
                 (unsigned long)message->im_AddressHigh, (unsigned long)message->im_AddressLow,
                 (unsigned long)message->im_Data);
        kv_str(key, text);
    }
    logic_print_number(prefix, ".messages", core->messageCount);
}

/**
 * step_any() - Reserve messages in no order, and print them.
 * @context: the state.
 * @prefix: the step's prefix.
 * @operands: how many are wanted.
 *
 * Return: FALSE for no number, or more than a device can have.
 */
static BOOL step_any(void *context, const char *prefix, const char *operands)
{
    struct Core *core = context;
    ULONG count;

    if (!logic_numbers(operands, &count, 1) || count > MSI_MAX_VECTORS)
        return FALSE;
    core->messageCount = pci_msg_alloc_any(&core->ctrl, count, core->messages);
    print_messages(core, prefix);
    return TRUE;
}

/**
 * step_block() - Reserve a block of messages, and print them.
 * @context: the state.
 * @prefix: the step's prefix.
 * @operands: how many, a power of two.
 *
 * Return: FALSE for no number, or more than a device can have.
 */
static BOOL step_block(void *context, const char *prefix, const char *operands)
{
    struct Core *core = context;
    ULONG count;

    if (!logic_numbers(operands, &count, 1) || count > MSI_MAX_VECTORS)
        return FALSE;
    core->messageCount = pci_msg_alloc_block(&core->ctrl, count, core->messages) ? count : 0;
    print_messages(core, prefix);
    return TRUE;
}

/**
 * step_give() - Release messages of the last answer.
 * @context: the state.
 * @prefix: unused.
 * @operands: the first of them, and how many.
 *
 * Return: FALSE for operands that pass the last answer.
 */
static BOOL step_give(void *context, const char *prefix, const char *operands)
{
    struct Core *core = context;
    ULONG numbers[2];

    (void)prefix;
    if (!logic_numbers(operands, numbers, LOGIC_COUNT_OF(numbers)) || numbers[0] + numbers[1] > core->messageCount)
        return FALSE;
    pci_msg_free(&core->ctrl, &core->messages[numbers[0]], numbers[1]);
    return TRUE;
}

/**
 * step_server() - Add or remove the server of a message of the last answer.
 * @context: the state.
 * @prefix: the step's prefix.
 * @operands: which message.
 * @add: TRUE to add.
 *
 * Return: FALSE for a message the last answer has not.
 */
static BOOL step_server(void *context, const char *prefix, const char *operands, BOOL add)
{
    struct Core *core = context;
    ULONG index;

    if (!logic_numbers(operands, &index, 1) || index >= core->messageCount)
        return FALSE;
    if (add)
        logic_print_number(prefix, ".result", (ULONG)pci_msg_add_server(&core->ctrl, &core->messages[index], &core->server));
    else
        pci_msg_rem_server(&core->ctrl, &core->messages[index], &core->server);
    return TRUE;
}

/**
 * step_add_server() - pci_msg_add_server(); see step_server().
 * @context: the state.
 * @prefix: the step's prefix.
 * @operands: which message.
 *
 * Return: step_server()'s.
 */
static BOOL step_add_server(void *context, const char *prefix, const char *operands)
{
    return step_server(context, prefix, operands, TRUE);
}

/**
 * step_rem_server() - pci_msg_rem_server(); see step_server().
 * @context: the state.
 * @prefix: the step's prefix.
 * @operands: which message.
 *
 * Return: step_server()'s.
 */
static BOOL step_rem_server(void *context, const char *prefix, const char *operands)
{
    return step_server(context, prefix, operands, FALSE);
}

/**
 * step_mask() - Hold a message of the last answer back, or let it through.
 * @context: the state.
 * @prefix: unused.
 * @operands: which message, and whether it is held back.
 *
 * Return: FALSE for a message the last answer has not.
 */
static BOOL step_mask(void *context, const char *prefix, const char *operands)
{
    struct Core *core = context;
    ULONG numbers[2];

    (void)prefix;
    if (!logic_numbers(operands, numbers, LOGIC_COUNT_OF(numbers)) || numbers[0] >= core->messageCount)
        return FALSE;
    pci_msg_set_mask(&core->ctrl, &core->messages[numbers[0]], numbers[1] != 0);
    return TRUE;
}

static const struct LogicStep steps[] = {
    {"tree", step_tree},           {"attach", step_attach}, {"outbound", step_outbound},
    {"inbound", step_inbound},     {"ram", step_ram},       {"build", step_build},
    {"tags", step_tags},           {"unknown-tag", step_unknown_tag},
    {"translate", step_translate}, {"pool", step_pool},
    {"bar", step_bar},             {"configure", step_configure},
    {"module", step_module},       {"outbound-flags", step_outbound_flags},
    {"outbound-high", step_outbound_high}, {"kept", step_kept},
    {"buses", step_buses},         {"bridge", step_bridge},
    {"slots", step_slots},         {"receiver", step_receiver}, {"window", step_window},
    {"intlib", step_intlib},
    {"choose", step_choose},       {"unchoose", step_unchoose},
    {"any", step_any},             {"block", step_block},   {"give", step_give},
    {"server", step_add_server},   {"unserver", step_rem_server},
    {"mask", step_mask},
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
