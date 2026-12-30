// SPDX-License-Identifier: GPL-2.0-only
/*
 * Copyright (c) 2014 Google, Inc
 * Written by Simon Glass <sjg@chromium.org>
 */
#define __NOLIBBASE__
#define EXEC_BASE_NAME SysBase /* a local in every function, from its context's sysBase */
#include <pci.h>
#include <debug.h>
#include <pci_bar.h>
#include <pci_util.h>
#include <pci_io.h>

/* The region of @ctlr that holds @len bytes at bus address @bus_addr, or NULL. */
static const struct pci_region *pci_region_of_bus(const struct pci_controller *ctlr, pci_addr_t bus_addr, size_t len, u32 mask, u32 flags)
{
	for (u32 i = 0; i < ctlr->region_count; i++)
	{
		const struct pci_region *res = &ctlr->regions[i];

		if ((res->flags & mask) != flags || bus_addr < res->bus_start)
			continue;

		pci_addr_t offset = bus_addr - res->bus_start;
		if (offset < res->size && len <= res->size - offset)
			return res;
	}
	return NULL;
}

BOOL pci_bus_in_window(struct pci_device *dev, pci_addr_t bus_addr, size_t len, u32 type)
{
	return pci_region_of_bus(pci_get_controller(dev->bus), bus_addr, len, PCI_REGION_TYPE | PCI_REGION_SYS_MEMORY, type) != NULL;
}

void *pci_bus_to_virt(struct pci_device *dev, pci_addr_t bus_addr, size_t len, u32 mask, u32 flags)
{
	const struct pci_region *res = pci_region_of_bus(pci_get_controller(dev->bus), bus_addr, len, mask, flags);
	if (res == NULL || res->virt_start == NULL)
	{
		/* pci_addr_t is 32-bit unless CONFIG_SYS_PCI_64BIT, so widen before the
		 * shift: the hi/lo pair then prints correctly under either config. */
		Kprintf("[pcie] %s: bus address 0x%lx%08lx is in no window the 68k can reach\n", __func__,
				(ULONG)((u64)bus_addr >> 32), (ULONG)(bus_addr & 0xffffffff));
		return NULL;
	}

	return res->virt_start + (bus_addr - res->bus_start);
}

pci_addr_t pci_virt_to_bus(struct pci_device *dev, void *virt_addr, size_t len, u32 mask, u32 flags)
{
	const struct pci_controller *ctlr = pci_get_controller(dev->bus);
	const u8 *virt = (const u8 *)virt_addr;

	for (u32 i = 0; i < ctlr->region_count; i++)
	{
		const struct pci_region *res = &ctlr->regions[i];

		if ((res->flags & mask) != flags || res->virt_start == NULL || virt < res->virt_start)
			continue;

		ULONG offset = (ULONG)(virt - res->virt_start);
		if (offset < res->size && len <= res->size - offset)
			return (pci_addr_t)(res->bus_start + offset);
	}

	Kprintf("[pcie] %s: address 0x%lx is in no window of the bridge\n", __func__, (ULONG)virt_addr);
	return 0;
}
