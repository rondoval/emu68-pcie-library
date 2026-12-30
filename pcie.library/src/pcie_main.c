// SPDX-License-Identifier: GPL-2.0-only

#include <exec/memory.h>
#include <exec/resident.h>
#include <exec/tasks.h>
#include <utility/tagitem.h>
#include <pcie_private.h>
#include <pci_host.h>
#include <pci_msg.h>
#include <devtree.h>
#include <strutil.h>
#include <pci.h>
#include <pci_util.h>
#include <pci_bar.h>
#include <pci_probe.h>
#include <pci_io.h>
#include <pci_aer.h>
#include <minlist.h>
#include <errors.h>
#include <timing.h>
#include <debug.h>

LONG __attribute__((used, section(".text.entry"))) doNotExecute(void);
LONG __attribute__((used, section(".text.entry"))) doNotExecute(void)
{
    return -1;
}

extern const UBYTE endOfCode;
static const char libraryName[] = LIBRARY_NAME;
static const char libraryIdString[] = LIBRARY_IDSTRING;
static const APTR initTable[4];
static void pcie_hw_shutdown(struct PCIELibBase *base);

const struct Resident pcieResident __attribute__((used, section(".text.modhdr"))) = {
    RTC_MATCHWORD,
    (struct Resident *)&pcieResident,
    (APTR)&endOfCode,
    RTF_AUTOINIT | RTF_COLDSTART,
    LIBRARY_VERSION,
    NT_LIBRARY,
    LIBRARY_PRIORITY,
    (APTR)&libraryName,
    (APTR)&libraryIdString,
    (APTR)initTable,
};

/* -----------------------------------------------------------------------
 * Internal helpers
 * ----------------------------------------------------------------------- */

/*
 * Allocate and populate one openpci pci_dev from an internal pci_device.
 *
 * base_address[i] is set to the 68k-accessible virtual address of each BAR.
 * A host bridge maps PCI bus addresses through an outbound window to ARM
 * physical addresses, which may lie above 4 GB; Emu68 maps those into the
 * 68k's 32-bit space.  The bridge module states both ends of each window, and
 * pci_bus_to_virt() goes straight from bus address to 68k address.
 *
 * base_size[i] stores the raw openpci sizing mask (~(size - 1) & addr_mask),
 * following the convention in libraries/openpci.h.
 *
 * Returns the allocated pdev on success, NULL on allocation failure.
 */
static struct pci_dev *pcie_make_pdev(struct ExecBase *SysBase, struct pci_device *idev)
{
    struct pci_dev *pdev = AllocMem(sizeof(*pdev), MEMF_CLEAR | MEMF_PUBLIC);
    if (!pdev)
        return NULL;

    /* Convert U-Boot devfn (device<<11 | func<<8) to Linux/openpci (device<<3 | func) */
    pdev->devfn = (UBYTE)((PCI_DEV(idev->devfn) << 3) | PCI_FUNC(idev->devfn));
    pdev->vendor = idev->vendor;
    pdev->device = idev->device;
    pdev->devclass = idev->class;
    pdev->irq = (ULONG)idev->intx.pin_routed;

    for (u32 i = 0; i < idev->bars_num; ++i)
    {
        if (!idev->bars[i].present)
            continue;

        /* bar_response is the raw BAR sizing result with flags included (pci_size_t);
         * clamp to ULONG for the 32-bit openpci base_size[] field. */
        pdev->base_size[i] = (ULONG)idev->bars[i].bar_response;
        pdev->base_address[i] = (ULONG)idev->bars[i].virt_addr;

        if (idev->bars[i].is64)
            ++i;
    }

    pdev->reserved = idev;
    return pdev;
}

/*
 * Append the pci_dev of every device behind @ctrl to the library's list.
 * Returns 0 on success, negative on allocation failure.
 */
