// SPDX-License-Identifier: GPL-2.0-only
/* Copyright (C) 2009 - 2019 Broadcom */
/*
 * Broadcom STB PCIe host bridge: its interrupts.
 *
 * The bridge has two kinds.  Each of the four INTx pins of the root port has an
 * interrupt line of its own.  All message interrupts (MSI, MSI-X) share one
 * line.  A device's message sets the bit of its slot in the MSI_INTR2 status
 * register, and the bridge asserts the MSI line while any unmasked bit is set.
 * The interrupt server in this file, the MSI demux, reads that register and
 * calls the server of every slot whose bit is set.
 *
 * The lines belong to the interrupt controller, whose driver is
 * interrupt.library, or gic400.library on an Emu68 without it.  intline.h uses
 * the one that is there.  Without either, hb_MsgSlots stays 0 and every
 * HBAddIntServer() fails.
 *
 * Whether a line is level- or edge-triggered is read from the device tree.  On
 * a CM4 and a Pi 5 all five are level-triggered.
 */

#ifdef __INTELLISENSE__
#include <clib/exec_protos.h>
#else
#define __NOLIBBASE__
#define EXEC_BASE_NAME SysBase /* a local in every function, from its context's sysBase */
#include <proto/exec.h>
#endif

#include <exec/interrupts.h>

#include <brcmstb.h>
#include <bits.h>
#include <debug.h>
#include <errors.h>
#include <intline.h>
#include <intserver.h>
#include <iomem.h>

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
 * brcm_msi_demux_isr - the demux server on the MSI line (A6 = SysBase, which is
 * passed on to the slot servers: reading $4 is an Amiga-bus cycle).
 *
 * STATUS and CLR use the relaxed accessors.  STATUS is consumed at once; CLR
 * stays ordered ahead of any later access to the bridge (Device memory), and
 * the GIC's driver issues a dsb before its EOI.  A CLR landing late could only
 * wipe an MSI that arrived after the device's data write (PCIe ordering puts
 * the MSI behind it), which the woken task's drain sees anyway.
 *
 * STATUS is not filtered by the slot masks: a masked slot that has latched a
 * message is dispatched here when another slot fires.  For a slot masked by
 * its driver that is harmless - in the mask-in-ISR / unmask-after-drain
 * pattern the server re-masks and re-signals a task that drains anyway - and
 * an unbound slot has no server to call.  It keeps the demux free of shared
 * mask state.
 *
 * Returns handled (non-zero, Z clear) only when STATUS had something in it,
 * not-ours (0, Z set) otherwise.  This has to be correct: interrupt.library
 * disables a line if its servers return "not ours" for too many interrupts in
 * a short time, and the bridge would get no more messages.
 */
static EMU68_INTSERVER(brcm_msi_demux_isr)
ULONG brcm_msi_demux_isr(struct ExecBase *SysBase asm("a6"), struct brcm_pcie *pcie asm("a1"), ULONG unused asm("d0"))
{
	(void)unused;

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
 * Add a server to an interrupt line of the bridge.  @line is NULL, or its
 * number INT_LINE_NONE, if the bridge does not have the interrupt.
 *
 * Several devices can share the line of an INTx pin.  interrupt.library accepts
 * a server for each of them and calls them all for every interrupt.
 * gic400.library accepts one per line and refuses any other with
 * INTERR_REGISTERED.
 */
static LONG brcm_line_add_server(struct brcm_pcie *pcie, const struct int_line *line, struct Interrupt *isr)
{
	if (line == NULL || line->number == INT_LINE_NONE)
		return PCIHB_ERR_NOINT;

	const LONG error = int_line_add_server(&pcie->interrupts, line, isr);
	if (error == INTERR_OK)
		return PCIHB_OK;

	Kprintf("[pcie] %s: cannot add a server to interrupt %lu: error %ld\n", pcie->hb.hb_Name, line->number, error);
	return error == INTERR_REGISTERED ? PCIHB_ERR_BUSY : PCIHB_ERR_FAIL;
}

/*
 * Return the line of a pin source (PCIHB_INT_PIN()), or NULL if the pin number
 * is invalid.  The device number in it does not matter: on these bridges the
 * pins of every device on the root bus are wired to the same four lines.
 */
static const struct int_line *brcm_pin_line(const struct brcm_pcie *pcie, ULONG source)
{
	const ULONG pin = PCIHB_INT_PIN_NUMBER(source);

	return pin >= 1 && pin <= BRCM_INTX_PINS ? &pcie->pin_line[pin - 1] : NULL;
}

LONG brcm_irq_add_server(struct brcm_pcie *pcie, ULONG source, struct Interrupt *isr)
{
	if (PCIHB_INT_IS_PIN(source))
		return brcm_line_add_server(pcie, brcm_pin_line(pcie, source), isr);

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
		const struct int_line *line = brcm_pin_line(pcie, source);

		if (line != NULL)
			int_line_rem_server(&pcie->interrupts, line, isr);
		return;
	}

	mmio_write32(1u << source, brcm_reg(pcie, PCIE_MSI_INTR2_MASK_SET));
	pcie->servers[source] = NULL;
}

