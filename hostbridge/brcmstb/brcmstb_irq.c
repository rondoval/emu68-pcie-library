// SPDX-License-Identifier: GPL-2.0-only
/* Copyright (C) 2009 - 2019 Broadcom */
/*
 * Broadcom STB PCIe host bridge: its interrupt sources.
 *
 * The bridge has two kinds.  The four INTx pins of the root port each have a
 * GIC line of their own.  The message interrupts (MSI, MSI-X) share one: a
 * device's message sets a bit - its slot - in the bridge's MSI_INTR2 status
 * register, and the bridge raises its MSI line while any unmasked bit is
 * set.  The demux server here reads the register and calls the server bound
 * to each slot that is set.
 *
 * Both go through gic400.library.  Without it the bridge has no interrupt
 * sources at all: hb_MsgSlots stays 0 and every HBAddIntServer() fails.
 */

#ifdef __INTELLISENSE__
#include <clib/gic400_protos.h>
#include <clib/exec_protos.h>
#else
#define __NOLIBBASE__
#define EXEC_BASE_NAME SysBase /* a local in every function, from its context's sysBase */
#define GIC400_BASE_NAME pcie->gic400Base
#include <proto/gic400.h>
#include <proto/exec.h>
#endif

#include <exec/interrupts.h>

#include <brcmstb.h>
#include <bits.h>
#include <debug.h>
#include <errors.h>
#include <intserver.h>
#include <iomem.h>

/*
 * Priority and trigger are properties of the GIC line, not of the server:
 * once gic400 chains servers they are set by whoever registers first.
 * Everything in this stack registers with the same pair, so a shared line
 * cannot end up configured against anyone's wishes.
 */
#define BRCM_GIC_PRIORITY 0 /* GIC priority of every line the bridge registers */
#define BRCM_GIC_EDGE FALSE /* level-triggered: PCI INTx is level by specification,
							 * and the MSI line is level too */

static inline void *brcm_reg(const struct brcm_pcie *pcie, u32 offset)
{
	return pcie->reg_base + offset;
}

/*
 * Call an interrupt server with the Exec server ABI (A1 = is_Data,
 * A5 = is_Code, A6 = SysBase; D0/D1/A0/A1/A5/A6 scratch) plus D0 = the slot.
 * A5 is saved inside the asm: the compiler may be using it as the frame
 * pointer, which a clobber cannot protect.
 */
static inline void brcm_call_server(const struct Interrupt *server, ULONG slot, struct ExecBase *sysBase)
{
	register ULONG d0 asm("d0") = slot;
	register APTR a1 asm("a1") = server->is_Data;
	register struct ExecBase *a6 asm("a6") = sysBase;

	__asm__ __volatile__(
		"move.l %%a5,-(%%sp)\n\t"
		"move.l %[code],%%a5\n\t"
		"jsr (%%a5)\n\t"
		"move.l (%%sp)+,%%a5"
		: "+d"(d0), "+a"(a1), "+a"(a6)
		: [code] "a"(server->is_Code)
		: "d1", "a0", "cc", "memory");
}

/*
 * brcm_msi_demux_isr - the demux server gic400 calls (A6 = SysBase, which is
 * passed on to the slot servers: reading $4 is an Amiga-bus cycle).
 *
 * STATUS and CLR use the relaxed accessors.  STATUS is consumed at once; CLR
 * stays ordered ahead of any later access to the bridge (Device memory), and
 * gic400 issues a dsb before its EOI.  A CLR landing late could only wipe an
 * MSI that arrived after the device's data write (PCIe ordering puts the MSI
 * behind it), which the woken task's drain sees anyway.
 *
 * STATUS is not filtered by the slot masks: a masked slot that has latched a
 * message is dispatched here when another slot fires.  For a slot masked by
 * its driver that is harmless - in the mask-in-ISR / unmask-after-drain
 * pattern the server re-masks and re-signals a task that drains anyway - and
 * an unbound slot has no server to call.  It keeps the demux free of shared
 * mask state.
 *
 * Returns handled (non-zero, Z clear) only when STATUS had something in it,
 * not-ours (0, Z set) otherwise: gic400 takes one server per IRQ today, but
 * when it chains them a server that always claims the interrupt would cut the
 * walk short and starve whatever else sits on the line.  See
 * interrupt-chaining.md in the gic400 component.
 */
static EMU68_INTSERVER(brcm_msi_demux_isr)
ULONG brcm_msi_demux_isr(struct ExecBase *SysBase asm("a6"), struct brcm_pcie *pcie asm("a1"), ULONG gic_irq asm("d0"))
{
	(void)gic_irq;

	u32 status = mmio_read32_relaxed(brcm_reg(pcie, PCIE_MSI_INTR2_STATUS));
	if (!status)
		return 0;

	do
	{
		u32 slot = (u32)__builtin_ctz(status);
		status &= status - 1u;

		/* Clear before calling so a re-assertion during the handler is
		 * not lost — the hardware will re-set the status bit. */
		mmio_write32_relaxed(1u << slot, brcm_reg(pcie, PCIE_MSI_INTR2_CLR));

		const struct Interrupt *server = pcie->servers[slot];
		if (server != NULL)
			brcm_call_server(server, slot, SysBase);
	} while (status);

	return 1;
}

/*
 * gic400 takes one server per IRQ today, so a second device swizzled onto an
 * INTx line is refused with ALREADY_REGISTERED.  That is gic400's limit, not
 * ours: when it chains, the call starts succeeding and each server is called
 * for every interrupt on the line.
 */
