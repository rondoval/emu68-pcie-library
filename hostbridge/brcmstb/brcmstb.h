/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * Broadcom STB PCIe host bridge: the code the BCM2711 (Pi 4, CM4) and BCM2712
 * (Pi 5) modules share.
 *
 * The two bridges are one design in two generations.  What differs is
 * collected in a struct brcm_pcie_cfg: a few register offsets and values, and
 * functions for the steps that are done differently.  Each module has one,
 * brcm_pcie_soc, which its SoC file defines.  The module's own brcm_soc.h
 * defines the state only that SoC needs.  These sources are therefore compiled
 * once for each module:
 *
 *   brcmstb.c          the bring-up, in the order of Linux's
 *                      drivers/pci/controller/pcie-brcmstb.c, and the shutdown
 *   brcmstb_windows.c  reads the address windows from the device tree
 *   brcmstb_irq.c      the bridge's interrupts
 *   brcmstb_lib.c      the library of the module (libraries/pcihostbridge.h)
 */

#ifndef _BRCMSTB_H
#define _BRCMSTB_H

#include <exec/types.h>
#include <exec/interrupts.h>
#include <libraries/pcihostbridge.h>
#include <types.h>
#include <timing.h>
#include <devtree.h>
#include <intline.h>
#include <brcmstb_regs.h>
#include <brcm_soc.h> /* struct brcm_soc: the SoC file's own state, from the module's directory */

struct brcm_pcie;

#define BRCM_INTX_PINS 4 /* INTA..INTD */

/* brcm_pcie_cfg.quirks */
#define BRCM_QUIRK_NO_SSC BIT(0)		  /* the PHY cannot do spread-spectrum clocking */
#define BRCM_QUIRK_EMPTY_SLOT_OK BIT(1)	  /* the port is a slot: no link is not a failure */
#define BRCM_QUIRK_KEEP_BRIDGE BIT(2)	  /* never leave the bridge in reset: other hardware lives in its register file */
#define BRCM_QUIRK_NO_SCB_SIZE BIT(3)	  /* MISC_CTRL has no memory-controller size to set */
#define BRCM_QUIRK_L23_ON_DETACH BIT(4)	  /* tell the device before its power-off (PME_Turn_Off) */
#define BRCM_QUIRK_PERST_IN_BRIDGE BIT(5)  /* the PERST# bit is a register of the bridge: no access while it is in reset */

/**
 * struct brcm_pcie_cfg - what one SoC's bridge does its own way
 * @hard_debug:   Offset of the HARD_DEBUG register
 * @max_burst:    MISC_CTRL_MAX_BURST_SIZE field value, BURST_SIZE_*
 * @quirks:       BRCM_QUIRK_*
 * @describe:     Read the bridge's device-tree node into @pcie: reg_base,
 *                gen, ssc, the windows.  Negative when the node is not one
 *                this module drives.
 * @power_on:     Optional.  What must happen before the bridge can be reset.
 * @bridge_reset: Hold the bridge logic in reset (TRUE) or release it.
 * @perst:        Assert (TRUE) or release PERST#, the reset line to the device.
 * @post_setup:   Optional.  After the windows are programmed, before the link
 *                is started.  Negative aborts the bring-up.
 * @link_up:      Optional.  The link has just come up.
 * @slot_power_cycle: Optional.  The link did not come up: switch the slot's
 *                power off and on, PERST# being asserted.  TRUE if it did,
 *                and the link is then started once more.
 * @no_link:      Optional.  The link did not come up; for diagnostics.
 * @bus_ready:    Optional.  pcie.library has enumerated the bus.
 */
