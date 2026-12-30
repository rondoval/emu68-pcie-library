/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * Core PCI type definitions and data structures.
 *
 * This header is the shared foundation for the entire pcie library.  It
 * defines the build-time configuration macros (64-bit addresses, DRAM bank
 * count, MSI vector limit), the primitive typedefs (pci_addr_t, phys_addr_t,
 * pci_dev_t), and the main data structures:
 *
 *   struct pci_region     — one address-translation window (I/O, MEM, or prefetch)
 *   struct pci_device_id  — vendor/device/class match record for driver probe tables
 *   struct pci_controller — one host bridge: its regions, message interrupts and buses
 *   struct pci_bus        — one PCI bus segment within a controller
 *   struct pci_device     — one enumerated PCI function
 *
 * All other pcie library headers include this file; do not include it
 * redundantly.
 */

#ifndef __PCI_TYPES_H
#define __PCI_TYPES_H

#include <exec/types.h>
#include <exec/lists.h>
#include <exec/interrupts.h>
#include <types.h>
#include <bits.h>
#include <timing.h>
#include <libraries/pcie.h> /* PCI_IRQ_*: the values of pci_device.active.mode */
#include <libraries/pcihostbridge.h>
#include <libraries/interrupt.h> /* struct InterruptMessage */

#if defined(__INTELLISENSE__)
#define asm(x)
#define __attribute__(x)
#endif

#define CONFIG_PCI_BRIDGE_MEM_ALIGNMENT 0x100000 /* minimum alignment for bridge memory windows (1 MiB) */
#define CONFIG_SYS_PCI_64BIT /* PCI bus addresses have 64 bits (pci_addr_t = u64); disabled: u32 */
#define CONFIG_PHYS_64BIT /* CPU physical addresses are 64-bit (phys_addr_t = u64) */
// #define CONFIG_PCI_MAP_SYSTEM_MEMORY     /* define if Fast RAM has a 1:1 virt-to-phys mapping */
#define CONFIG_NR_DRAM_BANKS 4 /* number of Fast RAM regions exposed to the allocator (Pi4 has 3 + 1 reserved) */
#define MSI_MAX_VECTORS 32	   /* most vectors of one device, which is MSI's limit; also the most message slots used of a bridge */

typedef uint64_t u64;

#ifdef CONFIG_SYS_PCI_64BIT
typedef u64 pci_addr_t;
typedef u64 pci_size_t;
#else
typedef u32 pci_addr_t;
typedef u32 pci_size_t;
#endif
#define PCI_ADDR_MAX ((u64)~(pci_addr_t)0) /* the highest bus address the library handles */

#ifdef CONFIG_PHYS_64BIT
typedef u64 phys_addr_t;
typedef u64 size_t; /* byte-count type for BAR sizes and DMA ranges; TODO verify every callsite handles 64-bit correctly */
#else
typedef u32 phys_addr_t;
typedef u32 size_t;
#endif

/* Device state flags stored in pci_device.flags */
#define DM_FLAG_BOUND BIT(0)	 /* device has been bound to a driver (pci_bind_bus_devices completed) */
#define DM_FLAG_ACTIVATED BIT(1) /* device resources have been activated (BARs assigned, bus mastering enabled) */

/* Access sizes for PCI reads and writes */
enum pci_size_t
{
	PCI_SIZE_8,
	PCI_SIZE_16,
	PCI_SIZE_32,
};

typedef u32 pci_dev_t;

/**
 * struct pci_region - One PCI address-translation window
 *
 * Describes a single contiguous range that maps a span of PCI bus addresses
 * to a corresponding span of CPU physical addresses.  A controller typically
 * has separate regions for I/O, non-prefetchable memory, and prefetchable
 * memory (flagged with PCI_REGION_IO / PCI_REGION_MEM / PCI_REGION_PREFETCH).
 *
 * @bus_start:  First bus address of the window
 * @phys_start: Corresponding CPU physical address
 * @size:       Size of the window in bytes
 * @flags:      PCI_REGION_* flags describing the region type
 * @virt_start: Where the 68k sees @phys_start: the host bridge's mapping for
 *              an outbound window, the address itself for system memory
 * @bus_lower:  Rolling allocation pointer; auto-config advances this as BARs
 *              are assigned.  Reset to bus_start by pciauto_config_init().
 */
struct pci_region
{
	pci_addr_t bus_start;	/* first PCI bus address of this window */
	phys_addr_t phys_start; /* corresponding CPU physical address */
	pci_size_t size;		/* size of the window in bytes */
	u32 flags;				/* PCI_REGION_* type flags (e.g. PCI_REGION_MEM, PCI_REGION_IO, PCI_REGION_PREFETCH) */
	u8 *virt_start;			/* 68k address of phys_start */

	pci_addr_t bus_lower; /* rolling BAR-allocation pointer; advanced by pciauto_config_device(), reset by pciauto_config_init() */
};