static s32 pcie_build_dev_list(struct PCIELibBase *base, struct pci_controller *ctrl, struct pci_dev **tail)
{
    struct ExecBase *SysBase = base->sysBase;
    KprintfT("[pcie] Building device list...\n");
    s32 bus_max = pci_get_bus_max(ctrl);

    for (u32 bus_index = ctrl->bus_number_base; bus_max >= 0 && bus_index <= (u32)bus_max; ++bus_index)
    {
        KprintfT("[pcie] Scanning bus %ld...\n", (ULONG)bus_index);
        struct pci_bus *bus;
        if (pci_get_bus(ctrl, bus_index, &bus) != 0)
            continue;

        for (struct MinNode *node = bus->devices.mlh_Head; node->mln_Succ; node = node->mln_Succ)
        {
            struct pci_device *idev = (struct pci_device *)node;
            Kprintf("[pcie] Found device %04lx:%04lx (bus %ld dev %ld func %ld)\n",
                    (ULONG)idev->vendor, (ULONG)idev->device,
                    (ULONG)bus_index, (ULONG)PCI_DEV(idev->devfn), (ULONG)PCI_FUNC(idev->devfn));

            struct pci_dev *pdev = pcie_make_pdev(SysBase, idev);
            if (!pdev)
            {
                Kprintf("[pcie] %s: out of memory building device list\n", __func__);
                return -1;
            }

            pdev->pred = *tail;
            pdev->next = NULL;
            if (*tail == NULL)
                base->devListHead = pdev;
            else
                (*tail)->next = pdev;
            *tail = pdev;
        }
    }
    return 0;
}

/*
 * Free all pci_dev nodes in the linked list.
 */
static void pcie_free_dev_list(struct PCIELibBase *base)
{
    struct ExecBase *SysBase = base->sysBase;
    struct pci_dev *cur = base->devListHead;
    while (cur != NULL)
    {
        struct pci_dev *next = cur->next;
        FreeMem(cur, sizeof(*cur));
        cur = next;
    }
    base->devListHead = NULL;
}

/*
 * Log and clear the AER errors every device still holds from before this
 * start (pci_aer.h), so that from now on they show this run's errors only.
 */
static void pcie_report_stale_errors(struct PCIELibBase *base)
{
    for (struct pci_dev *pdev = base->devListHead; pdev != NULL; pdev = pdev->next)
        pci_aer_report_stale(pcie_dev_from_openpci(pdev));
}

/* -----------------------------------------------------------------------
 * Controllers: one per host bridge a module attached
 * ----------------------------------------------------------------------- */

/**
 * pcie_ctrl_add_window() - Make the region of an outbound window.
 * @ctrl: the controller; a window its address types cannot hold is left out.
 * @win: the window.
 */
static void pcie_ctrl_add_window(struct pci_controller *ctrl, const struct PCIWindow *win)
{
    const u64 bus = pci_window_u64(win->pw_BusAddr);
    const u64 size = pci_window_u64(win->pw_Size);

    /* pci_addr_t and pci_size_t are narrower than the window's fields */
    if (size == 0 || bus > PCI_ADDR_MAX || size - 1 > PCI_ADDR_MAX - bus)
    {
        Kprintf("[pcie] %s: outbound window at 0x%lx%08lx is beyond the library's address range, ignoring\n", __func__,
                (ULONG)(bus >> 32), (ULONG)bus);
        return;
    }

    if ((win->pw_Flags & ~(PCIWF_IO | PCIWF_PREFETCH)) != 0)
    {
        Kprintf("[pcie] %s: outbound window at 0x%lx%08lx is of an unknown kind (flags 0x%lx), ignoring\n", __func__,
                (ULONG)(bus >> 32), (ULONG)bus, win->pw_Flags);
        return;
    }

    u32 flags = PCI_REGION_MEM;
    if (win->pw_Flags & PCIWF_IO)
        flags = PCI_REGION_IO;
    else if (win->pw_Flags & PCIWF_PREFETCH)
        flags = PCI_REGION_PREFETCH;

    struct pci_region *region = &ctrl->regions[ctrl->region_count++];
    pci_set_region(region, (pci_addr_t)bus, (phys_addr_t)pci_window_u64(win->pw_CPUAddr), (pci_size_t)size, flags);
    region->virt_start = win->pw_Virtual;
}

/**
 * pcie_ctrl_add_ram() - Make the region of a block of RAM, if devices reach all of it.
 * @ctrl: the controller, with its dma_offset set.
 * @start: the block's 68k address.
 * @end: its end, exclusive.
 *
 * Return: TRUE if there is one now; FALSE for a block outside the inbound
 * windows, or one whose bus addresses pci_addr_t does not hold.
 */
