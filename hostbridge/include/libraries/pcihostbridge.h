/* SPDX-License-Identifier: MPL-2.0 OR GPL-2.0+ */
/*
 * The interface between pcie.library and a PCI host bridge module.
 *
 * A host bridge (a "root complex" in PCI Express terms) is the piece of a
 * system-on-chip that connects the CPU to a PCI bus.  pcie.library knows PCI:
 * enumeration, address assignment, capabilities, a device's interrupt
 * registers.  It knows no particular bridge.  Each bridge is driven by a
 * module, an AmigaOS library named after the device tree's "compatible"
 * string of the bridge ("brcm,bcm2711-pcie" is bcm2711-pcie.hostbridge), which
 * pcie.library opens when it finds such a node.  The module's calls are in
 * pcihostbridge.sfd (proto/pcihostbridge.h); pcie.library is their only
 * caller.
 *
 * HBAttach() brings the bridge up and returns the structure below, which
 * tells pcie.library everything it needs to know about it.  The module owns
 * the structure until HBDetach(); pcie.library reads it once, when HBAttach()
 * returns.
 *
 * Library and module need not be of the same age:
 *
 *   A new field goes to the end of struct PCIHostBridge, and 0 in it means what
 *   a module without it does.  The library takes the fields the module's
 *   hb_StructSize covers and 0 for the rest.  It does not see fields that are
 *   newer than itself.
 *   What an older library must not overlook is a flag in hb_Flags: the library
 *   refuses a bridge with a flag it does not know.
 *   A new call goes to the end of pcihostbridge.sfd.  Before the library makes
 *   a call beyond HBSetIntMask() it checks that the module's lib_NegSize
 *   reaches it.
 *   struct PCIWindow never changes, because the windows are arrays.
 */

#ifndef LIBRARIES_PCIHOSTBRIDGE_H
#define LIBRARIES_PCIHOSTBRIDGE_H

#include <exec/types.h>

/*
 * struct PCIWindow - one address window through the bridge.
 *
 * An outbound window is a range of PCI bus addresses the CPU can reach:
 * device BARs are placed inside it.  An inbound window is a range of CPU
 * memory a device can reach (for DMA), and the bus address it has for the
 * device.  A bridge has at least one, and with several the bus address minus the
 * 68k address is the same in all: that is PRM_DMAOffset (libraries/pcie.h).
 * Addresses and sizes are 64-bit, high word first.
 */
struct PCIWindow
{
    ULONG pw_Flags;      /* PCIWF_* */
    ULONG pw_BusAddr[2]; /* first PCI bus address */
    ULONG pw_CPUAddr[2]; /* the CPU (ARM physical) address it corresponds to */
    APTR  pw_Virtual;    /* the 68k address it corresponds to; NULL: outbound not mapped, inbound address 0 */
    ULONG pw_Size[2];    /* length in bytes */
};

/*
 * pw_Flags: the address space of an outbound window; memory unless PCIWF_IO.
 * The library leaves out an outbound window with a flag it does not know.
 */
#define PCIWF_IO       (1UL << 0) /* I/O space */
#define PCIWF_PREFETCH (1UL << 1) /* prefetchable memory */

/*
 * struct PCIHostBridge - what HBAttach() returns.
 *
 * A device raises a message-signalled interrupt (MSI or MSI-X) by writing a
 * 16-bit value to an address.  The bridge offers hb_MsgSlots such messages:
 * for slot n the address is hb_MsgAddress and the value hb_MsgData + n.
 *
 * On some machines the messages can also go to an interrupt controller outside
 * the bridge, for example the MIP of a Raspberry Pi 5.  The bridge then only
 * forwards the device's write.  The module reports this with two fields:
 *
 *   hb_MsgBlock   the device-tree node of that interrupt controller, which the
 *                 "msi-parent" property of the bridge's node refers to
 *   hb_MsgWindow  the PCI addresses the bridge forwards to it (pw_BusAddr and
 *                 pw_Size), and the CPU address they are forwarded to
 *                 (pw_CPUAddr)
 *
 * It sets both, or leaves both NULL if the bridge forwards nothing.
 * pcie.library then allocates messages from the controller's driver in
 * interrupt.library, and uses them only if their address is inside
 * hb_MsgWindow, because a write to any other address is lost.  If that fails,
 * it uses the bridge's own slots, so a module sets hb_MsgSlots in both cases.
 *
 * Bus numbers are the bridge's own, those in the "bus-range" of its node: the
 * root bus is hb_FirstBus, and HBMapConfig() and the bus number registers of
 * the PCI-to-PCI bridges get numbers from there on.  The numbers a driver sees
 * differ from them when there are several host bridges.
 */