struct brcm_pcie_cfg
{
	u32 hard_debug;
	u32 max_burst;
	u32 quirks;
	s32 (*describe)(struct brcm_pcie *pcie, APTR DeviceTreeBase, APTR node);
	s32 (*power_on)(struct brcm_pcie *pcie);
	void (*bridge_reset)(struct brcm_pcie *pcie, BOOL assert);
	void (*perst)(struct brcm_pcie *pcie, BOOL assert);
	s32 (*post_setup)(struct brcm_pcie *pcie);
	void (*link_up)(struct brcm_pcie *pcie);
	BOOL (*slot_power_cycle)(struct brcm_pcie *pcie);
	void (*no_link)(struct brcm_pcie *pcie);
	void (*bus_ready)(struct brcm_pcie *pcie);
};

/* The one cfg of the module this file is linked into */
extern const struct brcm_pcie_cfg brcm_pcie_soc;

/**
 * struct brcm_pcie - one attached bridge
 *
 * @hb is what pcie.library holds, and comes first so that the handle is this
 * structure.  The part up to the windows is filled by cfg->describe().
 */
struct brcm_pcie
{
	struct PCIHostBridge hb;
	struct ExecBase *sysBase;
	struct clock clock; /* timing.h: what every wait here reads */

	/* From the device tree */
	u8 *reg_base;	   /* the bridge's registers, as the 68k reaches them */
	u32 gen;		   /* fastest link generation to negotiate, 0 = the bridge's default */
	BOOL ssc;		   /* use spread-spectrum clocking */
	struct PCIWindow outbound[BRCM_NUM_PCIE_OUT_WINS]; /* hb.hb_Outbound */
	struct PCIWindow inbound; /* the one inbound window this stack uses, as the bridge is programmed */
	struct PCIWindow reach;	  /* the 68k's RAM in it, where brcm_pcie_set_inbound() made hb.hb_Inbound point here */
	struct PCIWindow message; /* the window to the block that receives messages; valid while hb.hb_MsgBlock is set */
	struct brcm_soc soc; /* the SoC file's own */

	/* Running state */
	u32 hw_rev;					/* PCIE_MISC_REVISION */
	struct int_service interrupts; /* the interrupt library in use, interrupt.library or gic400.library (intline.h) */
	/* The bridge has one interrupt line for all its message slots, and a status
	 * register that tells which slots are set.  Messages that hb.hb_MsgBlock
	 * receives do not use it: each of those has a line of its own, which
	 * pcie.library keeps with the device.  Number INT_LINE_NONE if there is none. */
	struct int_line msi_line;
	struct int_line pin_line[BRCM_INTX_PINS]; /* the lines of INTA..INTD; number INT_LINE_NONE if not wired */
	struct Interrupt msi_isr;	/* the server on msi_line, which calls the servers of the slots */
	struct Interrupt *servers[BRCM_MSI_SLOTS]; /* server of each bound MSI slot */
};

/* A window's 64-bit fields (struct PCIWindow keeps two ULONGs, high first) */
static inline u64 brcm_window_u64(const ULONG *pair)
{
	return ((u64)pair[0] << 32) | pair[1];
}

static inline void brcm_window_set_u64(ULONG *pair, u64 value)
{
	pair[0] = (ULONG)(value >> 32);
	pair[1] = (ULONG)value;
}

/** brcm_window_set() - set the addresses and the size of a window; pw_Flags and pw_Virtual stay as they are */
static inline void brcm_window_set(struct PCIWindow *window, u64 bus, u64 cpu, u64 size)
{
	brcm_window_set_u64(window->pw_BusAddr, bus);
	brcm_window_set_u64(window->pw_CPUAddr, cpu);
	brcm_window_set_u64(window->pw_Size, size);
}

/* ---- brcmstb.c: bring-up, shutdown, configuration access ---- */

/**
 * brcm_pcie_attach() - bring up the bridge a device-tree node describes
 * Return: the bridge, or NULL (not this module's node, or it did not come up).
 */
struct brcm_pcie *brcm_pcie_attach(struct ExecBase *SysBase, APTR node);

/** brcm_pcie_detach() - power the port down and free the bridge */
void brcm_pcie_detach(struct brcm_pcie *pcie);