/*
 * The runtime mask of a slot: MSI_INTR2 MASK_SET and MASK_CLR.  A masked slot
 * still latches its status bit and raises the line once unmasked, so nothing
 * is lost.  Relaxed (no barrier of its own): a mask written from an interrupt
 * server completes before the GIC samples the line again, because the GIC's
 * driver issues a dsb before its EOI; nothing waits on an unmask.
 */
void brcm_irq_set_mask(struct brcm_pcie *pcie, ULONG source, BOOL masked)
{
	mmio_write32_relaxed(1u << source, brcm_reg(pcie, masked ? PCIE_MSI_INTR2_MASK_SET : PCIE_MSI_INTR2_MASK_CLR));
}

/* "interrupts" of the bridge's node: the first is the bridge's own, the second the MSI line */
#define BRCM_DT_INTERRUPT_MSI 1

/* Get the interrupt line of a device-tree interrupt, or log why there is none. */
static void brcm_resolve_line(struct brcm_pcie *pcie, APTR DeviceTreeBase, const struct dt_interrupt *interrupt,
							  struct int_line *line)
{
	const LONG error = int_line_resolve(&pcie->interrupts, DeviceTreeBase, interrupt, line);
	if (error != INTERR_OK)
		Kprintf("[pcie] %s: no line for an interrupt of %s: error %ld\n", pcie->hb.hb_Name,
				DT_GetKeyName(interrupt->controller), error);
}

/* Set msi_line and pin_line from the bridge's node; an interrupt that is not there gets INT_LINE_NONE. */
static void brcm_find_lines(struct brcm_pcie *pcie, APTR DeviceTreeBase, APTR node)
{
	struct dt_interrupt interrupt;

	pcie->msi_line.number = INT_LINE_NONE;
	if (DT_ResolveInterrupt(DeviceTreeBase, node, BRCM_DT_INTERRUPT_MSI, &interrupt))
		brcm_resolve_line(pcie, DeviceTreeBase, &interrupt, &pcie->msi_line);

	for (u32 pin = 1; pin <= BRCM_INTX_PINS; pin++)
	{
		struct int_line *line = &pcie->pin_line[pin - 1];

		/* Device 0 is used for the lookup; the pins of all devices have the same lines */
		line->number = INT_LINE_NONE;
		if (DT_ResolvePciInterrupt(DeviceTreeBase, node, 0, pin, &interrupt))
			brcm_resolve_line(pcie, DeviceTreeBase, &interrupt, line);
	}
}

void brcm_irq_open(struct brcm_pcie *pcie, APTR DeviceTreeBase, APTR node)
{
	struct ExecBase *SysBase = pcie->sysBase;

	/* Continue without a library: every line is then INT_LINE_NONE, which brcm_line_add_server() refuses */
	if (!int_service_open(SysBase, &pcie->interrupts))
		Kprintf("[pcie] %s: neither %s nor %s is available: the bus works, without interrupts\n", pcie->hb.hb_Name,
				INTERRUPTNAME, INT_GIC400_NAME);
	brcm_find_lines(pcie, DeviceTreeBase, node);

	pcie->msi_isr.is_Node.ln_Type = NT_INTERRUPT;
	pcie->msi_isr.is_Node.ln_Name = (char *)pcie->hb.hb_Name;
	pcie->msi_isr.is_Data = (APTR)pcie;
	pcie->msi_isr.is_Code = (APTR)brcm_msi_demux_isr;
	if (brcm_line_add_server(pcie, &pcie->msi_line, &pcie->msi_isr) != PCIHB_OK)
	{
		Kprintf("[pcie] %s: no MSI interrupt: pin interrupts only\n", pcie->hb.hb_Name);
		return;
	}
	Kprintf("[pcie] %s: MSI on interrupt %lu of %s\n", pcie->hb.hb_Name, pcie->msi_line.number,
			pcie->interrupts.interruptBase != NULL ? INTERRUPTNAME : INT_GIC400_NAME);

	/* Set the address of the messages and the value of slot 0.  The bridge
	 * compares both with what the devices write. */
	mmio_write32(pcie->hb.hb_MsgAddress[1] | MSI_BAR_CONFIG_LO_ENABLE, brcm_reg(pcie, PCIE_MISC_MSI_BAR_CONFIG_LO));
	mmio_write32(pcie->hb.hb_MsgAddress[0], brcm_reg(pcie, PCIE_MISC_MSI_BAR_CONFIG_HI));
	mmio_write32(PCIE_MISC_MSI_DATA_CONFIG_VAL_32, brcm_reg(pcie, PCIE_MISC_MSI_DATA_CONFIG));
	pcie->hb.hb_MsgSlots = BRCM_MSI_SLOTS;
}

void brcm_irq_close(struct brcm_pcie *pcie)
{
	struct ExecBase *SysBase = pcie->sysBase;

	if (pcie->hb.hb_MsgSlots)
	{
		mmio_write32(0xffffffff, brcm_reg(pcie, PCIE_MSI_INTR2_MASK_SET));
		int_line_rem_server(&pcie->interrupts, &pcie->msi_line, &pcie->msi_isr);
		pcie->hb.hb_MsgSlots = 0;
	}
	int_service_close(SysBase, &pcie->interrupts);
}