static BOOL pcie_ctrl_add_ram(struct pci_controller *ctrl, u32 start, u32 end)
{
    const struct PCIHostBridge *bridge = &ctrl->bridge;
    const bus_addr_t bus = start + ctrl->dma_offset;

    if (bus > PCI_ADDR_MAX || end - start - 1u > PCI_ADDR_MAX - bus)
        return FALSE;

    for (u32 i = 0; i < bridge->hb_InboundCount; i++)
    {
        const struct PCIWindow *win = &bridge->hb_Inbound[i];
        const u32 first = (u32)win->pw_Virtual;

        if (start < first || end - first > pci_window_u64(win->pw_Size))
            continue;

        struct pci_region *region = &ctrl->regions[ctrl->region_count++];
        pci_set_region(region, (pci_addr_t)bus, pci_window_u64(win->pw_CPUAddr) + (start - first), end - start,
                       PCI_REGION_MEM | PCI_REGION_SYS_MEMORY);
        region->virt_start = (u8 *)start;
        return TRUE;
    }
    return FALSE;
}

/**
 * pcie_ctrl_build_regions() - Build ctrl->regions and ctrl->dma_offset from the bridge's description.
 * @ctrl: the controller.
 *
 * There is one region per outbound window, then one per block of Fast RAM that
 * an inbound window covers.  The second kind is what LogicToPhysic()
 * translates DMA buffers with, so RAM a device cannot reach (Zorro or
 * accelerator memory) is left out.
 *
 * Return: 0; -EINVAL for a bridge without an inbound window, behind which no
 * device could work, or -ENOMEM.
 */
static s32 pcie_ctrl_build_regions(struct pci_controller *ctrl)
{
    struct ExecBase *SysBase = ctrl->sysBase;
    const struct PCIHostBridge *bridge = &ctrl->bridge;

    if (bridge->hb_InboundCount == 0)
        return -EINVAL;
    ctrl->dma_offset = pci_window_u64(bridge->hb_Inbound->pw_BusAddr) - (u32)bridge->hb_Inbound->pw_Virtual;
    Kprintf("[pcie] %s: %s: bus address = 68k address + 0x%lx%08lx\n", __func__, bridge->hb_Name,
            (ULONG)(ctrl->dma_offset >> 32), (ULONG)ctrl->dma_offset);

    ctrl->regions = AllocVec(((ULONG)bridge->hb_OutboundCount + CONFIG_NR_DRAM_BANKS) * sizeof(struct pci_region), MEMF_CLEAR);
    if (!ctrl->regions)
        return -ENOMEM;

    for (u32 i = 0; i < bridge->hb_OutboundCount; i++)
        pcie_ctrl_add_window(ctrl, &bridge->hb_Outbound[i]);

    Forbid();
    u32 banks = 0;
    for (struct MemHeader *mh = (struct MemHeader *)SysBase->MemList.lh_Head;
         mh->mh_Node.ln_Succ != NULL && banks < CONFIG_NR_DRAM_BANKS;
         mh = (struct MemHeader *)mh->mh_Node.ln_Succ)
    {
        u32 start = (u32)mh->mh_Lower, end = (u32)mh->mh_Upper; /* end is exclusive */

        if ((mh->mh_Attributes & MEMF_FAST) != 0 && end > start && pcie_ctrl_add_ram(ctrl, start, end))
            banks++;
    }
    Permit();

    return 0;
}

#define DMA_WINDOW_END_MAX 0xFFFFFFFFu /* the end of a window that reaches 4 GiB */

/**
 * pcie_ctrl_dma_window() - Tell which RAM the devices behind a controller reach.
 * @ctrl: the controller, with its regions built.
 * @window: filled in.
 *
 * Of several inbound windows it is the first, the one dma_offset comes from.
 * What only another one covers is reported as out of reach, which costs a
 * driver a copy and nothing else.
 */
void pcie_ctrl_dma_window(const struct pci_controller *ctrl, struct dt_dma_window *window)
{
    const struct PCIWindow *inbound = ctrl->bridge.hb_Inbound;
    const u32 start = (u32)inbound->pw_Virtual;
    const u64 size = pci_window_u64(inbound->pw_Size);

    window->start = start;
    window->end = size > DMA_WINDOW_END_MAX - start ? DMA_WINDOW_END_MAX : start + (u32)size;
    window->offset = ctrl->dma_offset;
}

