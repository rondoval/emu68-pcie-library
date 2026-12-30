/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * The message interrupts (MSI, MSI-X) of a controller's devices.
 *
 * A device raises a message interrupt by writing a value to an address.  On a
 * given machine one of two pieces of hardware receives these writes:
 *
 *   the host bridge      It has a number of message slots (hb_MsgSlots in struct
 *                        PCIHostBridge).  Its module calls the interrupt server
 *                        of a slot.  This is so on a Pi 4 and a CM4.
 *   another block        An interrupt controller of its own, which has a driver
 *                        in interrupt.library.  The bridge only forwards the
 *                        write to it (hb_MsgBlock).  On a Pi 5 this is the MIP.
 *
 * pci_msg_choose() selects one of the two when the bridge is attached.  The
 * choice holds for all devices of the controller until pci_msg_release().
 *
 * The rest of the core does not need to know which one was selected.  Both
 * give a message as a struct InterruptMessage (libraries/interrupt.h): the
 * address and the value for the device, and a number.  The number is the
 * bridge's slot, or the number of an interrupt line of interrupt.library.
 *
 * Except for pci_msg_set_mask(), only one task at a time may call these
 * functions.  The library's calls hold its semaphore for that.
 */
#ifndef _PCI_MSG_H
#define _PCI_MSG_H

#include <pci_types.h>
#include <exec/interrupts.h>

/**
 * pci_msg_choose() - select what receives the messages of the controller's devices
 * @pcie:           The controller, zeroed except for sysBase, host, module_bridge and bridge
 * @DeviceTreeBase: devicetree.resource
 *
 * Selects the block that the bridge's module reports in hb_MsgBlock if
 * interrupt.library opens, has a driver for the block, and that driver
 * allocates messages with an address the bridge forwards.  In every other case
 * it selects the bridge's own slots, and writes the reason to the debug log if
 * the module reported a block.
 */
void pci_msg_choose(struct pci_controller *pcie, APTR DeviceTreeBase);

/** pci_msg_release() - close what pci_msg_choose() opened; every message must have been freed */
void pci_msg_release(struct pci_controller *pcie);

/**
 * pci_msg_alloc_any() - allocate up to @n independent messages, as MSI-X uses them
 * @pcie:     The controller
 * @n:        The number wanted, at most MSI_MAX_VECTORS
 * @messages: Receives the messages
 *
 * Return: the number allocated, 0 to @n.
 */
u32 pci_msg_alloc_any(struct pci_controller *pcie, u32 n, struct InterruptMessage *messages);

/**
 * pci_msg_alloc_block() - allocate a block of @n messages, as MSI uses them
 * @pcie:     The controller
 * @n:        The number wanted, a power of two, at most MSI_MAX_VECTORS
 * @messages: Receives the messages
 *
 * All messages of a block have the same address.  The value of the first is a
 * multiple of @n, and each of the others is one higher than the one before.
 *
 * Return: TRUE; FALSE if no such block is free.
 */
BOOL pci_msg_alloc_block(struct pci_controller *pcie, u32 n, struct InterruptMessage *messages);

/** pci_msg_free() - free @n messages; their servers must have been removed */
void pci_msg_free(struct pci_controller *pcie, const struct InterruptMessage *messages, u32 n);

/**
 * pci_msg_add_server() - set the interrupt server of a message and enable the message
 *
 * Return: PCIHB_OK or a PCIHB_ERR_* code (libraries/pcihostbridge.h).
 */
LONG pci_msg_add_server(struct pci_controller *pcie, const struct InterruptMessage *message, struct Interrupt *isr);

/** pci_msg_rem_server() - disable a message and remove its interrupt server */
void pci_msg_rem_server(struct pci_controller *pcie, const struct InterruptMessage *message, struct Interrupt *isr);

/**
 * pci_msg_set_mask() - disable (@masked TRUE) or enable a message that has a server
 *
 * May be called from an interrupt server: it accesses the bridge or the
 * interrupt controller, never the device.  A message that arrives while
 * disabled stays pending, and its server is called once it is enabled again.
 */
void pci_msg_set_mask(struct pci_controller *pcie, const struct InterruptMessage *message, BOOL masked);

#endif /* _PCI_MSG_H */
