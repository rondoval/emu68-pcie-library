// SPDX-License-Identifier: GPL-2.0-only
/*
 * Generic, controller-agnostic interrupt-vector management.  See pci_irq.h.
 *
 * Holds the message-slot pool (a bitmap of the bridge's slots), the choice of
 * interrupt type, and the type-agnostic dispatch over dev->active.mode.
 * Per-type reservation and capability programming live in pcie_msi.c /
 * pcie_msix.c / pci_int.c; the interrupt lines themselves belong to the
 * controller's host bridge module (pci_host.h).
 */

#define __NOLIBBASE__
#define EXEC_BASE_NAME SysBase /* a local in every function, from its context's sysBase */
#include <bits.h>
#include <errors.h>

#include <pci.h>
#include <pci_irq.h>
#include <pci_util.h>
#include <pci_host.h>

/* ---- message-slot pool (pcie->msi_used bitmap over pcie->msi_slots slots) ---- */

u32 pci_irq_slots_alloc_any(struct pci_controller *pcie, u32 n, s32 *out)
{
	u32 k = 0;
	for (s32 i = 0; i < (s32)pcie->msi_slots && k < n; i++)
	{
		if (!(pcie->msi_used & (1u << i)))
		{
			pcie->msi_used |= (1u << i);
			out[k++] = i;
		}
	}
	return k;
}

s32 pci_irq_slots_alloc_aligned(struct pci_controller *pcie, u32 n)
{
	for (u32 base = 0; base + n <= pcie->msi_slots; base += n)
	{
		u32 mask = (n >= 32) ? 0xffffffffu : (((1u << n) - 1u) << base);
		if ((pcie->msi_used & mask) == 0)
		{
			pcie->msi_used |= mask;
			return (s32)base;
		}
	}
	return -1;
}

void pci_irq_slots_free(struct pci_controller *pcie, const s32 *slots, u32 n)
{
	for (u32 i = 0; i < n; i++)
		pcie->msi_used &= ~(1u << (u32)slots[i]);
}

/* ---- allocation ---- */

s32 pci_irq_vectors_alloc(struct pci_device *dev, u32 min, u32 max, u32 flags)
{
	if (dev->active.mode)
		return -EBUSY;
	if (min < 1)
		min = 1;
	if (max > MSI_MAX_VECTORS)
		max = MSI_MAX_VECTORS;
	if (max < min)
		return -ERANGE;

	/* Best type first; the next one is tried when the one before it is not
	 * allowed or fails, and the last failure is the one reported. */
	u32 mode;
	s32 n = -ENODEV;
	if ((flags & PCI_IRQ_MSIX) && (n = pci_msix_alloc(dev, min, max)) > 0)
		mode = PCI_IRQ_MSIX;
	else if ((flags & PCI_IRQ_MSI) && (n = pci_msi_alloc(dev, min, max)) > 0)
		mode = PCI_IRQ_MSI;
	else if ((flags & PCI_IRQ_INTX) && (n = pci_intx_alloc(dev, min, max)) > 0)
		mode = PCI_IRQ_INTX;
	else
		return n;

	dev->active.mode = mode;
	dev->active.nvec = (u16)n;
	return n;
}

/* ---- servers ---- */

/* The host bridge's interrupt source behind @vec. */
static ULONG pci_irq_vec_source(const struct pci_device *dev, u32 vec)
{
	if (dev->active.mode == PCI_IRQ_INTX)
		return dev->intx.source;
	return PCIHB_INT_MSG(dev->active.slots[vec]);
}

/*
 * Device-level vector gate: the MSI-X table entry or the MSI per-vector mask
 * bit (a PCIe write).  Opened when a server is added, closed when it is
 * removed; the runtime mask (pci_irq_vec_mask/unmask) works at the root complex.
 * MSI per-vector masking is optional: without mask bits the MSI gate does nothing.
 */
static void pci_irq_vec_close(struct pci_device *dev, u32 vec)
{
	if (dev->active.mode == PCI_IRQ_MSIX)
		pci_msix_entry_mask(dev, vec);
	else
		pci_msi_update_mask(dev, 0, BIT(vec));
}