/**
 * pcie_limit_dma_pool() - Keep in the library's DMA pool only RAM that every device reaches.
 * @base: the library, with its controllers attached and nothing allocated from the pool.
 *
 * The pool is one for all bridges.  Without any such RAM the DMA memory calls give NULL.
 */
static void pcie_limit_dma_pool(struct PCIELibBase *base)
{
    for (struct MinNode *node = base->controllers.mlh_Head; node->mln_Succ; node = node->mln_Succ)
    {
        struct dt_dma_window window;

        pcie_ctrl_dma_window((struct pci_controller *)node, &window);
        if (!dma_mem_limit(&base->dma_ctx, &window, DMA_BUS_64BIT))
            Kprintf("[pcie] %s: no RAM that all devices reach\n", __func__);
    }
}

/*
 * Detach a controller's bridge and free the controller.  Safe on one that
 * pcie_ctrl_create() only half built.
 */
static void pcie_ctrl_delete(struct pci_controller *ctrl)
{
    struct ExecBase *SysBase = ctrl->sysBase;
    struct Library *PCIHostBridgeBase = ctrl->host;

    pci_msg_release(ctrl);
    HBDetach(ctrl->module_bridge);
    CloseLibrary(ctrl->host);

    /* The root bus, the bus the scan made for each bridge it found, and the
     * devices on them */
    struct pci_bus *bus;
    while ((bus = (struct pci_bus *)RemHeadMinList(&ctrl->buses)) != NULL)
    {
        struct MinNode *dev;
        while ((dev = RemHeadMinList(&bus->devices)) != NULL)
            FreeMem(dev, sizeof(struct pci_device));
        FreeMem(bus, sizeof(*bus));
    }
    if (ctrl->regions)
        FreeVec(ctrl->regions);
    FreeMem(ctrl, sizeof(*ctrl));
}

/*
 * Make the controller of a bridge that @host has just attached as @module_bridge, and
 * enumerate what is behind it.  @bridge is the library's copy of its description,
 * @node the bridge's node in the device tree.
 * Takes over the module and the bridge: on failure the bridge is detached and
 * the module closed.
 */
static struct pci_controller *pcie_ctrl_create(struct PCIELibBase *base, struct Library *host, struct PCIHostBridge *module_bridge,
                                               const struct PCIHostBridge *bridge, u32 first_bus, APTR DeviceTreeBase, APTR node)
{
    struct ExecBase *SysBase = base->sysBase;
    struct pci_controller *ctrl = AllocMem(sizeof(*ctrl), MEMF_CLEAR | MEMF_PUBLIC);
    struct pci_bus *root = AllocMem(sizeof(*root), MEMF_CLEAR | MEMF_PUBLIC);
    if (!ctrl || !root)
    {
        Kprintf("[pcie] %s: out of memory for the controller\n", __func__);
        struct Library *PCIHostBridgeBase = host;
        HBDetach(module_bridge);
        CloseLibrary(host);
        if (ctrl)
            FreeMem(ctrl, sizeof(*ctrl));
        if (root)
            FreeMem(root, sizeof(*root));
        return NULL;
    }

    ctrl->sysBase = SysBase;
    ctrl->clock = base->clock;
    ctrl->host = host;
    ctrl->device_tree = DeviceTreeBase;
    ctrl->module_bridge = module_bridge;
    ctrl->bridge = *bridge;
    pci_msg_choose(ctrl, DeviceTreeBase);
    ctrl->bus_number_base = first_bus;
    ctrl->bus_number_last = first_bus;
    _NewMinList(&ctrl->buses);

    _NewMinList(&root->devices);
    root->controller = ctrl;
    root->tree_node = node;
    root->sysBase = SysBase;
    strlcpy(root->name, (const char *)bridge->hb_Name, sizeof(root->name));
    root->bus_number = first_bus;
    ctrl->root_bus = root;
    AddTailMinList(&ctrl->buses, (struct MinNode *)root);

    s32 res = pcie_ctrl_build_regions(ctrl);
    if (res == 0)
        res = pci_bind_bus_devices(root);
    if (res == 0)
        res = pci_auto_config_devices(root);
    if (res < 0)
    {
        Kprintf("[pcie] %s: %s: enumeration failed (%ld)\n", __func__, bridge->hb_Name, (LONG)res);
        pcie_ctrl_delete(ctrl);
        return NULL;
    }

    pci_host_bus_ready(ctrl);
    Kprintf("[pcie] %s: %s: buses %ld..%ld\n", __func__, bridge->hb_Name, ctrl->bus_number_base, ctrl->bus_number_last);
    return ctrl;
}

