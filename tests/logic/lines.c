// SPDX-License-Identifier: GPL-2.0-only
/*
 * lines.c - the steps of lines.h: the bridge's interrupt lines on interrupt.library, on
 * gic400.library where there is no interrupt.library, and with neither.
 *
 * Both libraries are models here. Each keeps the servers it was given, the one of
 * interrupt.library several on a line, the one of gic400.library one. interrupt.library's
 * numbers are the GIC's plus NUMBER_SHIFT, so that a number shows which library made it.
 * The bridge's registers are a block of RAM.
 *
 * interrupts= prints msi and pin.1 to pin.4 (INTA to INTD): the lines found, -1 for none.
 *
 * lines= prints:
 *
 *     library     the library whose calls the module made: interrupt, gic400 or none
 *     slots       the message slots the bridge offers afterwards (hb_MsgSlots)
 *     msi         the line of the server that splits the messages, -1 without one
 *     level       whether that line was added as a level, as the trees say
 *     receiving   whether the bridge was told to take messages
 *     first       HBAddIntServer() of a server on INTA
 *     second      the same of a second server there
 *     pin         the line the first one is on, -1 when it was refused
 *     shared      how many servers that line has then
 *     left        the servers still on any line after HBRemIntServer() of both and
 *                 brcm_irq_close()
 *     open        the libraries still open then
 */

#define __NOLIBBASE__
#include <proto/devicetree.h>
#include <exec/interrupts.h>
#include <exec/libraries.h>

#include <string.h>

#include <brcmstb.h>
#include <iomem.h>
#include <libraries/gic400.h>
#include <libraries/interrupt.h>

#include <emu68test/kv.h>
#include <emu68test/logic.h>

#include "describe.h"
#include "lines.h"

#define SERVERS_MAX 8u		 /* the test adds three */
#define NUMBER_SHIFT 1000u	 /* the model of interrupt.library: its number of the GIC's line 0 */
#define LIBRARY_SLOTS 50u	 /* more functions than either library has */
#define REGISTER_BYTES 0x4600u /* up to the last register of the MSI block */
#define GIC_CELLS 3u		 /* <type number trigger> */
#define GIC_SPI_FIRST 32u	 /* the GIC's number of shared interrupt 0 */
#define GIC_TRIGGER_EDGE 1u	 /* the third cell of a line that rings on a rising edge */

/* The functions the module calls, as the libraries' FD files number them. */
enum Lvo : LONG
{
    LVO_OPEN_LIBRARY = -552,
    LVO_CLOSE_LIBRARY = -414,
    LVO_RESOLVE_INTERRUPT = -30,
    LVO_ADD_INTERRUPT_SERVER = -36,
    LVO_REM_INTERRUPT_SERVER = -42,
    LVO_ADD_INT_SERVER_EX = -30,
    LVO_REM_INT_SERVER_EX = -36,
};

/* Which library there is. */
enum Libraries : UBYTE
{
    HAS_INTERRUPT, /* interrupt.library; gic400.library is then never asked for */
    HAS_GIC400,
    HAS_NONE,
};

/* A server on a line. */
struct Served
{
    ULONG number;             /* the line */
    ULONG flags;              /* INTF_EDGE if it was added as an edge */
    struct Interrupt *server; /* NULL: a free entry */
};

static struct
{
    enum Libraries libraries;
    struct Library *interruptBase;
    struct Library *gic400Base;
    LONG open;         /* OpenLibrary() calls that worked, less CloseLibrary() calls */
    const char *called; /* the library whose calls were made */
    struct Served served[SERVERS_MAX];
    UBYTE registers[REGISTER_BYTES];
} model;

/* ---- The servers both libraries keep ---- */

/**
 * servers_on() - Count the servers of a line.
 * @number: the line.
 *
 * Return: how many it has.
 */
static ULONG servers_on(ULONG number)
{
    ULONG count = 0;

    for (ULONG i = 0; i < SERVERS_MAX; i++)
    {
        if (model.served[i].server != NULL && model.served[i].number == number)
            count++;
    }
    return count;
}