static LONG brcm_gic_add_server(struct brcm_pcie *pcie, s32 gic_irq, struct Interrupt *isr)
{
	if (pcie->gic400Base == NULL || gic_irq < 0)
		return PCIHB_ERR_NOINT;

	LONG r = AddIntServerEx((ULONG)gic_irq, BRCM_GIC_PRIORITY, BRCM_GIC_EDGE, isr);
	if (r == 0)
		return PCIHB_OK;

	Kprintf("[pcie] %s: AddIntServerEx(irq=%ld) failed: %ld\n", pcie->hb.hb_Name, (LONG)gic_irq, r);
	return r == GIC400_ERR_ALREADY_REGISTERED ? PCIHB_ERR_BUSY : PCIHB_ERR_FAIL;
}

/* The GIC line of a pin source; every root-bus device is wired alike here. */
static s32 brcm_pin_gic_irq(const struct brcm_pcie *pcie, ULONG source)
{
	ULONG pin = PCIHB_INT_PIN_NUMBER(source);

	return pin >= 1 && pin <= BRCM_INTX_PINS ? pcie->pin_gic_irq[pin - 1] : -1;
}

LONG brcm_irq_add_server(struct brcm_pcie *pcie, ULONG source, struct Interrupt *isr)
{
	if (PCIHB_INT_IS_PIN(source))
		return brcm_gic_add_server(pcie, brcm_pin_gic_irq(pcie, source), isr);

	if (source >= pcie->hb.hb_MsgSlots)
		return PCIHB_ERR_NOINT;

	/*
	 * A slot is masked from attach and open only while a server is bound to
	 * it.  Binding first drops whatever the slot still holds: a message from
	 * the previous owner that was already on its way when that owner closed
	 * its device lands after the unbind and stays latched.
	 */
	pcie->servers[source] = isr;
	mmio_write32(1u << source, brcm_reg(pcie, PCIE_MSI_INTR2_CLR));
	mmio_write32(1u << source, brcm_reg(pcie, PCIE_MSI_INTR2_MASK_CLR));
	return PCIHB_OK;
}

void brcm_irq_rem_server(struct brcm_pcie *pcie, ULONG source, struct Interrupt *isr)
{
	if (PCIHB_INT_IS_PIN(source))
	{
		RemIntServerEx((ULONG)brcm_pin_gic_irq(pcie, source), isr);
		return;
	}

	mmio_write32(1u << source, brcm_reg(pcie, PCIE_MSI_INTR2_MASK_SET));
	pcie->servers[source] = NULL;
}

/*
 * The runtime mask of a slot: MSI_INTR2 MASK_SET and MASK_CLR.  A masked slot
 * still latches its status bit and raises the line once unmasked, so nothing
 * is lost.  Relaxed (no barrier of its own): a mask written from an interrupt
 * server completes before the GIC samples the line again, because gic400
 * issues a dsb before its EOI; nothing waits on an unmask.
 */
void brcm_irq_set_mask(struct brcm_pcie *pcie, ULONG source, BOOL masked)
{
	mmio_write32_relaxed(1u << source, brcm_reg(pcie, masked ? PCIE_MSI_INTR2_MASK_SET : PCIE_MSI_INTR2_MASK_CLR));
}

void brcm_irq_open(struct brcm_pcie *pcie)
{
	struct ExecBase *SysBase = pcie->sysBase;

	pcie->gic400Base = OpenLibrary((CONST_STRPTR) "gic400.library", 0);
	if (pcie->gic400Base == NULL)
	{
		Kprintf("[pcie] %s: no gic400.library: the bus works, without interrupts\n", pcie->hb.hb_Name);
		return;
	}

	pcie->msi_isr.is_Node.ln_Type = NT_INTERRUPT;
	pcie->msi_isr.is_Node.ln_Name = (char *)pcie->hb.hb_Name;
	pcie->msi_isr.is_Data = (APTR)pcie;
	pcie->msi_isr.is_Code = (APTR)brcm_msi_demux_isr;
	if (brcm_gic_add_server(pcie, pcie->msi_gic_irq, &pcie->msi_isr) != PCIHB_OK)
	{
		Kprintf("[pcie] %s: no MSI interrupt: pin interrupts only\n", pcie->hb.hb_Name);
		return;
	}

	/* Tell the bridge which address is the message target and which data
	 * value is slot 0; it matches both against what devices write. */
	mmio_write32(pcie->hb.hb_MsgAddress[1] | MSI_BAR_CONFIG_LO_ENABLE, brcm_reg(pcie, PCIE_MISC_MSI_BAR_CONFIG_LO));
	mmio_write32(pcie->hb.hb_MsgAddress[0], brcm_reg(pcie, PCIE_MISC_MSI_BAR_CONFIG_HI));
	mmio_write32(PCIE_MISC_MSI_DATA_CONFIG_VAL_32, brcm_reg(pcie, PCIE_MISC_MSI_DATA_CONFIG));
	pcie->hb.hb_MsgSlots = BRCM_MSI_SLOTS;
}

void brcm_irq_close(struct brcm_pcie *pcie)
{
	struct ExecBase *SysBase = pcie->sysBase;

	if (pcie->gic400Base == NULL)
		return;

	if (pcie->hb.hb_MsgSlots)
	{
		mmio_write32(0xffffffff, brcm_reg(pcie, PCIE_MSI_INTR2_MASK_SET));
		RemIntServerEx((ULONG)pcie->msi_gic_irq, &pcie->msi_isr);
		pcie->hb.hb_MsgSlots = 0;
	}
	CloseLibrary(pcie->gic400Base);
	pcie->gic400Base = NULL;
}