/* Room for "<compatible, less its vendor prefix>.hostbridge" */
#define HOSTBRIDGE_NAME_MAX 64
static const char hostbridge_suffix[] = ".hostbridge";

/*
 * The structure the first modules returned ends where hb_Flags begins.  Every
 * later library takes it, so this never changes, and neither does the layout
 * before it or that of a window.
 */
#define HOSTBRIDGE_SIZE_MIN __builtin_offsetof(struct PCIHostBridge, hb_Flags)
#ifndef __INTELLISENSE__
_Static_assert(HOSTBRIDGE_SIZE_MIN == 40, "the layout modules are built with");
_Static_assert(sizeof(struct PCIWindow) == 32, "the layout modules are built with");
#endif

/* The PCIHBF_* flags this library can do what they ask for. */
#define HOSTBRIDGE_FLAGS_KNOWN PCIHBF_KEEP_SETUP

/**
 * pcie_read_bridge() - Copy a module's description of its bridge.
 * @name: the module, for the log.
 * @module_bridge: what its HBAttach() returned; shorter than the type from an older module, longer from a newer one.
 * @bridge: filled in, with 0 in the fields the module does not have.
 *
 * Return: FALSE if this library cannot drive the bridge: the module is older
 * than any it supports, or asks for something it does not know.
 */
static BOOL pcie_read_bridge(const char *name, const struct PCIHostBridge *module_bridge, struct PCIHostBridge *bridge)
{
    const ULONG size = module_bridge->hb_StructSize;
    (void)name; /* only the debug log has it */

    if (size < HOSTBRIDGE_SIZE_MIN)
    {
        Kprintf("[pcie] %s: %s is too old for this library\n", __func__, name);
        return FALSE;
    }
    memset(bridge, 0, sizeof(*bridge));
    memcpy(bridge, module_bridge, size < sizeof(*bridge) ? size : sizeof(*bridge));

    if ((bridge->hb_Flags & ~HOSTBRIDGE_FLAGS_KNOWN) != 0)
    {
        Kprintf("[pcie] %s: %s needs a newer pcie.library (flags 0x%lx)\n", __func__, name, bridge->hb_Flags);
        return FALSE;
    }
    return TRUE;
}

/*
 * Find the module for a device-tree node and let it attach the bridge.
 *
 * "compatible" lists what the node is, most specific first, as
 * "vendor,device" strings.  Each names a module: "brcm,bcm2711-pcie" is
 * bcm2711-pcie.hostbridge, in LIBS: or resident.  The first module that
 * opens and attaches wins; a module returns NULL for a node it does not
 * drive.  Returns what that module's HBAttach() did, and the library's copy of
 * it in @bridge.
 */
static struct PCIHostBridge *pcie_attach_node(struct ExecBase *SysBase, APTR DeviceTreeBase, APTR node, struct Library **hostp,
                                              struct PCIHostBridge *bridge)
{
    const char *compatible;
    for (u32 index = 0; (compatible = (const char *)CDT_GetCompatible(DeviceTreeBase, node, index)) != NULL; index++)
    {
        const char *device = compatible;
        for (const char *c = compatible; *c != '\0'; c++)
            if (*c == ',')
                device = c + 1;

        char name[HOSTBRIDGE_NAME_MAX];
        ULONG room = sizeof(name) - sizeof(hostbridge_suffix) + 1; /* for the device part and its NUL */
        ULONG len = strlcpy(name, device, room);
        if (len < room)
        {
            strlcpy(name + len, hostbridge_suffix, sizeof(name) - len);
            struct Library *PCIHostBridgeBase = OpenLibrary((CONST_STRPTR)name, 0);
            if (PCIHostBridgeBase != NULL)
            {
                struct PCIHostBridge *module_bridge = HBAttach(node);
                if (module_bridge != NULL && pcie_read_bridge(name, module_bridge, bridge))
                {
                    Kprintf("[pcie] %s: %s attached by %s\n", __func__, DT_GetKeyName(node), name);
                    *hostp = PCIHostBridgeBase;
                    return module_bridge;
                }
                if (module_bridge != NULL)
                    HBDetach(module_bridge);
                CloseLibrary(PCIHostBridgeBase);
            }
            else
                KprintfT("[pcie] %s: no %s\n", __func__, name);
        }
    }
    return NULL;
}