/**
 * served_by() - Find a server.
 * @server: the server.
 *
 * Return: its entry, NULL if it is on no line.
 */
static struct Served *served_by(const struct Interrupt *server)
{
    for (ULONG i = 0; i < SERVERS_MAX; i++)
    {
        if (model.served[i].server == server)
            return &model.served[i];
    }
    return NULL;
}

/**
 * serve() - Put a server on a line.
 * @library: the library that was called.
 * @number: the line.
 * @flags: INTF_EDGE for an edge.
 * @server: the server.
 *
 * Return: INTERR_OK, or INTERR_NO_MEMORY with every entry taken.
 */
static LONG serve(const char *library, ULONG number, ULONG flags, struct Interrupt *server)
{
    struct Served *entry = served_by(NULL);

    model.called = library;
    if (entry == NULL)
        return INTERR_NO_MEMORY;
    *entry = (struct Served){.number = number, .flags = flags, .server = server};
    return INTERR_OK;
}

/**
 * unserve() - Take a server off its line.
 * @number: the line.
 * @server: the server.
 *
 * Return: INTERR_OK, or INTERR_NOT_FOUND if it is not on this line.
 */
static LONG unserve(ULONG number, const struct Interrupt *server)
{
    struct Served *entry = served_by(server);

    if (entry == NULL || entry->number != number)
        return INTERR_NOT_FOUND;
    entry->server = NULL;
    return INTERR_OK;
}

/* ---- interrupt.library ---- */

/**
 * stub_resolve_interrupt() - ResolveInterrupt(): a shared interrupt of the GIC.
 * @controller: the controller's node.
 * @specifier: <type number trigger>.
 * @cells: how many there are.
 * @route: receives the number and the flags.
 *
 * Return: INTERR_OK, or INTERR_DEVTREE for another specifier.
 */
static LONG stub_resolve_interrupt(APTR controller asm("a0"), CONST ULONG *specifier asm("a1"), ULONG cells asm("d0"),
                                   struct InterruptRoute *route asm("a2"))
{
    (void)controller;
    if (cells != GIC_CELLS || specifier[0] != 0)
        return INTERR_DEVTREE;
    route->ir_Number = NUMBER_SHIFT + GIC_SPI_FIRST + specifier[1];
    route->ir_Flags = specifier[2] == GIC_TRIGGER_EDGE ? INTF_EDGE : 0;
    return INTERR_OK;
}

/**
 * stub_add_interrupt_server() - AddInterruptServer(): one more server on the line.
 * @number: the line.
 * @flags: its INTF_ flags.
 * @server: the server.
 *
 * Return: serve()'s.
 */
static LONG stub_add_interrupt_server(ULONG number asm("d0"), ULONG flags asm("d1"), struct Interrupt *server asm("a1"))
{
    return serve("interrupt", number, flags, server);
}

/**
 * stub_rem_interrupt_server() - RemInterruptServer().
 * @number: the line.
 * @server: the server.
 *
 * Return: unserve()'s.
 */
static LONG stub_rem_interrupt_server(ULONG number asm("d0"), struct Interrupt *server asm("a1"))
{
    return unserve(number, server);
}

/* ---- gic400.library ---- */

/**
 * stub_add_int_server_ex() - AddIntServerEx(): the one server of a line.
 * @number: the line.
 * @priority: unused.
 * @edge: whether it rings on an edge.
 * @server: the server.
 *
 * Return: serve()'s, or GIC400_ERR_ALREADY_REGISTERED for a line that has a server.
 */
static LONG stub_add_int_server_ex(ULONG number asm("d0"), UBYTE priority asm("d1"), BOOL edge asm("d2"),
                                   struct Interrupt *server asm("a1"))
{
    (void)priority;
    if (servers_on(number) != 0)
        return GIC400_ERR_ALREADY_REGISTERED;
    return serve("gic400", number, edge ? INTF_EDGE : 0, server);
}

