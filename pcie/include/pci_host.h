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
 * pci_host_bus() - the number a host bridge has for a bus
 * @ctlr: Controller the bus is behind
 * @bus:  The library's number, which runs on from one controller to the next
 *
 * Return: the bridge's own, as its devices' registers and HBMapConfig() use it.
 */
static inline u32 pci_host_bus(const struct pci_controller *ctlr, u32 bus)
{
	return bus - ctlr->bus_number_base + ctlr->bridge.hb_FirstBus;
}

/* The library's number for the bridge's bus @host_bus: the way back from pci_host_bus(). */
static inline u32 pci_library_bus(const struct pci_controller *ctlr, u32 host_bus)
{
	return host_bus - ctlr->bridge.hb_FirstBus + ctlr->bus_number_base;
}

/* Whether the firmware has set up what is behind the bridge, and it has to stay so (pci_keep.h). */
static inline BOOL pci_keeps_setup(const struct pci_controller *ctlr)
{
	return (ctlr->bridge.hb_Flags & PCIHBF_KEEP_SETUP) != 0;
}

/**
 * pci_host_map_config() - the configuration space of one function
 * @ctlr:  Controller the function is behind
 * @bdf:   Its bus/device/function, see PCI_BDF(); the bus number is the
 *         library's, which the wrapper turns into the bridge's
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
	return (volatile u8 *)HBMapConfig(ctlr->module_bridge, pci_host_bus(ctlr, PCI_BUS(bdf)),
									  (PCI_DEV(bdf) << 3) | PCI_FUNC(bdf));
}

/* HBBusReady(): the library is done with enumeration and BARs. */
static inline void pci_host_bus_ready(const struct pci_controller *ctlr)
{
	struct Library *PCIHostBridgeBase = ctlr->host;
	HBBusReady(ctlr->module_bridge);
}

/* HBAddIntServer(): PCIHB_OK or a PCIHB_ERR_*; @source is a PCIHB_INT_*(). */
static inline LONG pci_host_add_int_server(const struct pci_controller *ctlr, ULONG source, struct Interrupt *isr)
{
	struct Library *PCIHostBridgeBase = ctlr->host;
	return HBAddIntServer(ctlr->module_bridge, source, isr);
}

static inline void pci_host_rem_int_server(const struct pci_controller *ctlr, ULONG source, struct Interrupt *isr)
{
	struct Library *PCIHostBridgeBase = ctlr->host;
	HBRemIntServer(ctlr->module_bridge, source, isr);
}

/* HBSetIntMask(): the runtime gate of a message slot, callable from an interrupt server. */
static inline void pci_host_set_int_mask(const struct pci_controller *ctlr, ULONG source, BOOL masked)
{
	struct Library *PCIHostBridgeBase = ctlr->host;
	HBSetIntMask(ctlr->module_bridge, source, masked);
}

#endif /* _PCI_HOST_H */