/**
 * pcie_attach_tree() - Attach every PCI host bridge below a node that a module takes, depth first.
 * @base: the library; the controllers are added to its list.
 * @DeviceTreeBase: devicetree.resource.
 * @node: the node.
 *
 * A host bridge node has device_type "pci"; so do the PCI-to-PCI bridges the
 * device tree lists below one, which no module is named after.  A bridge whose
 * "status" does not leave it to drivers is passed over with all that is below
 * it: "disabled", or "reserved" for one that Emu68 keeps for itself, as the
 * Pi 5's to the RP1.  The buses below it are part of it.
 */
static void pcie_attach_tree(struct PCIELibBase *base, APTR DeviceTreeBase, APTR node)
{
    struct ExecBase *SysBase = base->sysBase;

    for (APTR child = DT_GetChild(node, NULL); child != NULL; child = DT_GetChild(node, child))
    {
        APTR type = DT_FindProperty(child, (CONST_STRPTR) "device_type");
        if (type != NULL && strcmp(DT_GetPropValue(type), "pci") == 0)
        {
            if (!CDT_IsAvailable(DeviceTreeBase, child))
                continue;

            struct Library *host;
            struct PCIHostBridge bridge;
            struct PCIHostBridge *module_bridge = pcie_attach_node(SysBase, DeviceTreeBase, child, &host, &bridge);
            if (module_bridge != NULL)
            {
                /* Bus numbers run on from the controller before */
                u32 first_bus = _IsMinListEmpty(&base->controllers) ? 0
                    : ((struct pci_controller *)base->controllers.mlh_TailPred)->bus_number_last + 1;
                struct pci_controller *ctrl = pcie_ctrl_create(base, host, module_bridge, &bridge, first_bus, DeviceTreeBase, child);
                if (ctrl != NULL)
                    AddTailMinList(&base->controllers, &ctrl->node);
                continue; /* what is below an attached bridge is its buses */
            }
        }
        pcie_attach_tree(base, DeviceTreeBase, child);
    }
}

/*
 * Attach the machine's host bridges and enumerate their buses.
 * Called from LibOpen under the semaphore when lib_OpenCnt transitions 0→1.
 * Returns 0 when at least one bridge came up.
 */
static s32 pcie_hw_init(struct PCIELibBase *base)
{
    struct ExecBase *SysBase = base->sysBase;

    APTR DeviceTreeBase = OpenResource((CONST_STRPTR) "devicetree.resource");
    if (DeviceTreeBase == NULL)
    {
        Kprintf("[pcie] %s: devicetree.resource unavailable (not running on Emu68)\n", __func__);
        return -1;
    }

    if (!CDT_GetClock(DeviceTreeBase, &base->clock))
    {
        Kprintf("[pcie] %s: no clock in the device tree\n", __func__);
        return -1;
    }

    /* DMA buffers handed to clients must live in Emu68 (Pi-DRAM) RAM the PCIe engine
     * can reach, so the pool is region-restricted; with no device tree there is no
     * reachable region and we refuse to come up. */
    dma_mem_init(&base->dma_ctx, SysBase);
    base->dmaPool = dma_pool_create(&base->dma_ctx);
    if (!base->dmaPool)
    {
        Kprintf("[pcie] %s: no DMA-reachable region for pool\n", __func__);
        return -1;
    }

    APTR root = DT_OpenKey((CONST_STRPTR) "/");
    pcie_attach_tree(base, DeviceTreeBase, root);
    DT_CloseKey(root);

    if (_IsMinListEmpty(&base->controllers))
    {
        Kprintf("[pcie] %s: no PCI host bridge came up; is this machine's .hostbridge module installed?\n", __func__);
        goto err;
    }

    pcie_limit_dma_pool(base);

    struct pci_dev *tail = NULL;
    for (struct MinNode *node = base->controllers.mlh_Head; node->mln_Succ; node = node->mln_Succ)
        if (pcie_build_dev_list(base, (struct pci_controller *)node, &tail) != 0)
            goto err;
    pcie_report_stale_errors(base);

    base->ctrlReady = TRUE;
    KprintfT("[pcie] %s: ready\n", __func__);
    return 0;

err:
    pcie_hw_shutdown(base);
    return -1;
}