/**
 * stub_rem_int_server_ex() - RemIntServerEx().
 * @number: the line.
 * @server: the server.
 *
 * Return: unserve()'s.
 */
static LONG stub_rem_int_server_ex(ULONG number asm("d0"), struct Interrupt *server asm("a1"))
{
    return unserve(number, server);
}

/* ---- exec.library ---- */

/**
 * stub_open_library() - OpenLibrary(): the library that libraries= chose, and no other.
 * @name: the name asked for.
 * @version: unused.
 *
 * Return: its base, or NULL.
 */
static struct Library *stub_open_library(const char *name asm("a1"), ULONG version asm("d0"))
{
    struct Library *base = NULL;

    (void)version;
    if (model.libraries == HAS_INTERRUPT && strcmp(name, INTERRUPTNAME) == 0)
        base = model.interruptBase;
    else if (model.libraries == HAS_GIC400 && strcmp(name, "gic400.library") == 0)
        base = model.gic400Base;
    if (base != NULL)
        model.open++;
    return base;
}

/**
 * stub_close_library() - CloseLibrary().
 * @base: the library.
 */
static void stub_close_library(struct Library *base asm("a1"))
{
    (void)base;
    model.open--;
}

/**
 * model_libraries() - Make the two libraries, and have Exec open them. Once.
 */
static void model_libraries(void)
{
    static const struct FakeFunction execFunctions[] = {
        {LVO_OPEN_LIBRARY, (APTR)stub_open_library},
        {LVO_CLOSE_LIBRARY, (APTR)stub_close_library},
    };
    static const struct FakeFunction interruptFunctions[] = {
        {LVO_RESOLVE_INTERRUPT, (APTR)stub_resolve_interrupt},
        {LVO_ADD_INTERRUPT_SERVER, (APTR)stub_add_interrupt_server},
        {LVO_REM_INTERRUPT_SERVER, (APTR)stub_rem_interrupt_server},
    };
    static const struct FakeFunction gic400Functions[] = {
        {LVO_ADD_INT_SERVER_EX, (APTR)stub_add_int_server_ex},
        {LVO_REM_INT_SERVER_EX, (APTR)stub_rem_int_server_ex},
    };

    if (model.interruptBase != NULL)
        return;
    fake_library_model((struct Library *)logic_exec(), execFunctions, LOGIC_COUNT_OF(execFunctions));
    model.interruptBase = fake_library_create(INTERRUPTNAME, LIBRARY_SLOTS, sizeof(struct Library), NULL,
                                              interruptFunctions, LOGIC_COUNT_OF(interruptFunctions));
    model.gic400Base = fake_library_create("gic400.library", LIBRARY_SLOTS, sizeof(struct Library), NULL,
                                           gic400Functions, LOGIC_COUNT_OF(gic400Functions));
}

/* ---- Steps ---- */

/**
 * step_libraries() - Choose the interrupt library there is.
 * @context: unused.
 * @prefix: unused.
 * @operands: interrupt, gic400 or none.
 *
 * Return: FALSE for another word.
 */
BOOL step_libraries(void *context, const char *prefix, const char *operands)
{
    static const char *const names[] = {[HAS_INTERRUPT] = "interrupt", [HAS_GIC400] = "gic400", [HAS_NONE] = "none"};

    (void)context;
    (void)prefix;
    for (ULONG i = 0; operands != NULL && i < LOGIC_COUNT_OF(names); i++)
    {
        if (strcmp(operands, names[i]) == 0)
        {
            model.libraries = (enum Libraries)i;
            return TRUE;
        }
    }
    return FALSE;
}

/**
 * line_of() - The line a server is on.
 * @server: the server.
 *
 * Return: its number, -1 if it is on none.
 */
static LONG line_of(const struct Interrupt *server)
{
    const struct Served *entry = served_by(server);

    return entry != NULL ? (LONG)entry->number : -1;
}

