/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * The core's calls into the host bridge module of a controller.
 *
 * The module is a library (libraries/pcihostbridge.h); its base is in the
 * controller, so each call names the controller and the wrapper supplies the
 * base.  Nothing else in the core includes proto/pcihostbridge.h.
 */

#ifndef _PCI_HOST_H
#define _PCI_HOST_H

#include <pci.h> /* PCI_BUS(), PCI_DEV(), PCI_FUNC() */

#ifndef __NOLIBBASE__
#define __NOLIBBASE__
#endif
#ifdef __INTELLISENSE__
#include <clib/pcihostbridge_protos.h>
#else
#include <proto/pcihostbridge.h>
#endif

/* Read a 64-bit field of struct PCIWindow, which stores two ULONGs, the high one first. */
static inline u64 pci_window_u64(const ULONG *pair)
{
	return ((u64)pair[0] << 32) | pair[1];
}

/**
 * pci_host_map_config() - the configuration space of one function
 * @ctlr:  Controller the function is behind
 * @bdf:   Its bus/device/function, see PCI_BDF(); the bus number is the
 *         library's, which the wrapper makes relative to the bridge
 *
 * The pointer is valid until the next call for the same controller: a bridge
 * may have one window that it switches between functions.  Callers hold the
 * library semaphore, or run before the library has clients.
 *
 * Return: 4 KiB of little-endian configuration space, or NULL when the
 * function cannot be reached (no such device, link down).
 */
static inline volatile u8 *pci_host_map_config(const struct pci_controller *ctlr, pci_dev_t bdf)
{
	struct Library *PCIHostBridgeBase = ctlr->host;
	return (volatile u8 *)HBMapConfig(ctlr->hb, (ULONG)PCI_BUS(bdf) - ctlr->bus_number_base,
									  (PCI_DEV(bdf) << 3) | PCI_FUNC(bdf));
}

/* HBBusReady(): enumeration and BAR assignment are done. */
static inline void pci_host_bus_ready(const struct pci_controller *ctlr)
{
	struct Library *PCIHostBridgeBase = ctlr->host;
	HBBusReady(ctlr->hb);
}

/* HBAddIntServer(): PCIHB_OK or a PCIHB_ERR_*; @source is a PCIHB_INT_*(). */
static inline LONG pci_host_add_int_server(const struct pci_controller *ctlr, ULONG source, struct Interrupt *isr)
{
	struct Library *PCIHostBridgeBase = ctlr->host;
	return HBAddIntServer(ctlr->hb, source, isr);
}

static inline void pci_host_rem_int_server(const struct pci_controller *ctlr, ULONG source, struct Interrupt *isr)
{
	struct Library *PCIHostBridgeBase = ctlr->host;
	HBRemIntServer(ctlr->hb, source, isr);
}

/* HBSetIntMask(): the runtime gate of a message slot, callable from an interrupt server. */
static inline void pci_host_set_int_mask(const struct pci_controller *ctlr, ULONG source, BOOL masked)
{
	struct Library *PCIHostBridgeBase = ctlr->host;
	HBSetIntMask(ctlr->hb, source, masked);
}

#endif /* _PCI_HOST_H */