/*
 * Tear down every controller and all associated state.
 * Called from LibClose when lib_OpenCnt drops to 0, and by a failed
 * pcie_hw_init().  Must be called with the semaphore held.
 */
static void pcie_hw_shutdown(struct PCIELibBase *base)
{
    struct ExecBase *SysBase = base->sysBase;
    struct MinNode *node;

    pcie_free_dev_list(base);
    while ((node = RemHeadMinList(&base->controllers)) != NULL)
        pcie_ctrl_delete((struct pci_controller *)node);
    if (base->dmaPool)
    {
        dma_pool_delete(base->dmaPool);
        base->dmaPool = NULL;
    }
    base->ctrlReady = FALSE;
    Kprintf("[pcie] %s: shut down\n", __func__);
}

/* -----------------------------------------------------------------------
 * Standard library lifecycle
 * ----------------------------------------------------------------------- */

static ULONG LibExpunge(struct PCIELibBase *base asm("a6"))
{
    struct ExecBase *SysBase = base->sysBase;
    ULONG segList = base->segList;

    if (base->libNode.lib_OpenCnt > 0)
    {
        base->libNode.lib_Flags |= LIBF_DELEXP;
        return 0;
    }

    Forbid();
    Remove((struct Node *)base);
    Permit();

    ULONG size = (ULONG)base->libNode.lib_NegSize + base->libNode.lib_PosSize;
    FreeMem((APTR)((ULONG)base - base->libNode.lib_NegSize), size);

    return segList;
}

static struct Library *LibInit(struct Library *libBase asm("d0"), ULONG seglist asm("a0"), struct ExecBase *SysBase asm("a6"))
{
    struct PCIELibBase *base = (struct PCIELibBase *)libBase;
    base->sysBase = SysBase;

    base->segList = seglist;
    base->libNode.lib_Revision = (UWORD)LIBRARY_REVISION;

    InitSemaphore(&base->semaphore);
    _NewMinList(&base->controllers);
    base->devListHead = NULL;
    base->ctrlReady = FALSE;

    return libBase;
}

static struct PCIELibBase *LibOpen(ULONG version asm("d0"), struct PCIELibBase *base asm("a6"))
{
    struct ExecBase *SysBase = base->sysBase;
    (void)version;

    ObtainSemaphore(&base->semaphore);

    if (!base->ctrlReady)
    {
        if (pcie_hw_init(base) != 0)
        {
            ReleaseSemaphore(&base->semaphore);
            return NULL;
        }
    }

    base->libNode.lib_OpenCnt++;
    base->libNode.lib_Flags &= (UBYTE)~LIBF_DELEXP;

    ReleaseSemaphore(&base->semaphore);
    return base;
}

static ULONG LibClose(struct PCIELibBase *base asm("a6"))
{
    struct ExecBase *SysBase = base->sysBase;
    ObtainSemaphore(&base->semaphore);

    base->libNode.lib_OpenCnt--;

    if (base->libNode.lib_OpenCnt == 0)
        pcie_hw_shutdown(base);

    ReleaseSemaphore(&base->semaphore);

    if (base->libNode.lib_OpenCnt == 0)
    {
        if (base->libNode.lib_Flags & LIBF_DELEXP)
            return LibExpunge(base);
    }

    return 0;
}

static ULONG LibNull(void)
{
    return 0;
}

static UWORD LibPCIBus(struct PCIELibBase *base asm("a6"))
{
    return base->ctrlReady ? EmuPCIeBus : 0;
}

static ULONG LibPrivate(struct PCIELibBase *base asm("a6"))
{
    (void)base;
    return 0;
}

/* -----------------------------------------------------------------------
 * Function table and init table
 * ----------------------------------------------------------------------- */