static void pci_irq_vec_open(struct pci_device *dev, u32 vec)
{
	if (dev->active.mode == PCI_IRQ_MSIX)
		pci_msix_entry_unmask(dev, vec);
	else
		pci_msi_update_mask(dev, BIT(vec), 0);
}

s32 pci_irq_add_server(struct pci_device *dev, u32 vec, struct Interrupt *isr)
{
	struct pci_controller *pcie = pci_get_controller(dev->bus);

	if (vec >= dev->active.nvec)
		return -EINVAL;
	if (dev->active.servers[vec])
		return -EBUSY;

	/* The bridge first: its source is enabled before the device may raise it */
	LONG r = pci_host_add_int_server(pcie, pci_irq_vec_source(dev, vec), isr);
	if (r != PCIHB_OK)
		return r == PCIHB_ERR_BUSY ? -EBUSY : -EIO;
	dev->active.servers[vec] = isr;

	if (dev->active.mode == PCI_IRQ_INTX)
		pci_intx(dev, TRUE); /* let the device assert the line */
	else
		pci_irq_vec_open(dev, vec);
	return 0;
}

void pci_irq_rem_server(struct pci_device *dev, u32 vec, struct Interrupt *isr)
{
	struct pci_controller *pcie = pci_get_controller(dev->bus);

	if (vec >= dev->active.nvec || dev->active.servers[vec] != isr)
		return;

	/* Quiet the device before its server goes */
	if (dev->active.mode == PCI_IRQ_INTX)
		pci_intx(dev, FALSE);
	else
		pci_irq_vec_close(dev, vec);

	pci_host_rem_int_server(pcie, pci_irq_vec_source(dev, vec), isr);
	dev->active.servers[vec] = NULL;
}

/* ---- teardown ---- */

void pci_irq_vectors_free(struct pci_device *dev)
{
	/* Detach what is still attached, so there is one teardown path */
	for (u32 v = 0; v < dev->active.nvec; v++)
	{
		struct Interrupt *server = dev->active.servers[v];
		if (server)
			pci_irq_rem_server(dev, v, server);
	}

	if (dev->active.mode == PCI_IRQ_MSIX)
		pci_msix_shutdown(dev);
	else if (dev->active.mode == PCI_IRQ_MSI)
		pci_msi_shutdown(dev);

	if (dev->active.mode != PCI_IRQ_INTX)
		pci_irq_slots_free(pci_get_controller(dev->bus), dev->active.slots, dev->active.nvec);

	dev->active.mode = 0;
	dev->active.nvec = 0;
}

/* ---- runtime mask ---- */

/*
 * MaskIntVector/UnmaskIntVector.  MSI and MSI-X: the host bridge's message
 * slot, local to the bridge rather than a PCIe transaction, ISR-safe; a
 * message that arrives while masked latches and fires on unmask.  Also covers MSI
 * functions without per-vector mask bits.
 * INTx: the command-register INTX_DISABLE bit, unconditionally.  It gates this
 * device only, so on a line shared with another function it quiets our own
 * contribution and leaves the rest of the line alone - there is no pending
 * state to guard.  A config-space access, hence task context only.
 */
BOOL pci_irq_vec_mask(struct pci_device *dev, u32 vec)
{
	if (vec >= dev->active.nvec)
		return FALSE;

	if (dev->active.mode == PCI_IRQ_INTX)
		pci_intx(dev, FALSE);
	else
		pci_host_set_int_mask(pci_get_controller(dev->bus), PCIHB_INT_MSG(dev->active.slots[vec]), TRUE);
	return TRUE;
}

BOOL pci_irq_vec_unmask(struct pci_device *dev, u32 vec)
{
	if (vec >= dev->active.nvec)
		return FALSE;

	if (dev->active.mode == PCI_IRQ_INTX)
		pci_intx(dev, TRUE);
	else
		pci_host_set_int_mask(pci_get_controller(dev->bus), PCIHB_INT_MSG(dev->active.slots[vec]), FALSE);
	return TRUE;
}