/**
 * open_bridge() - Have the module take a node's interrupts, with the bridge's registers in RAM.
 * @bridge: the bridge; everything in it is overwritten.
 * @operands: the node's path.
 *
 * Return: FALSE without a tree or a node there.
 */
static BOOL open_bridge(struct brcm_pcie *bridge, const char *operands)
{
    struct Library *DeviceTreeBase = served_tree();
    APTR node = DeviceTreeBase != NULL && operands != NULL ? DT_OpenKey((CONST_STRPTR)operands) : NULL;

    if (node == NULL)
        return FALSE;

    model_libraries();
    model.called = "none";
    memset(model.registers, 0, sizeof(model.registers));
    memset(bridge, 0, sizeof(*bridge));
    bridge->sysBase = logic_exec();
    bridge->reg_base = model.registers;
    bridge->hb.hb_Name = (CONST_STRPTR) "bridge";
    brcm_irq_open(bridge, DeviceTreeBase, node);
    return TRUE;
}

/**
 * step_interrupts() - Print the lines the module finds for a node's interrupts.
 * @context: unused.
 * @prefix: the step's prefix.
 * @operands: the node's path.
 *
 * Return: FALSE without a tree or a node there.
 */
BOOL step_interrupts(void *context, const char *prefix, const char *operands)
{
    static struct brcm_pcie bridge;
    char key[LOGIC_KEY_TEXT];

    (void)context;
    if (!open_bridge(&bridge, operands))
        return FALSE;

    logic_key(key, prefix, ".msi");
    kv_num(key, (LONG)bridge.msi_line.number); /* INT_LINE_NONE is -1 */
    for (ULONG pin = 1; pin <= BRCM_INTX_PINS; pin++)
    {
        logic_key(key, prefix, ".pin.%lu", (unsigned long)pin);
        kv_num(key, (LONG)bridge.pin_line[pin - 1].number);
    }
    brcm_irq_close(&bridge);
    return TRUE;
}

/**
 * step_lines() - Take a node's interrupts as the module does, and give them back.
 * @context: unused.
 * @prefix: the step's prefix.
 * @operands: the node's path.
 *
 * Return: FALSE without a tree or a node there.
 */
BOOL step_lines(void *context, const char *prefix, const char *operands)
{
    static struct brcm_pcie bridge;
    static struct Interrupt first, second;
    const ULONG inta = PCIHB_INT_PIN(0, 1);
    char key[LOGIC_KEY_TEXT];

    (void)context;
    if (!open_bridge(&bridge, operands))
        return FALSE;

    const struct Served *demux = served_by(&bridge.msi_isr);
    logic_print_number(prefix, ".slots", bridge.hb.hb_MsgSlots);
    logic_key(key, prefix, ".msi");
    kv_num(key, line_of(&bridge.msi_isr));
    logic_print_flag(prefix, ".level", demux != NULL && (demux->flags & INTF_EDGE) == 0);
    logic_print_flag(prefix, ".receiving",
                     (mmio_read32(model.registers + PCIE_MISC_MSI_BAR_CONFIG_LO) & MSI_BAR_CONFIG_LO_ENABLE) != 0);

    logic_key(key, prefix, ".first");
    kv_num(key, brcm_irq_add_server(&bridge, inta, &first));
    logic_key(key, prefix, ".second");
    kv_num(key, brcm_irq_add_server(&bridge, inta, &second));
    logic_key(key, prefix, ".pin");
    kv_num(key, line_of(&first));
    logic_print_number(prefix, ".shared", line_of(&first) >= 0 ? servers_on((ULONG)line_of(&first)) : 0);
    logic_print_text(prefix, ".library", model.called);

    brcm_irq_rem_server(&bridge, inta, &second);
    brcm_irq_rem_server(&bridge, inta, &first);
    brcm_irq_close(&bridge);

    ULONG left = 0;
    for (ULONG i = 0; i < SERVERS_MAX; i++)
        left += model.served[i].server != NULL;
    logic_print_number(prefix, ".left", left);
    logic_key(key, prefix, ".open");
    kv_num(key, model.open);
    return TRUE;
}