static const APTR funcTable[] = {
    /* Standard library vectors */
    (APTR)LibOpen,
    (APTR)LibClose,
    (APTR)LibExpunge,
    (APTR)LibNull,
    /* openpci-compatible API — LVO -30 onwards */
    (APTR)LibPCIBus,             /* -30  */
    (APTR)LibPCIInb,             /* -36  */
    (APTR)LibPCIOutb,            /* -42  */
    (APTR)LibPCIInw,             /* -48  */
    (APTR)LibPCIOutw,            /* -54  */
    (APTR)LibPCIInl,             /* -60  */
    (APTR)LibPCIOutl,            /* -66  */
    (APTR)LibPCIToHostCpy,       /* -72  */
    (APTR)LibHostToPCICpy,       /* -78  */
    (APTR)LibPCIToPCICpy,        /* -84  */
    (APTR)LibFindDevice,         /* -90  */
    (APTR)LibFindClass,          /* -96  */
    (APTR)LibFindSlot,           /* -102 */
    (APTR)LibReadConfigByte,     /* -108 */
    (APTR)LibReadConfigWord,     /* -114 */
    (APTR)LibReadConfigLong,     /* -120 */
    (APTR)LibWriteConfigByte,    /* -126 */
    (APTR)LibWriteConfigWord,    /* -132 */
    (APTR)LibWriteConfigLong,    /* -138 */
    (APTR)LibSetMaster,          /* -144 */
    (APTR)LibAddIntServer,       /* -150 */
    (APTR)LibRemIntServer,       /* -156 */
    (APTR)LibAllocDMAMem,        /* -162 */
    (APTR)LibFreeDMAMem,         /* -168 */
    (APTR)LibLogicToPhysic,      /* -174 */
    (APTR)LibPhysicToLogic,      /* -180 */
    (APTR)LibObtainCard,         /* -186 */
    (APTR)LibReleaseCard,        /* -192 */
    (APTR)LibPrivate,            /* -198 */
    (APTR)LibFindBoardA,         /* -204 */
    (APTR)LibGetBoardAttrsA,     /* -210 */
    (APTR)LibSetBoardAttrsA,     /* -216 */
    (APTR)LibAllocDMAForBoard,   /* -222 */
    (APTR)LibReleaseDMAForBoard, /* -228 */
    (APTR)LibAddMemHandler,      /* -234 */
    (APTR)LibRemMemHandler,      /* -240 */
    (APTR)LibObtainPCIRegion,    /* -246 */
    (APTR)LibReleasePCIRegion,   /* -252 */
    /* PCIe extensions */
    (APTR)LibFindCapability,    /* -258 */
    (APTR)LibFindExtCapability, /* -264 */
    (APTR)LibEnableMSI,         /* -270 */
    (APTR)LibDisableMSI,        /* -276 */
    (APTR)LibFLR,               /* -282 */
    /* Extended config-space access (ULONG reg, supports offsets >= 0x100) */
    (APTR)LibReadExtConfigByte,  /* -288 */
    (APTR)LibReadExtConfigWord,  /* -294 */
    (APTR)LibReadExtConfigLong,  /* -300 */
    (APTR)LibWriteExtConfigByte, /* -306 */
    (APTR)LibWriteExtConfigWord, /* -312 */
    (APTR)LibWriteExtConfigLong, /* -318 */
    /* ISR-safe interrupt control */
    (APTR)LibMaskMSI,          /* -324 */
    (APTR)LibUnmaskMSI,        /* -330 */
    (APTR)LibCheckSetINTxMask, /* -336 */
    /* Typed / multi-vector interrupt API */
    (APTR)LibAllocIntVectors,    /* -342 */
    (APTR)LibFreeIntVectors,     /* -348 */
    (APTR)LibAddIntVectorServer, /* -354 */
    (APTR)LibRemIntVectorServer, /* -360 */
    (APTR)LibMaskIntVector,      /* -366 */
    (APTR)LibUnmaskIntVector,    /* -372 */
    (APTR)LibGetIntVectorType,   /* -378 */
    (APTR)-1,
};

static const APTR initTable[4] = {
    (APTR)sizeof(struct PCIELibBase),
    (APTR)funcTable,
    NULL,
    (APTR)LibInit,
};