struct PCIHostBridge
{
    UWORD             hb_StructSize;    /* sizeof(struct PCIHostBridge) as the module was built */
    UWORD             hb_MsgSlots;      /* message interrupt slots; 0: pin interrupts only */
    ULONG             hb_MsgAddress[2]; /* PCI bus address a device writes its message to */
    UWORD             hb_MsgData;       /* message value of slot 0 */
    UBYTE             hb_FirstBus;      /* number of the root bus */
    UBYTE             hb_LastBus;       /* highest bus number the bridge decodes */
    UWORD             hb_OutboundCount;
    UWORD             hb_InboundCount;
    struct PCIWindow *hb_Outbound;
    struct PCIWindow *hb_Inbound;
    CONST_STRPTR      hb_Name;          /* for log lines */
    APTR              hb_MsgBlock;      /* node of an interrupt controller that can receive the messages, or NULL */
    struct PCIWindow *hb_MsgWindow;     /* the PCI addresses forwarded to hb_MsgBlock; NULL without one */
    ULONG             hb_Flags;         /* PCIHBF_* */
};

/*
 * hb_Flags: what pcie.library has to do differently for this bridge.
 *
 * PCIHBF_KEEP_SETUP  The firmware has set up the buses behind the bridge, and
 *                    devices may be running.  The library keeps the bus numbers,
 *                    the windows of the PCI-to-PCI bridges and the BARs as they
 *                    are, and assigns nothing: a BAR whose address is 0 or in no
 *                    outbound window is not used, and what is behind a
 *                    PCI-to-PCI bridge without valid bus numbers is not found.
 *                    To learn the size of the BARs it writes to them for a moment,
 *                    with the device's address decoding off, unless the device
 *                    tree has the sizes.  It calls
 *                    HBMapConfig() with interrupts disabled then, so that must
 *                    not wait or need interrupts.  It switches message interrupts
 *                    off, which drivers switch on again.
 *                    HBDetach() leaves the bridge running.
 */
#define PCIHBF_KEEP_SETUP (1UL << 0)

/*
 * Interrupt sources of a bridge, as HBAddIntServer(), HBRemIntServer() and
 * HBSetIntMask() name them.
 *
 * PCIHB_INT_MSG(slot)        a message slot, 0..hb_MsgSlots-1
 * PCIHB_INT_PIN(devfn, pin)  an interrupt pin (1 = INTA .. 4 = INTD) as it
 *                            arrives from the root-bus device @devfn
 *                            (device << 3 | function), after pcie.library
 *                            has followed it through any bridges below
 */
#define PCIHB_INT_MSG(slot)       ((ULONG)(slot))
#define PCIHB_INT_PIN(devfn, pin) (0x10000UL | ((ULONG)(devfn) << 8) | (ULONG)(pin))
#define PCIHB_INT_IS_PIN(source)  (((source) & 0x10000UL) != 0)
#define PCIHB_INT_PIN_DEVFN(source) (((source) >> 8) & 0xffUL)
#define PCIHB_INT_PIN_NUMBER(source) ((source) & 0xffUL)

/* HBAddIntServer() results */
#define PCIHB_OK        0  /* attached, source enabled */
#define PCIHB_ERR_BUSY  (-1) /* the source's interrupt line already has a server */
#define PCIHB_ERR_NOINT (-2) /* the bridge has no such source, or no interrupt controller */
#define PCIHB_ERR_FAIL  (-3) /* the interrupt controller refused */

#endif /* LIBRARIES_PCIHOSTBRIDGE_H */