/**
 * brcm_pcie_encode_ibar_size() - encode the size of an inbound window for its CONFIG_LO register
 * @size: The size in bytes, a power of two from 4 KiB to 64 GiB
 * Return: the value of the SIZE field; 0, which disables the window, for any other size.
 */
u32 brcm_pcie_encode_ibar_size(u64 size);

/**
 * brcm_pcie_map_config() - configuration space of a function
 * @bus:   0 = the root port itself, 1.. = behind it
 * @devfn: device << 3 | function
 * Return: its 4 KiB, or NULL when unreachable; valid until the next call.
 */
APTR brcm_pcie_map_config(struct brcm_pcie *pcie, ULONG bus, ULONG devfn);

/* ---- brcmstb_windows.c: the windows, from the device tree ---- */

struct dt_pci_range; /* pci_dt.h: a record of "ranges" or "dma-ranges" */

/**
 * brcm_translate_fn - find the 68k address of an outbound window
 * @DeviceTreeBase: devicetree.resource
 * @node:           The bridge's node
 * @range:          The window's record of "ranges"
 *
 * Return: the address; NULL when the 68k does not reach the window.
 */
typedef u8 *(*brcm_translate_fn)(APTR DeviceTreeBase, APTR node, const struct dt_pci_range *range);

/**
 * brcm_pcie_set_inbound() - take the inbound window from a tree with "guest-ranges"
 * @pcie:           The bridge; its inbound window, and what pcie.library is told of it, are set
 * @DeviceTreeBase: devicetree.resource
 * @node:           The bridge's node
 * @dma:            The first record of "dma-ranges"
 *
 * One byte of RAM has three addresses here:
 *
 *   68k address  what a driver has in hand
 *   CPU address  what the bridge puts on the bus it hangs on (/scb on a CM4,
 *                /axi on a Pi 5); the "dma-ranges" of that bus and those above
 *                lead there from the 68k address
 *   PCI address  what a device behind the bridge uses; @dma, the bridge's own
 *                record, leads there from the CPU address
 *
 * On a CM4 and a Pi 5 the three are equal.  The code does not count on it.
 *
 * Two windows come out.  pcie->inbound is what the bridge is programmed with:
 * the record as it is, 0 to 2 GiB on both.  It is larger than the RAM, as its
 * size has to be a power of two.  pcie->reach is the part of it that is the
 * 68k's RAM, for example 0x01000000 to 0x79800000.  That is what pcie.library
 * gets, to tell which buffers a device reaches.
 *
 * Return: 0, or -EINVAL when the bridge cannot make the window or no RAM is
 * reached through it.
 */
s32 brcm_pcie_set_inbound(struct brcm_pcie *pcie, APTR DeviceTreeBase, APTR node, const struct dt_pci_range *dma);

/**
 * brcm_pcie_set_inbound_legacy() - choose the inbound window where the tree states the firmware's
 * @pcie: The bridge; its inbound window is set
 * @dma:  The first record of "dma-ranges"
 *
 * For a tree without "guest-ranges".  The record says two things: which CPU memory a
 * device may reach, and at which PCI address the firmware would have it appear.
 * Only the first is taken from it.
 *
 * Where the window sits in PCI space is the host's choice: RC_BAR2 takes a base
 * address, and the memory behind it starts at CPU address 0 either way.  The
 * firmware chooses a base above 4 GiB (0x4_0000_0000 on a CM4, 0x10_0000_0000 on a
 * Pi 5), which would make every DMA address one of 64 bits.  Drivers from before
 * PRM_DMAOffset hand a device the 68k address unchanged, so the window is placed at
 * base 0 instead: same memory, bus address == CPU address, which on these Emu68
 * builds is the 68k address.
 *
 * The window also stops at 2 GiB.  Emu68 gives the 68k side no RAM beyond that, and
 * it keeps the window below the outbound window and the MSI target, which share the
 * 32-bit PCI space with it.
 *
 * Return: 0, or -EINVAL when the record leaves no window.
 */