/**
 * struct pci_device_id - PCI device match record
 *
 * Used to build probe tables for pci_find_device_id() and friends.  Fields
 * set to PCI_ANY_ID (~0) are treated as wildcards.
 *
 * @vendor:     PCI vendor ID (or PCI_ANY_ID)
 * @device:     PCI device ID (or PCI_ANY_ID)
 * @subvendor:  PCI subsystem vendor ID (or PCI_ANY_ID)
 * @subdevice:  PCI subsystem device ID (or PCI_ANY_ID)
 * @class:      Class/subclass/prog-if triplet
 * @class_mask: Bits of @class to compare (0xffffff to match all three bytes)
 */
struct pci_device_id
{
	u16 vendor, device;		  /* Vendor and device ID or PCI_ANY_ID */
	u16 subvendor, subdevice; /* Subsystem ID's or PCI_ANY_ID */
	u32 class, class_mask;	  /* (class,subclass,prog-if) triplet */
};

/**
 * struct pci_controller - one host bridge, as pcie.library sees it
 *
 * The bridge itself is driven by a host bridge module (libraries/
 * pcihostbridge.h): @host is that module's library base, @module_bridge
 * what its HBAttach() returned, for the calls into the module, and @bridge the
 * library's copy of it.  Everything else here is PCI: the address regions
 * devices are placed in, the buses found behind the bridge, and what receives
 * the devices' message interrupts (pci_msg.h).
 */
struct pci_controller
{
	struct MinNode node;		 /* linkage in the library's list of controllers */
	struct ExecBase *sysBase;	 /* the library's */
	struct clock clock;			 /* the library's: what every wait reads (timing.h) */
	struct Library *host;		 /* the host bridge module, open from attach to detach */
	APTR device_tree;			 /* devicetree.resource */
	struct PCIHostBridge *module_bridge; /* the module's own structure, only to pass to its calls; an older module's may be shorter than the type */
	struct PCIHostBridge bridge; /* the library's copy, the one to read: complete, with 0 in the fields the module does not have */

	u32 region_count;			/* number of entries in the regions array */
	struct pci_region *regions; /* the bridge's outbound windows, then the system memory its inbound windows cover */
	bus_addr_t dma_offset;		/* what a device adds to a 68k address to reach that memory; may wrap */

	struct pci_region *pci_io;		 /* pointer into regions[] for the I/O window (or NULL) */
	struct pci_region *pci_mem;		 /* pointer into regions[] for the non-prefetchable memory window (or NULL) */
	struct pci_region *pci_prefetch; /* pointer into regions[] for the prefetchable memory window (or NULL) */

	u32 bus_number_base; /* bus number of the root bus; non-zero when multiple controllers share the bus-number space */
	u32 bus_number_last; /* highest bus number assigned so far during enumeration */

	/* Message interrupts, private to pci_msg.c except for msg_receiver */
	struct Library *interrupt_base; /* interrupt.library if bridge.hb_MsgBlock receives the messages; NULL if the bridge does */
	const char *msg_receiver;		/* name of what receives them, for display: the block's device-tree node or the bridge */
	u32 slot_count;					/* number of the bridge's message slots that are used: hb_MsgSlots, at most MSI_MAX_VECTORS */
	u32 slots_used;					/* bitmap of the allocated slots; bit n is slot n */

	struct pci_bus *root_bus; /* the bridge's own bus, first in buses */
	struct MinList buses;	  /* doubly-linked list of all pci_bus structs reachable from this controller */
};

/**
 * struct pci_bus - One PCI bus segment
 *
 * Represents a single bus number within a controller — either the root bus
 * (parent == NULL, pci_bridge == NULL) or a secondary bus behind a PCI-to-PCI
 * bridge.  All devices directly on this bus are listed in @devices.
 */
struct pci_bus
{
	struct MinNode node;			   /* linkage in pci_controller.buses */
	struct pci_controller *controller; /* controller this bus belongs to */
	struct ExecBase *sysBase;			   /* controller->sysBase, copied at creation */
	struct pci_bus *parent;			   /* parent bus, or NULL for the root bus */
	struct pci_device *pci_bridge;	   /* bridge device on the parent bus that created this bus, or NULL for root */
	APTR tree_node;					   /* device-tree node of the bridge to this bus, below which the devices on it can be,
										  or NULL; only for buses the firmware has set up (pci_tree.h) */

	char name[30]; /* human-readable name for diagnostic output (e.g. "PCI Bus 0") */

	u32 bus_number;			 /* PCI bus number assigned to this segment */
	u32 bus_number_last_sub; /* highest bus number in the subtree rooted at this bus */

	struct MinList devices; /* doubly-linked list of pci_device structs directly on this bus */
};

#define PCI_BARS_MAX 6 /* base address registers of a function */

/**
 * struct pci_bar_info - Cached BAR assignment from auto-configuration
 *
 * Populated by pciauto_setup_device() for every BAR that is successfully
 * assigned a bus address.  Slots that are absent, failed allocation, or are
 * the upper 32-bit half of a 64-bit pair are left zeroed (present == FALSE).
 *
 * A BAR above 4 GiB on the bus is held with its whole address; the 68k reaches
 * it at virt_addr.
 */