s32 brcm_pcie_set_inbound_legacy(struct brcm_pcie *pcie, const struct dt_pci_range *dma);

/**
 * brcm_pcie_describe_message_window() - find the interrupt controller that can receive the bridge's messages
 * @pcie:           The bridge; its hb.hb_MsgBlock and hb.hb_MsgWindow are set if there is one
 * @DeviceTreeBase: devicetree.resource
 * @node:           The bridge's node
 *
 * The "msi-parent" property of @node refers to the node of what receives the
 * devices' message interrupts.  If that is not the bridge itself, the bridge
 * has to forward the devices' writes to that block.  The inbound window for
 * this is a record of "dma-ranges", in addition to the one for the RAM.  Its
 * CPU address is the block's first "reg" address, which is how the record is
 * recognised.
 *
 * Without such a record, or if the bridge cannot be programmed with it, both
 * fields stay NULL and the bridge's own message slots are used.
 */
void brcm_pcie_describe_message_window(struct brcm_pcie *pcie, APTR DeviceTreeBase, APTR node);

/** brcm_pcie_translate() - the brcm_translate_fn for a tree with "guest-ranges": the buses above the bridge lead there */
u8 *brcm_pcie_translate(APTR DeviceTreeBase, APTR node, const struct dt_pci_range *range);

/**
 * brcm_pcie_describe_outbound() - read the outbound windows: each memory record of "ranges"
 * @pcie:           The bridge; its outbound windows are set
 * @DeviceTreeBase: devicetree.resource
 * @node:           The bridge's node
 * @translate:      How the module finds a window's 68k address
 *
 * A window the 68k does not reach is left out.
 *
 * Return: 0, or -EINVAL when there is none it reaches.
 */
s32 brcm_pcie_describe_outbound(struct brcm_pcie *pcie, APTR DeviceTreeBase, APTR node, brcm_translate_fn translate);

/* ---- brcmstb.c, continued: the link and its PHY ---- */

/** brcm_pcie_link_up() - whether the link to the device is up */
BOOL brcm_pcie_link_up(const struct brcm_pcie *pcie);

/**
 * brcm_pcie_mdio_read() / brcm_pcie_mdio_write() - a register of the PHY
 * Return: 0, or -ETIMEDOUT when the PHY did not answer.
 */
s32 brcm_pcie_mdio_read(struct brcm_pcie *pcie, u32 port, u32 regad, u32 *val);
s32 brcm_pcie_mdio_write(struct brcm_pcie *pcie, u32 port, u32 regad, u16 wrdata);

/* ---- brcmstb_irq.c: the interrupt lines, the MSI demux ---- */

/**
 * brcm_irq_open() - find the bridge's interrupt lines and enable its message slots
 * @pcie:           The bridge
 * @DeviceTreeBase: devicetree.resource
 * @node:           The bridge's node
 *
 * Opens the library that manages interrupts (intline.h): interrupt.library, or
 * gic400.library on an Emu68 that does not have it.
 *
 * On success hb.hb_MsgSlots is set.  Failures are not reported to the caller,
 * because the bridge works without interrupts: if the MSI line is missing,
 * only the pins can be used, and without a library there are no interrupts at
 * all and drivers have to poll.
 */
void brcm_irq_open(struct brcm_pcie *pcie, APTR DeviceTreeBase, APTR node);

/** brcm_irq_close() - disable the message slots and close the interrupt library */
void brcm_irq_close(struct brcm_pcie *pcie);

/* HBAddIntServer(), HBRemIntServer(), HBSetIntMask() */
LONG brcm_irq_add_server(struct brcm_pcie *pcie, ULONG source, struct Interrupt *isr);
void brcm_irq_rem_server(struct brcm_pcie *pcie, ULONG source, struct Interrupt *isr);
void brcm_irq_set_mask(struct brcm_pcie *pcie, ULONG source, BOOL masked);

#endif /* _BRCMSTB_H */