struct pci_bar_info
{
	BOOL present;			 /* TRUE if this slot holds a successfully assigned BAR */
	u8 type;				 /* PCI_REGION_MEM (0) or PCI_REGION_IO (1) */
	BOOL is64;				 /* TRUE for the low slot of a 64-bit MEM BAR;
								slot+1 is consumed and stays not-present */
	pci_addr_t bus_addr;	 /* assigned PCIe bus address */
	pci_size_t size;		 /* BAR size in bytes */
	pci_size_t bar_response; /* raw BAR sizing response (all-1s write-back) including flag bits;
								for 64-bit MEM BARs this is the full bar64 value; */
	void *virt_addr;		 /* 68k address; NULL for I/O BARs (PCI I/O is not mapped) */
};

/**
 * struct pci_device - One enumerated PCI function
 *
 * Created during bus scanning for every function that responds to a config
 * read.  Holds the identity fields (vendor/device/class), the MSI capability
 * state, and the INTx routing result.  Linked into pci_bus.devices.
 */
struct pci_device
{
	struct MinNode node; /* linkage in pci_bus.devices */
	struct pci_bus *bus; /* bus this device lives on */

	char name[30]; /* human-readable name for diagnostic output (e.g. "00:00.0") */
	u32 flags;	   /* DM_FLAG_* state bits */

	pci_dev_t bdf; /* packed bus/device/function — use PCI_BUS/PCI_DEV/PCI_FUNC to unpack */
	u32 devfn;	   /* raw devfn encoding: bits [7:3] = device, bits [2:0] = function */

	u16 vendor;		   /* PCI vendor ID read from config space (offset 0x00) */
	u16 device;		   /* PCI device ID read from config space (offset 0x02) */
	u32 class;		   /* 24-bit class/subclass/prog-if read from config space (offset 0x09) */
	u8 revision;	   /* revision ID read from config space (offset 0x08); cached at probe time */
	u16 subsys_vendor; /* subsystem vendor ID (offset 0x2C); cached at probe time */
	u16 subsys_id;	   /* subsystem device ID (offset 0x2E); cached at probe time */

	/* MSI capability, located and decoded at probe (pci_msi_init) */
	struct device_msi
	{
		u32 cap_offset;	  /* byte offset of the MSI capability in config space, or 0 if no MSI */
		u32 mask;		  /* shadow copy of the MSI mask register (kept in sync with hardware) */
		BOOL addr64;	  /* device supports a 64-bit MSI address (PCI_MSI_FLAGS_64BIT) */
		BOOL maskable;	  /* device has a per-vector mask register (PCI_MSI_FLAGS_MASKBIT) */
		u8 log2_max_vecs; /* log2 of the max vectors the device can use (PCI_MSI_FLAGS_QMASK) */
		u16 mask_offset;  /* config offset of PCI_MSI_MASK_32/64 (meaningful only if maskable) */
	} msi;

	/* MSI-X capability, located and its table resolved at probe (pci_msix_init) */
	struct device_msix
	{
		u32 cap_offset;	  /* byte offset of the MSI-X capability in config space, or 0 if none */
		u16 table_size;	  /* number of table entries (Table Size field + 1) */
		void *table_virt; /* CPU-virtual base of the table; NULL = table unreachable, MSI-X unusable */
	} msix;

	/* INTx routing, filled by pci_assign_irq() */
	struct device_intx
	{
		u8 pin;			 /* raw PCI_INTERRUPT_PIN (1=INTA..4=INTD, 0 = no INTx) */
		u8 pin_routed;	 /* pin after bridge swizzle; written back to PCI_INTERRUPT_LINE */
		u32 source;		 /* the bridge's interrupt source for the routed pin, PCIHB_INT_PIN(); 0 = no INTx */
		BOOL prefer_msi; /* legacy EnableMSI() hint: prefer MSI over INTx (never MSI-X) */
	} intx;

	/* Active interrupt allocation — the single source of truth for what is live. */
	struct irq_alloc
	{
		u32 mode;					/* PCI_IRQ_INTX, PCI_IRQ_MSI or PCI_IRQ_MSIX; 0 when idle */
		u16 nvec;					/* number of vectors allocated */
		struct InterruptMessage messages[MSI_MAX_VECTORS]; /* the message of each vector (MSI and MSI-X only), from pci_msg.h */
		struct Interrupt *servers[MSI_MAX_VECTORS]; /* the server attached to each vector, NULL if none (INTx: vector 0) */
	} active;

	u8 header_type;				 /* PCI header type [6:0] (multifunction bit cleared):
									PCI_HEADER_TYPE_NORMAL / BRIDGE / CARDBUS */
	u8 bars_num;				 /* number of BAR slots for this header type (6 / 2 / 0) */
	struct pci_bar_info bars[PCI_BARS_MAX]; /* BAR assignments cached by pciauto_setup_device();
									indexed by physical slot 0–5 */
};

#endif