// SPDX-License-Identifier: GPL-2.0-only
/*
 * Broadcom STB PCIe controller driver
 *
 * Copyright (C) 2020 Samsung Electronics Co., Ltd.
 *
 * Based on upstream Linux kernel driver:
 * drivers/pci/controller/pcie-brcmstb.c
 * Copyright (C) 2009 - 2017 Broadcom
 *
 * Based driver by Nicolas Saenz Julienne
 * Copyright (C) 2020 Nicolas Saenz Julienne <nsaenzjulienne@suse.de>
 */

#ifdef __INTELLISENSE__
#include <clib/exec_protos.h>
#else
#define __NOLIBBASE__
#define EXEC_BASE_NAME SysBase /* a local in every function, from its context's sysBase */
#include <proto/exec.h>
#endif

#include <pcie_brcmstb.h>
#include <bcm2711.h>
#include <pci.h>
#include <debug.h>
#include <pci_util.h>
#include <byteorder.h>
#include <devtree.h>
#include <errors.h>
#include <iomem.h>
#include <timing.h>

/* PCIe parameters */
#define BRCM_NUM_PCIE_OUT_WINS 4

/* MDIO registers */
#define MDIO_PORT0 0x0
#define MDIO_DATA_MASK 0x7fffffff
#define MDIO_DATA_SHIFT 0
#define MDIO_PORT_MASK 0xf0000
#define MDIO_PORT_SHIFT 16
#define MDIO_REGAD_MASK 0xffff
#define MDIO_REGAD_SHIFT 0
#define MDIO_CMD_MASK 0xfff00000
#define MDIO_CMD_SHIFT 20
#define MDIO_CMD_READ 0x1
#define MDIO_CMD_WRITE 0x0
#define MDIO_DATA_DONE_MASK 0x80000000
#define SSC_REGS_ADDR 0x1100
#define SET_ADDR_OFFSET 0x1f
#define SSC_CNTL_OFFSET 0x2
#define SSC_CNTL_OVRD_EN_MASK 0x8000
#define SSC_CNTL_OVRD_VAL_MASK 0x4000
#define SSC_STATUS_OFFSET 0x1
#define SSC_STATUS_SSC_MASK 0x400
#define SSC_STATUS_SSC_SHIFT 10
#define SSC_STATUS_PLL_LOCK_MASK 0x800
#define SSC_STATUS_PLL_LOCK_SHIFT 11

/* MSI target addresses */
#define BRCM_MSI_TARGET_ADDR_LT_4GB 0x0fffffffcULL
#define BRCM_MSI_TARGET_ADDR_GT_4GB 0xffffffffcULL

/**
 * brcm_pcie_encode_ibar_size() - Encode the inbound "BAR" region size
 * @size: The inbound region size
 *
 * This function converts size of the inbound "BAR" region to the non-linear
 * values of the PCIE_MISC_RC_BAR[123]_CONFIG_LO register SIZE field.
 *
 * Return: The encoded inbound region size
 */
static u32 brcm_pcie_encode_ibar_size(u64 size)
{
	u32 log2_in = log2_floor_u64(size);

	if (log2_in >= 12 && log2_in <= 15)
		/* Covers 4KB to 32KB (inclusive) */
		return (u32)((log2_in - 12U) + 0x1cU);
	else if (log2_in >= 16 && log2_in <= 37)
		/* Covers 64KB to 32GB, (inclusive) */
		return (u32)(log2_in - 15U);

	/* Something is awry so disable */
	return 0;
}

/**
 * brcm_pcie_rc_mode() - Check if PCIe controller is in RC mode
 * @pcie: Pointer to the PCIe controller state
 *
 * The controller is capable of serving in both RC and EP roles.
 *
 * Return: true for RC mode, false for EP mode.
 */
static BOOL brcm_pcie_rc_mode(struct pci_controller *pcie)
{
	u32 val = mmio_read32(pcie->base + PCIE_MISC_PCIE_STATUS);
	KprintfT("[pcie] %s: PCIe status: 0x%lx\n", __func__, val);

	return (val & STATUS_PCIE_PORT_MASK) >> STATUS_PCIE_PORT_SHIFT;
}

/**
 * brcm_pcie_link_up() - Check whether the PCIe link is up
 * @pcie: Pointer to the PCIe controller state
 *
 * Return: true if the link is up, false otherwise.
 */
static BOOL brcm_pcie_link_up(const struct pci_controller *pcie)
{
	u32 val, dla, plu;

	val = mmio_read32(pcie->base + PCIE_MISC_PCIE_STATUS);
	dla = (val & STATUS_PCIE_DL_ACTIVE_MASK) >> STATUS_PCIE_DL_ACTIVE_SHIFT;
	plu = (val & STATUS_PCIE_PHYLINKUP_MASK) >> STATUS_PCIE_PHYLINKUP_SHIFT;
	KprintfT("[pcie] %s: PCIe link %s\n", __func__, (dla && plu) ? "up" : "down");

	return dla && plu;
}

static s32 brcm_pcie_config_address(const struct pci_controller *pcie, pci_dev_t bdf, u32 offset, void **paddress)
{

	u32 pci_bus = PCI_BUS(bdf), pci_dev = PCI_DEV(bdf), pci_func = PCI_FUNC(bdf), idx;

	KprintfT("[pcie] %s: bus %ld dev %ld func %ld offset 0x%lx\n",
			 __func__, pci_bus, pci_dev, pci_func, offset);
	/*
	 * Busses 0 (host PCIe bridge) and 1 (its immediate child)
	 * are limited to a single device each
	 */
	if (pci_bus < 2 && pci_dev > 0)
		return -EINVAL;

	/* Accesses to the RC go right to the RC registers */
	if (pci_bus == 0)
	{
		*paddress = pcie->base + offset;
		return 0;
	}

	/* An access to our HW w/o link-up will cause a CPU Abort */
	if (!brcm_pcie_link_up(pcie))
		return -EINVAL;

	/* For devices, write to the config space index register */
	idx = PCIE_ECAM_OFFSET(pci_bus, pci_dev, pci_func, 0);

	mmio_write32(idx, pcie->base + PCIE_EXT_CFG_INDEX);
	*paddress = pcie->base + PCIE_EXT_CFG_DATA + offset;

	return 0;
}

s32 brcm_pcie_read_config(const struct pci_controller *ctrl, pci_dev_t bdf, u32 offset, u32 *valuep, enum pci_size_t size)
{
	if (offset >= 4096)
	{
		*valuep = pci_conv_32_to_size(0, offset, size);
		return -EINVAL;
	}

	void *address;

	if (brcm_pcie_config_address(ctrl, bdf, offset, &address) < 0)
	{
		*valuep = pci_get_ff(size);
		return 0;
	}

	switch (size)
	{
	case PCI_SIZE_8:
		*valuep = (u32)mmio_read8(address);
		return 0;
	case PCI_SIZE_16:
		*valuep = (u32)mmio_read16(address);
		return 0;
	case PCI_SIZE_32:
		*valuep = (u32)mmio_read32(address);
		return 0;
	default:
		return -EINVAL;
	}
}

s32 brcm_pcie_write_config(struct pci_controller *ctrl, pci_dev_t bdf, u32 offset, u32 value, enum pci_size_t size)
{
	if (offset >= 4096)
		return -EINVAL;

	void *address;

	if (brcm_pcie_config_address(ctrl, bdf, offset, &address) < 0)
		return 0;

	switch (size)
	{
	case PCI_SIZE_8:
		mmio_write8((u8)value, address);
		return 0;
	case PCI_SIZE_16:
		mmio_write16((u16)value, address);
		return 0;
	case PCI_SIZE_32:
		mmio_write32((u32)value, address);
		return 0;
	default:
		return -EINVAL;
	}
}

#ifdef DEBUG
static const char *link_speed_to_str(u32 cls)
{
	switch (cls)
	{
	case PCI_EXP_LNKSTA_CLS_2_5GB:
		return "2.5";
	case PCI_EXP_LNKSTA_CLS_5_0GB:
		return "5.0";
	case PCI_EXP_LNKSTA_CLS_8_0GB:
		return "8.0";
	default:
		break;
	}

	return "??";
}
#endif /* DEBUG (link_speed_to_str) */

static u32 brcm_pcie_mdio_form_pkt(u32 port, u32 regad, u32 cmd)
{
	u32 pkt;

	pkt = (port << MDIO_PORT_SHIFT) & MDIO_PORT_MASK;
	pkt |= (regad << MDIO_REGAD_SHIFT) & MDIO_REGAD_MASK;
	pkt |= (cmd << MDIO_CMD_SHIFT) & MDIO_CMD_MASK;

	return pkt;
}

static s32 brcm_pcie_wait_mdio_value(void *addr, u32 mask, u32 expected, u32 timeout_us, u32 *value)
{
	u32 current = mmio_poll_timeout(addr, mask, expected, timeout_us);

	*value = current;
	return ((current & mask) == expected) ? 0 : -ETIMEDOUT;
}

/**
 * brcm_pcie_mdio_read() - Perform a register read on the internal MDIO bus
 * @base: Pointer to the PCIe controller IO registers
 * @port: The MDIO port number
 * @regad: The register address
 * @val: A pointer at which to store the read value
 *
 * Return: 0 on success and register value in @val, negative error value
 *         on failure.
 */
static s32 brcm_pcie_mdio_read(void *base, u32 port, u32 regad, u32 *val)
{
	u32 data, addr;

	addr = brcm_pcie_mdio_form_pkt(port, regad, MDIO_CMD_READ);
	mmio_write32(addr, base + PCIE_RC_DL_MDIO_ADDR);
	mmio_read32(base + PCIE_RC_DL_MDIO_ADDR);

	s32 ret = brcm_pcie_wait_mdio_value(base + PCIE_RC_DL_MDIO_RD_DATA,
										MDIO_DATA_DONE_MASK, MDIO_DATA_DONE_MASK, 100, &data);

	*val = data & MDIO_DATA_MASK;

	return ret;
}

/**
 * brcm_pcie_mdio_write() - Perform a register write on the internal MDIO bus
 * @base: Pointer to the PCIe controller IO registers
 * @port: The MDIO port number
 * @regad: Address of the register
 * @wrdata: The value to write
 *
 * Return: 0 on success, negative error value on failure.
 */
static s32 brcm_pcie_mdio_write(void *base, u32 port, u32 regad, u16 wrdata)
{
	u32 data, addr;

	addr = brcm_pcie_mdio_form_pkt(port, regad, MDIO_CMD_WRITE);
	mmio_write32(addr, base + PCIE_RC_DL_MDIO_ADDR);
	mmio_read32(base + PCIE_RC_DL_MDIO_ADDR);
	mmio_write32(MDIO_DATA_DONE_MASK | wrdata, base + PCIE_RC_DL_MDIO_WR_DATA);

	return brcm_pcie_wait_mdio_value(base + PCIE_RC_DL_MDIO_WR_DATA,
									 MDIO_DATA_DONE_MASK, 0, 100, &data);
}

/**
 * brcm_pcie_set_ssc() - Configure the controller for Spread Spectrum Clocking
 * @base: pointer to the PCIe controller IO registers
 *
 * Return: 0 on success, negative error value on failure.
 */
static s32 brcm_pcie_set_ssc(void *base)
{
	KprintfT("[pcie] %s\n", __func__);
	u32 pll, ssc;
	s32 ret;
	u32 tmp;

	ret = brcm_pcie_mdio_write(base, MDIO_PORT0, SET_ADDR_OFFSET,
							   SSC_REGS_ADDR);
	if (ret < 0)
		return ret;

	ret = brcm_pcie_mdio_read(base, MDIO_PORT0, SSC_CNTL_OFFSET, &tmp);
	if (ret < 0)
		return ret;

	tmp |= (SSC_CNTL_OVRD_EN_MASK | SSC_CNTL_OVRD_VAL_MASK);

	ret = brcm_pcie_mdio_write(base, MDIO_PORT0, SSC_CNTL_OFFSET, (u16)tmp);
	if (ret < 0)
		return ret;

	delay_ms(1);
	ret = brcm_pcie_mdio_read(base, MDIO_PORT0, SSC_STATUS_OFFSET, &tmp);
	if (ret < 0)
		return ret;

	ssc = (tmp & SSC_STATUS_SSC_MASK) >> SSC_STATUS_SSC_SHIFT;
	pll = (tmp & SSC_STATUS_PLL_LOCK_MASK) >> SSC_STATUS_PLL_LOCK_SHIFT;

	return ssc && pll ? 0 : -EIO;
}

/**
 * brcm_pcie_set_gen() - Limits operation to a specific generation (1, 2 or 3)
 * @pcie: pointer to the PCIe controller state
 * @gen: PCIe generation to limit the controller's operation to
 */
static void brcm_pcie_set_gen(struct pci_controller *pcie, u32 gen)
{
	Kprintf("[pcie] %s: gen %ld\n", __func__, gen);
	void *cap_base = pcie->base + BRCM_PCIE_CAP_REGS;

	u16 lnkctl2 = mmio_read16(cap_base + PCI_EXP_LNKCTL2);
	u32 lnkcap = mmio_read32(pcie->base + PCIE_RC_CFG_PRIV1_LINK_CAPABILITY);

	lnkcap = (lnkcap & ~(u32)PCI_EXP_LNKCAP_SLS) | gen;
	mmio_write32(lnkcap, pcie->base + PCIE_RC_CFG_PRIV1_LINK_CAPABILITY);

	lnkctl2 = (u16)((lnkctl2 & ~0x0fU) | gen);
	mmio_write16(lnkctl2, cap_base + PCI_EXP_LNKCTL2);
}

static void brcm_pcie_set_outbound_win(struct pci_controller *pcie, u32 win, u64 phys_addr, u64 pcie_addr, u64 size)
{
	KprintfT("[pcie] %s: Setting outbound win %ld: phys 0x%lx%08lx <-> pcie 0x%lx, size 0x%lx\n", __func__, win, (ULONG)(phys_addr >> 32), (ULONG)(phys_addr & 0xffffffff), (ULONG)pcie_addr, (ULONG)size);
	void *base = pcie->base;

	/* Set the base of the pcie_addr window */
	mmio_write32(u64_lo32(pcie_addr), base + PCIE_MEM_WIN0_LO(win));
	mmio_write32(u64_hi32(pcie_addr), base + PCIE_MEM_WIN0_HI(win));
	KprintfT("[pcie] %s: PCIE_MEM_WIN0_LO(%ld) = 0x%lx\n", __func__, win, mmio_read32(base + PCIE_MEM_WIN0_LO(win)));
	KprintfT("[pcie] %s: PCIE_MEM_WIN0_HI(%ld) = 0x%lx\n", __func__, win, mmio_read32(base + PCIE_MEM_WIN0_HI(win)));

	/* Write the addr base & limit lower bits (in MBs) */
	u32 phys_addr_mb = (u32)(phys_addr / SZ_1M);
	u32 limit_addr_mb = (u32)((phys_addr + size - 1) / SZ_1M);
	KprintfT("[pcie] %s: phys_addr_mb = 0x%lx, limit_addr_mb = 0x%lx\n", __func__, (ULONG)phys_addr_mb, (ULONG)limit_addr_mb);

	u32 tmp = mmio_read32(base + PCIE_MEM_WIN0_BASE_LIMIT(win));
	KprintfT("[pcie] %s: PCIE_MEM_WIN0_BASE_LIMIT(%ld) before = 0x%lx\n", __func__, win, tmp);
	u32_update_mask(&tmp, phys_addr_mb, MEM_WIN0_BASE_LIMIT_BASE_MASK);
	u32_update_mask(&tmp, limit_addr_mb, MEM_WIN0_BASE_LIMIT_LIMIT_MASK);
	mmio_write32(tmp, base + PCIE_MEM_WIN0_BASE_LIMIT(win));
	KprintfT("[pcie] %s: PCIE_MEM_WIN0_BASE_LIMIT(%ld) after = 0x%lx\n", __func__, win, mmio_read32(base + PCIE_MEM_WIN0_BASE_LIMIT(win)));

	/* Write the cpu & limit addr upper bits */
	u32 high_addr_shift = MEM_WIN0_BASE_LIMIT_BASE_HI_SHIFT;
	u32 phys_addr_mb_high = (u32)(phys_addr_mb >> high_addr_shift);
	KprintfT("[pcie] %s: phys_addr_mb_high = 0x%lx\n", __func__, (ULONG)phys_addr_mb_high);
	tmp = mmio_read32(base + PCIE_MEM_WIN0_BASE_HI(win));
	KprintfT("[pcie] %s: PCIE_MEM_WIN0_BASE_HI(%ld) before = 0x%lx\n", __func__, win, tmp);
	u32_update_mask(&tmp, phys_addr_mb_high, MEM_WIN0_BASE_HI_BASE_MASK);
	mmio_write32(tmp, base + PCIE_MEM_WIN0_BASE_HI(win));
	KprintfT("[pcie] %s: PCIE_MEM_WIN0_BASE_HI(%ld) after = 0x%lx\n", __func__, win, mmio_read32(base + PCIE_MEM_WIN0_BASE_HI(win)));

	u32 limit_addr_mb_high = (u32)(limit_addr_mb >> high_addr_shift);
	KprintfT("[pcie] %s: limit_addr_mb_high = 0x%lx\n", __func__, (ULONG)limit_addr_mb_high);
	tmp = mmio_read32(base + PCIE_MEM_WIN0_LIMIT_HI(win));
	KprintfT("[pcie] %s: PCIE_MEM_WIN0_LIMIT_HI(%ld) before = 0x%lx\n", __func__, win, tmp);
	u32_update_mask(&tmp, limit_addr_mb_high, PCIE_MEM_WIN0_LIMIT_HI_LIMIT_MASK);
	mmio_write32(tmp, base + PCIE_MEM_WIN0_LIMIT_HI(win));
	KprintfT("[pcie] %s: PCIE_MEM_WIN0_LIMIT_HI(%ld) after = 0x%lx\n", __func__, win, mmio_read32(base + PCIE_MEM_WIN0_LIMIT_HI(win)));
}

/* BCM2712 (Raspberry Pi 5) PCIe1 specific register offsets */
#define BCM2712_PCIE_RC_PL_PHY_CTL_15           0x184cU
#define BCM2712_PCIE_MISC_RC_CFG_RETRY_TIMEOUT  0x405cU
#define BCM2712_PCIE_MISC_PCIE_CTRL             0x4064U
#define BCM2712_PCIE_MISC_PCIE_CTRL_PERSTB_MASK 0x0004U
#define BCM2712_PCIE_MISC_CTRL_1                0x40a0U
#define BCM2712_PCIE_MISC_UBUS_CTRL             0x40a4U
#define BCM2712_PCIE_MISC_UBUS_TIMEOUT          0x40a8U
#define BCM2712_PCIE_MISC_UBUS_BAR2_REMAP       0x40b4U
#define BCM2712_PCIE_MISC_AXI_INTF_CTRL         0x416cU
#define BCM2712_PCIE_MISC_AXI_READ_ERROR_DATA   0x4170U
#define BCM2712_PCIE_MISC_HARD_DEBUG            0x4304U

static void brcm_pcie_bcm2712_munge_pll(void *base)
{
	static const u8 regs[] = { 0x16, 0x17, 0x18, 0x19, 0x1b, 0x1c, 0x1e };
	static const u16 data[] = { 0x50b9, 0xbda1, 0x0094, 0x97b4, 0x5030, 0x5030, 0x0007 };

	(void)brcm_pcie_mdio_write(base, MDIO_PORT0, SET_ADDR_OFFSET, 0x1600);
	for (u32 i = 0; i < (u32)(sizeof(regs) / sizeof(regs[0])); i++)
		(void)brcm_pcie_mdio_write(base, MDIO_PORT0, regs[i], data[i]);
	delay_us(200);
}

static s32 brcm_devtree_parse(struct pci_controller *ctrl)
{
	struct ExecBase *SysBase = ctrl->sysBase;
	APTR DeviceTreeBase = OpenResource((CONST_STRPTR) "devicetree.resource");
	if (DeviceTreeBase == NULL)
	{
		Kprintf("[pcie] %s: devicetree.resource unavailable (not running on Emu68)\n", __func__);
		return -ENODEV;
	}

	/* Check Raspberry Pi 5 BCM2712 PCIe1 node first */
	APTR bcm2712_key = DT_OpenKey((CONST_STRPTR) "/emu68/bcm2712-pcie1");
	if (bcm2712_key != NULL)
	{
		APTR reg_p  = DT_FindProperty(bcm2712_key, (CONST_STRPTR) "reg");
		APTR virt_p = DT_FindProperty(bcm2712_key, (CONST_STRPTR) "bar-virt");
		APTR phys_p = DT_FindProperty(bcm2712_key, (CONST_STRPTR) "bar-phys");
		APTR bus_p  = DT_FindProperty(bcm2712_key, (CONST_STRPTR) "bar-bus");
		const u32 *reg  = reg_p  ? DT_GetPropValue(reg_p)  : NULL;
		const u32 *virt = virt_p ? DT_GetPropValue(virt_p) : NULL;
		const u32 *phys = phys_p ? DT_GetPropValue(phys_p) : NULL;
		const u32 *bus  = bus_p  ? DT_GetPropValue(bus_p)  : NULL;
		DT_CloseKey(bcm2712_key);

		if (reg && virt && phys && bus)
		{
			ctrl->bcm2712_mode = TRUE;
			ctrl->dt_node_name = (CONST_STRPTR) "/emu68/bcm2712-pcie1";
			ctrl->compatible = (CONST_STRPTR) "brcm,bcm2712-pcie";
			ctrl->base = (APTR)(uintptr_t)reg[0];
			ctrl->mmio_window_virtual = (u8 *)(uintptr_t)virt[0];
			ctrl->mmio_window_size = virt[1];
			ctrl->mmio_window_phys = DT_GetNumber(phys, 2);
			ctrl->bcm2712_bar_bus = (pci_addr_t)DT_GetNumber(bus, 2);
			ctrl->gen = 2; /* Gen2 (5.0 GT/s) default on FPC slot */
			ctrl->ssc = FALSE;
			ctrl->msi.gic_irq = -1;
			{
				CONST_STRPTR pcie1_path = DT_GetAlias(DeviceTreeBase, (CONST_STRPTR) "pcie1");
				if (pcie1_path == NULL)
					pcie1_path = (CONST_STRPTR) "/axi/pcie@1000110000";
				APTR hw_key = DT_OpenKey(pcie1_path);
				if (hw_key != NULL)
				{
					u32 max_gen = DT_GetPropertyValueULONG(DeviceTreeBase, hw_key, "max-link-speed", 0);
					if (max_gen >= 1 && max_gen <= 3)
						ctrl->gen = max_gen;
					if (DT_FindProperty(hw_key, (CONST_STRPTR) "brcm,enable-ssc"))
						ctrl->ssc = TRUE;
					ctrl->msi.gic_irq = DT_GetInterrupt(DeviceTreeBase, hw_key, 1);

					APTR int_map_prop = DT_FindProperty(hw_key, (CONST_STRPTR) "interrupt-map");
					if (int_map_prop)
					{
						const u32 child_addr_cells = DT_GetPropertyValueULONG(DeviceTreeBase, hw_key, "#address-cells", 3);
						const u32 child_int_cells = DT_GetPropertyValueULONG(DeviceTreeBase, hw_key, "#interrupt-cells", 1);
						const u32 child_cells = child_addr_cells + child_int_cells + 1;
						const u32 *entry = DT_GetPropValue(int_map_prop);
						u32 cells_left = DT_GetPropLen(int_map_prop) / sizeof(u32);
						APTR root = DT_OpenKey((CONST_STRPTR) "/");
						while (cells_left >= child_cells)
						{
							const u32 pin = (u32)DT_GetNumber(entry + child_addr_cells, child_int_cells);
							const u32 phandle = entry[child_cells - 1];
							APTR parent = DT_FindByPHandle(DeviceTreeBase, root, phandle);
							const u32 parent_addr_cells = DT_GetPropertyValueULONG(DeviceTreeBase, parent, "#address-cells", 0);
							const u32 parent_int_cells = DT_GetPropertyValueULONG(DeviceTreeBase, parent, "#interrupt-cells", 0);
							const u32 entry_cells = child_cells + parent_addr_cells + parent_int_cells;
							if (parent == NULL || parent_int_cells < 2 || cells_left < entry_cells)
								break;
							const u32 *irq = entry + child_cells + parent_addr_cells;
							if (pin >= 1 && pin <= 4 && irq[0] == 0 /* GIC_SPI */)
								ctrl->INT_x_mapping[pin - 1] = (s32)(irq[1] + 32);
							entry += entry_cells;
							cells_left -= entry_cells;
						}
						DT_CloseKey(root);
					}
					DT_CloseKey(hw_key);
				}
			}
			Kprintf("[pcie] %s: Pi 5 BCM2712 PCIe1 base=0x%08lx bar_virt=0x%08lx size=0x%lx gen=%ld msi_irq=%ld\n",
					__func__, (ULONG)(uintptr_t)ctrl->base,
					(ULONG)(uintptr_t)ctrl->mmio_window_virtual, (ULONG)ctrl->mmio_window_size,
					(ULONG)ctrl->gen, (LONG)ctrl->msi.gic_irq);
			return 0;
		}
	}

	ctrl->dt_node_name = DT_GetAlias(DeviceTreeBase, (CONST_STRPTR) "pcie0");
	if (ctrl->dt_node_name == NULL)
	{
		Kprintf("[pcie] %s: Failed to get aliases from device tree\n", __func__);
		return -ENOENT;
	}

	APTR key = DT_OpenKey(ctrl->dt_node_name);
	if (key == NULL)
	{
		Kprintf("[pcie] %s: Failed to open key %s\n", __func__, ctrl->dt_node_name);
		return -ENOENT;
	}

	APTR compatible = DT_FindProperty(key, (CONST_STRPTR) "compatible");
	ctrl->compatible = compatible ? DT_GetPropValue(compatible) : (CONST_STRPTR) "";

	ctrl->base = DT_GetBaseAddressVirtual(DeviceTreeBase, key, 0);
	if (ctrl->base == NULL)
	{
		Kprintf("[pcie] %s: Failed to get PCIe base address\n", __func__);
		DT_CloseKey(key);
		return -EINVAL;
	}

	KprintfT("[pcie] %s: compatible: %s\n", __func__, ctrl->compatible);
	KprintfT("[pcie] %s: register base: 0x%08lx\n", __func__, ctrl->base);

	// they're not in our dev tree...
	if (DT_FindProperty(key, (CONST_STRPTR) "brcm,enable-ssc"))
	{
		ctrl->ssc = TRUE;
		KprintfT("[pcie] %s: Found brcm,enable-ssc property\n", __func__);
	}
	ctrl->gen = 0;

	APTR mmio_window_phys_prop = DT_FindProperty(key, (CONST_STRPTR) "emu68,pci-mmio-phys");
	if (!mmio_window_phys_prop)
	{
		Kprintf("[pcie] %s: Device '%s': No property emu68,pci-mmio-phys\n", __func__, ctrl->dt_node_name);
		DT_CloseKey(key);
		return -EINVAL;
	}
	u32 mmio_window_phys_cells = DT_GetPropLen(mmio_window_phys_prop) / sizeof(__be32);
	ctrl->mmio_window_phys = DT_GetNumber(DT_GetPropValue(mmio_window_phys_prop), mmio_window_phys_cells);
	ctrl->mmio_window_virtual = (u8 *)DT_GetPropertyValueULONG(DeviceTreeBase, key, "emu68,pci-mmio-virt", 0);
	ctrl->mmio_window_size = DT_GetPropertyValueULONG(DeviceTreeBase, key, "emu68,pci-mmio-size", SZ_64M);
	KprintfT("[pcie] %s: emu68,pci-mmio-phys = 0x%lx%08lx\n", __func__, (ULONG)(ctrl->mmio_window_phys >> 32), (ULONG)(ctrl->mmio_window_phys & 0xffffffff));
	KprintfT("[pcie] %s: emu68,pci-mmio-virt = 0x%lx\n", __func__, (ULONG)ctrl->mmio_window_virtual);
	KprintfT("[pcie] %s: emu68,pci-mmio-size = 0x%lx\n", __func__, (ULONG)(ctrl->mmio_window_size));

	/* interrupt-map: one entry per INTx pin,
	 *
	 *   <child unit address> <child interrupt> <parent phandle> <parent unit address> <parent interrupt>
	 *
	 * The child cells are this node's #address-cells and #interrupt-cells; the
	 * parent's are those of the node the phandle names (#address-cells absent
	 * means none, as Linux reads it).  That node is the GIC, whose interrupt
	 * is <type number flags>; only GIC_SPI (type 0) is routable.  The stored
	 * value is the absolute GIC IRQ (SPI + 32), as DT_GetInterrupt returns it
	 * for the MSI line below.  Unmapped pins stay 0. */
	APTR int_map_prop = DT_FindProperty(key, (CONST_STRPTR) "interrupt-map");
	if (int_map_prop)
	{
		const u32 child_addr_cells = DT_GetPropertyValueULONG(DeviceTreeBase, key, "#address-cells", 2);
		const u32 child_int_cells = DT_GetPropertyValueULONG(DeviceTreeBase, key, "#interrupt-cells", 1);
		const u32 child_cells = child_addr_cells + child_int_cells + 1; /* up to and including the phandle */
		const __be32 *entry = DT_GetPropValue(int_map_prop);
		u32 cells_left = DT_GetPropLen(int_map_prop) / sizeof(__be32);
		APTR root = DT_OpenKey((CONST_STRPTR) "/");

		while (cells_left >= child_cells)
		{
			const u32 pin = (u32)DT_GetNumber(entry + child_addr_cells, child_int_cells);
			const u32 phandle = be32(entry[child_cells - 1]);
			APTR parent = DT_FindByPHandle(DeviceTreeBase, root, phandle); /* NULL reads as the defaults below */
			const u32 parent_addr_cells = DT_GetPropertyValueULONG(DeviceTreeBase, parent, "#address-cells", 0);
			const u32 parent_int_cells = DT_GetPropertyValueULONG(DeviceTreeBase, parent, "#interrupt-cells", 0);
			const u32 entry_cells = child_cells + parent_addr_cells + parent_int_cells;
			if (parent == NULL || parent_int_cells < 2 || cells_left < entry_cells)
			{
				Kprintf("[pcie] %s: interrupt-map: pin %ld has an unusable parent (phandle %ld)\n", __func__, pin, phandle);
				break;
			}

			const __be32 *irq = entry + child_cells + parent_addr_cells;
			KprintfT("[pcie] %s: interrupt-map: pin %ld -> phandle %ld, type %ld, number %ld\n",
					 __func__, pin, phandle, be32(irq[0]), be32(irq[1]));
			if (pin >= 1 && pin <= 4 && be32(irq[0]) == 0 /* GIC_SPI */)
				ctrl->INT_x_mapping[pin - 1] = (s32)(be32(irq[1]) + 32);

			entry += entry_cells;
			cells_left -= entry_cells;
		}
		DT_CloseKey(root);
	}

	/* "interrupts": the first is the host controller's own, the second the MSI line */
	ctrl->msi.gic_irq = DT_GetInterrupt(DeviceTreeBase, key, 1);
	DT_CloseKey(key);
	if (ctrl->msi.gic_irq < 0)
	{
		Kprintf("[pcie] %s: Device '%s': no MSI interrupt in the device tree\n", __func__, ctrl->dt_node_name);
		return -EINVAL;
	}
	KprintfT("[pcie] %s: MSI IRQ = %ld\n", __func__, ctrl->msi.gic_irq);

	return 0;
}

/*
 * PCI "ranges" and "dma-ranges" are lists of records
 *
 *   <PCI address> <CPU address> <size>
 *
 *   PCI address   the PCI node's #address-cells.  The first cell carries
 *                 attributes and no address bits, the cells after it the
 *                 address, most significant first.
 *   CPU address   the parent node's #address-cells
 *   size          the PCI node's #size-cells
 *
 * The attribute cell is a field of its own, not high bits of the address, so
 * it is read on its own and the address starts after it.  Its bits, most
 * significant first:
 *
 *   npt000ss bbbbbbbb dddddfff rrrrrrrr
 *
 *   n         the address is fixed, not relocatable
 *   p         the memory is prefetchable
 *   t         the address is aliased (memory below 1 MiB, I/O below 64 KiB)
 *   000       reserved, zero
 *   ss        address space: 00 configuration, 01 I/O, 10 32-bit memory,
 *             11 64-bit memory
 *   bbbbbbbb  bus number
 *   ddddd     device number
 *   fff       function number
 *   rrrrrrrr  configuration-space register (the BAR) the address belongs to
 *
 * Bus, device, function and register name one device's BAR, in that device's
 * "reg" or "assigned-addresses".  A range record describes a whole address
 * space, so they are zero there, and only ss and p are read here.
 */
#define DT_PCI_ATTR_CELLS 1 /* attribute cells in front of the PCI address */

#define DT_PCI_ATTR_SPACE 0x03000000 /* ss: which address space */
#define DT_PCI_SPACE_IO 0x01000000
#define DT_PCI_SPACE_MEM32 0x02000000
#define DT_PCI_SPACE_MEM64 0x03000000
#define DT_PCI_ATTR_PREFETCH 0x40000000 /* p */

/* One record, as the firmware wrote it */
struct dt_pci_range
{
	u32 attr; /* the PCI address's attribute cell */
	u64 bus;  /* the PCI address */
	u64 cpu;  /* the CPU address */
	u64 size; /* the window's length in bytes */
};

/* A walk over the records of one such property */
struct dt_pci_ranges
{
	const __be32 *next; /* the next record's first cell */
	u32 cells_left;     /* cells from next to the property's end */
	u32 pci_addr_cells; /* #address-cells of the PCI node */
	u32 cpu_addr_cells; /* #address-cells of its parent */
	u32 size_cells;		/* #size-cells of the PCI node */
	u32 record_cells;	/* the three added up */
};

static s32 dt_pci_ranges_open(struct pci_controller *ctlr, const char *propname, struct dt_pci_ranges *it)
{
	struct ExecBase *SysBase = ctlr->sysBase;
	APTR DeviceTreeBase = OpenResource((CONST_STRPTR) "devicetree.resource");
	if (DeviceTreeBase == NULL)
	{
		Kprintf("[pcie] %s: devicetree.resource unavailable (not running on Emu68)\n", __func__);
		return -ENODEV;
	}

	APTR key = DT_OpenKey(ctlr->dt_node_name);
	if (key == NULL)
	{
		Kprintf("[pcie] %s: Failed to open key %s\n", __func__, ctlr->dt_node_name);
		return -ENOENT;
	}

	APTR prop = DT_FindProperty(key, (CONST_STRPTR)propname);
	if (prop == NULL)
	{
		Kprintf("[pcie] %s: Device '%s': no %s property\n", __func__, ctlr->dt_node_name, propname);
		DT_CloseKey(key);
		return -EINVAL;
	}

	it->next = DT_GetPropValue(prop); /* property values outlive the key */
	it->cells_left = DT_GetPropLen(prop) / sizeof(__be32);
	it->pci_addr_cells = DT_GetPropertyValueULONG(DeviceTreeBase, key, "#address-cells", 0);
	it->cpu_addr_cells = DT_GetPropertyValueULONG(DeviceTreeBase, DT_GetParent(key), "#address-cells", 2);
	it->size_cells = DT_GetPropertyValueULONG(DeviceTreeBase, key, "#size-cells", 1);
	it->record_cells = it->pci_addr_cells + it->cpu_addr_cells + it->size_cells;
	DT_CloseKey(key);

	/* A PCI node states its address length; the generic default would be wrong */
	if (it->pci_addr_cells <= DT_PCI_ATTR_CELLS)
	{
		Kprintf("[pcie] %s: Device '%s': #address-cells = %ld leaves no room for a PCI address\n",
				__func__, ctlr->dt_node_name, it->pci_addr_cells);
		return -EINVAL;
	}

	KprintfT("[pcie] %s: %s: %ld cells, %ld per record (%ld + %ld + %ld)\n", __func__, propname, it->cells_left,
			 it->record_cells, it->pci_addr_cells, it->cpu_addr_cells, it->size_cells);
	return 0;
}

static BOOL dt_pci_ranges_next(struct dt_pci_ranges *it, struct dt_pci_range *r)
{
	if (it->cells_left < it->record_cells)
		return FALSE;

	const __be32 *rec = it->next;
	r->attr = be32(rec[0]);
	r->bus = DT_GetNumber(rec + DT_PCI_ATTR_CELLS, it->pci_addr_cells - DT_PCI_ATTR_CELLS);
	r->cpu = DT_GetNumber(rec + it->pci_addr_cells, it->cpu_addr_cells);
	r->size = DT_GetNumber(rec + it->pci_addr_cells + it->cpu_addr_cells, it->size_cells);
	KprintfT("[pcie] %s: attr=0x%08lx bus=0x%lx%08lx cpu=0x%lx%08lx size=0x%lx%08lx\n", __func__, r->attr,
			 (ULONG)(r->bus >> 32), (ULONG)r->bus, (ULONG)(r->cpu >> 32), (ULONG)r->cpu,
			 (ULONG)(r->size >> 32), (ULONG)r->size);

	it->next += it->record_cells;
	it->cells_left -= it->record_cells;
	return TRUE;
}

/*
 * brcm_pcie_dma_window - the inbound (DMA) window this stack programs.
 *
 * dma-ranges says two things: which CPU memory a device may reach (phys,
 * size), and at which PCI address the firmware would have it appear (bus).
 * Only the first is taken from it.
 *
 * Where the window sits in PCI space is the host's choice - RC_BAR2 takes a
 * base address, and the memory behind it starts at CPU address 0 either way.
 * CM4 firmware chooses a base above 4 GiB (0x4_0000_0000), which would make
 * every DMA address a 64-bit "CPU address + 16 GiB".  This stack is 32-bit and
 * promises its callers the opposite, that a Fast RAM address is its own bus
 * address (PRM_PCIToHostOffset is 0); drivers hand a device the CPU address
 * unchanged.  So the window is placed at base 0 instead: same memory, bus
 * address == CPU address.  That is a different placement, not the firmware's
 * address with its upper half cut off.
 *
 * The window also stops at 2 GiB.  Emu68 gives the 68k side no RAM beyond
 * that, and it keeps the window below the outbound window and the MSI target,
 * which share the 32-bit PCI space with it.
 */
#define PCIE_DMA_WIN_BASE 0ULL			/* PCI address of CPU address 0 */
#define PCIE_DMA_WIN_END 0x80000000ULL	/* CPU address the window stops at */

static s32 brcm_pcie_dma_window(struct pci_controller *ctlr, struct pci_region *win)
{
	if (ctlr->bcm2712_mode)
	{
		win->phys_start = 0;
		win->bus_start = 0;
		win->size = (pci_size_t)PCIE_DMA_WIN_END; /* 2 GiB 1:1 inbound DMA */
		return 0;
	}

	struct dt_pci_ranges it;
	s32 ret = dt_pci_ranges_open(ctlr, "dma-ranges", &it);
	if (ret)
		return ret;

	struct dt_pci_range dt; /* the first record only: bcm2711 has one inbound window */
	if (!dt_pci_ranges_next(&it, &dt) || dt.size == 0 || dt.cpu >= PCIE_DMA_WIN_END)
	{
		Kprintf("[pcie] %s: dma-ranges is empty or beyond the 32-bit DMA window\n", __func__);
		return -EINVAL;
	}

	u64 size = dt.size;
	if (size > PCIE_DMA_WIN_END - dt.cpu)
		size = PCIE_DMA_WIN_END - dt.cpu;

	/* All three fit in 32 bits: cpu and cpu + size are at most 2 GiB */
	win->phys_start = dt.cpu;
	win->bus_start = (pci_addr_t)(PCIE_DMA_WIN_BASE + dt.cpu);
	win->size = (pci_size_t)size;
	KprintfT("[pcie] %s: window: PCI 0x%08lx = CPU 0x%08lx, size 0x%08lx (the device tree has it at PCI 0x%lx%08lx)\n",
			 __func__, (ULONG)win->bus_start, (ULONG)win->phys_start, (ULONG)win->size,
			 (ULONG)(dt.bus >> 32), (ULONG)dt.bus);
	return 0;
}

/* The widest values the library's address types hold (pci_types.h) */
#define PCI_ADDR_MAX ((u64) ~(pci_addr_t)0)
#define PHYS_ADDR_MAX ((u64) ~(phys_addr_t)0)

static s32 pci_get_devtree_regions(struct pci_controller *hose, const struct pci_region *dma_win)
{
	struct ExecBase *SysBase = hose->sysBase;

	if (hose->bcm2712_mode)
	{
		u32 max_regions = 1 + CONFIG_NR_DRAM_BANKS;
		hose->regions = (struct pci_region *)AllocVec(max_regions * sizeof(struct pci_region), MEMF_CLEAR);
		if (!hose->regions)
			return -ENOMEM;
		hose->region_count = 1;
		pci_set_region(hose->regions, hose->bcm2712_bar_bus, hose->mmio_window_phys,
					   (pci_size_t)hose->mmio_window_size, PCI_REGION_MEM);
		goto add_dram_regions;
	}

	struct dt_pci_ranges it;
	s32 ret = dt_pci_ranges_open(hose, "ranges", &it);
	if (ret)
		return ret;

	/* Room for every record plus the Fast RAM regions added below */
	u32 max_regions = it.cells_left / it.record_cells + CONFIG_NR_DRAM_BANKS;
	hose->regions = (struct pci_region *)AllocVec(max_regions * sizeof(struct pci_region), MEMF_CLEAR);
	if (!hose->regions)
		return -ENOMEM;
	hose->region_count = 0;

	struct dt_pci_range r;
	while (dt_pci_ranges_next(&it, &r))
	{
		u32 type;
		switch (r.attr & DT_PCI_ATTR_SPACE)
		{
		case DT_PCI_SPACE_IO:
			type = PCI_REGION_IO;
			break;
		case DT_PCI_SPACE_MEM32:
		case DT_PCI_SPACE_MEM64:
			type = r.attr & DT_PCI_ATTR_PREFETCH ? PCI_REGION_PREFETCH : PCI_REGION_MEM;
			break;
		default: /* configuration space */
			continue;
		}

		/* The library's address types are narrower than the device tree's */
#ifndef CONFIG_SYS_PCI_64BIT
		if (u64_hi32(r.bus) || u64_hi32(r.size))
		{
			Kprintf("[pcie] %s: - PCI address or size beyond 32 bits, ignoring\n", __func__);
			continue;
		}
#endif
#ifndef CONFIG_PHYS_64BIT
		if (u64_hi32(r.cpu) || u64_hi32(r.size))
		{
			Kprintf("[pcie] %s: - CPU address or size beyond 32 bits, ignoring\n", __func__);
			continue;
		}
#endif
		/* and the last byte of the range must still be inside them */
		if (r.size == 0 || r.size - 1 > PCI_ADDR_MAX - r.bus || r.size - 1 > PHYS_ADDR_MAX - r.cpu)
		{
			Kprintf("[pcie] %s: - range runs past the end of the address space, ignoring\n", __func__);
			continue;
		}

		u32 pos = hose->region_count++;
		KprintfT("[pcie] %s: - region %ld: type=%ld\n", __func__, pos, type);
		pci_set_region(hose->regions + pos, (pci_addr_t)r.bus, (phys_addr_t)r.cpu, (pci_size_t)r.size, type);
	}

add_dram_regions:

	/* Add a region for our local memory — but only the Emu68 (Pi-DRAM) RAM that the
	 * PCIe inbound window (dma-ranges) actually decodes.  Registering Zorro/accelerator
	 * Fast RAM here would let pci_phys_to_bus translate addresses the engine cannot
	 * reach. */
	KprintfT("[pcie] %s: Adding system memory regions\n", __func__);
	/* The inbound window translates PCI bus <-> CPU phys by this offset (the value
	 * the caller programs into RC_BAR2).  The SYS_MEMORY region must encode the
	 * same offset so pci_phys_to_bus() yields a bus address the window maps back
	 * to the buffer.*/
	pci_addr_t dma_offset = (pci_addr_t)(dma_win->bus_start - dma_win->phys_start);

	Forbid();
	struct MemHeader *mh = (struct MemHeader *)SysBase->MemList.lh_Head;
	for (u32 added = 0;
		 mh->mh_Node.ln_Succ != NULL && added < CONFIG_NR_DRAM_BANKS;
		 mh = (struct MemHeader *)mh->mh_Node.ln_Succ)
	{
		if ((mh->mh_Attributes & MEMF_FAST) == 0)
			continue;

		u32 start = (u32)mh->mh_Lower;
		u32 end = (u32)mh->mh_Upper; /* exclusive */
		if (end <= start)
			continue;
		u32 size = end - start;

		if ((phys_addr_t)start < dma_win->phys_start ||
			(phys_addr_t)end > dma_win->phys_start + dma_win->size)
		{
			KprintfT("[pcie] %s: - skipping non-DMA Fast RAM 0x%lx..0x%lx\n", __func__, start, end);
			continue;
		}

		u32 pos = hose->region_count++;
		KprintfT("[pcie] %s: - DRAM region %ld: start=0x%lx, size=0x%lx\n", __func__, pos, start, size);
#ifdef CONFIG_PCI_MAP_SYSTEM_MEMORY
		start = virt_to_phys((void *)(uintptr_t)bd->bi_dram[added].start);
#endif
		pci_set_region(hose->regions + pos, (pci_addr_t)start + dma_offset, start, size,
					   PCI_REGION_MEM | PCI_REGION_SYS_MEMORY);
		added++;
	}
	Permit();

	return 0;
}

s32 brcm_pcie_probe(struct pci_controller *ctlr, u32 bus_number_base)
{
	s32 res = brcm_devtree_parse(ctlr);
	if (res < 0)
	{
		return res;
	}

	void *base = ctlr->base;
	ctlr->bus_number_base = bus_number_base;
	ctlr->bus_number_last = bus_number_base;

	/*
	 * Reset the bridge, assert the fundamental reset. Note for some SoCs,
	 * e.g. BCM7278, the fundamental reset should not be asserted here.
	 * This will need to be changed when support for other SoCs is added.
	 */
	if (ctlr->bcm2712_mode)
	{
		mmio_clear32(base + BCM2712_PCIE_MISC_PCIE_CTRL, BCM2712_PCIE_MISC_PCIE_CTRL_PERSTB_MASK);
		delay_us(200);
		mmio_clear32(base + BCM2712_PCIE_MISC_HARD_DEBUG, PCIE_HARD_DEBUG_SERDES_IDDQ_MASK);
		delay_us(200);
		brcm_pcie_bcm2712_munge_pll(base);
		mmio_update32(base + BCM2712_PCIE_RC_PL_PHY_CTL_15, 0xffU, 0x12U);
	}
	else
	{
		mmio_set32(base + PCIE_RGR1_SW_INIT_1, PCIE_RGR1_SW_INIT_1_INIT_MASK | PCIE_RGR1_SW_INIT_1_PERST_MASK);
		/* Small safety delay so the reset doesn't look like a glitch */
		delay_us(100);

		/* Take the bridge logic (but not PERST#) out of reset */
		mmio_clear32(base + PCIE_RGR1_SW_INIT_1, PCIE_RGR1_SW_INIT_1_INIT_MASK);

		mmio_clear32(base + PCIE_MISC_HARD_PCIE_HARD_DEBUG, PCIE_HARD_DEBUG_SERDES_IDDQ_MASK);

		/* Wait for SerDes to be stable */
		delay_us(100);
	}

	/* Set SCB_MAX_BURST_SIZE, CFG_READ_UR_MODE, SCB_ACCESS_EN */
	mmio_update32(base + PCIE_MISC_MISC_CTRL,
				  MISC_CTRL_MAX_BURST_SIZE_MASK,
				  MISC_CTRL_SCB_ACCESS_EN_MASK |
					  MISC_CTRL_CFG_READ_UR_MODE_MASK |
					  MISC_CTRL_MAX_BURST_SIZE_128 |
					  MISC_CTRL_PCIE_RCB_MPS_MODE_MASK |
					  MISC_CTRL_PCIE_RCB_64B_MODE_MASK);

	struct pci_region region;
	s32 ret = brcm_pcie_dma_window(ctlr, &region);
	if (ret)
	{
		Kprintf("[pcie] %s: failed to get dma-ranges\n", __func__);
		return ret;
	}

	ret = pci_get_devtree_regions(ctlr, &region);
	if (ret)
	{
		Kprintf("[pcie] %s: failed to get ranges\n", __func__);
		return ret;
	}

	u64 rc_bar2_offset = region.bus_start - region.phys_start;
	u64 rc_bar2_size = round_up_pow2_u64(region.size);
	KprintfT("[pcie] %s: DMA region: bus_start=0x%lx%08lx, phys_start=0x%lx%08lx, size=0x%lx%08lx\n", __func__, (ULONG)((u64)(region.bus_start) >> 32), (ULONG)(region.bus_start & 0xffffffff), (ULONG)(region.phys_start >> 32), (ULONG)(region.phys_start & 0xffffffff), (ULONG)((u64)(region.size) >> 32), (ULONG)(region.size & 0xffffffff));
	KprintfT("[pcie] %s: RC BAR2: offset=0x%lx%08lx, size=0x%lx%08lx\n", __func__, (ULONG)(rc_bar2_offset >> 32), (ULONG)(rc_bar2_offset & 0xffffffff), (ULONG)(rc_bar2_size >> 32), (ULONG)(rc_bar2_size & 0xffffffff));
	KprintfT("[pcie] %s: RC BAR2 size encoded = 0x%lx\n", __func__, (ULONG)brcm_pcie_encode_ibar_size(rc_bar2_size));

	u32 tmp = u64_lo32(rc_bar2_offset);
	u32_update_mask(&tmp, (u32)brcm_pcie_encode_ibar_size(rc_bar2_size),
					RC_BAR2_CONFIG_LO_SIZE_MASK);
	mmio_write32(tmp, base + PCIE_MISC_RC_BAR2_CONFIG_LO);
	mmio_write32(u64_hi32(rc_bar2_offset),
				 base + PCIE_MISC_RC_BAR2_CONFIG_HI);

	if (ctlr->bcm2712_mode)
	{
		mmio_set32(base + BCM2712_PCIE_MISC_UBUS_BAR2_REMAP, 1U);
		mmio_set32(base + BCM2712_PCIE_MISC_UBUS_CTRL, (1U << 13) | (1U << 19));
		mmio_write32(0xffffffffU, base + BCM2712_PCIE_MISC_AXI_READ_ERROR_DATA);
		mmio_write32(0x0b2d0000U, base + BCM2712_PCIE_MISC_UBUS_TIMEOUT);
		mmio_write32(0x0aba0000U, base + BCM2712_PCIE_MISC_RC_CFG_RETRY_TIMEOUT);
	}

#ifdef CONFIG_SYS_PCI_64BIT
	if (rc_bar2_offset >= SZ_4G || rc_bar2_size + rc_bar2_offset < SZ_4G)
	{
		ctlr->msi.target_addr = BRCM_MSI_TARGET_ADDR_LT_4GB;
	}
	else
	{
		ctlr->msi.target_addr = BRCM_MSI_TARGET_ADDR_GT_4GB;
	}
#else
	ctlr->msi.target_addr = BRCM_MSI_TARGET_ADDR_LT_4GB;
#endif
	KprintfT("[pcie] %s: MSI target address set to 0x%lx\n", __func__, ctlr->msi.target_addr);

	u32 scb_size_val = rc_bar2_size ? (u32)(log2_floor_u64(rc_bar2_size) - 15) : 0xf; /* 0xf is 1GB */

	tmp = mmio_read32(base + PCIE_MISC_MISC_CTRL);
	u32_update_mask(&tmp, scb_size_val,
					MISC_CTRL_SCB0_SIZE_MASK);
	mmio_write32(tmp, base + PCIE_MISC_MISC_CTRL);
	KprintfT("[pcie] %s: RC BAR2 size=0x%lx, offset=0x%lx%08lx\n", __func__, (ULONG)rc_bar2_size, (ULONG)(rc_bar2_offset >> 32), (ULONG)(rc_bar2_offset & 0xffffffff));
	KprintfT("[pcie] %s: SCB0_SIZE=%ld (0x%lx)\n", __func__, scb_size_val, mmio_read32(base + PCIE_MISC_MISC_CTRL) & MISC_CTRL_SCB0_SIZE_MASK);

	/* Disable the PCIe->GISB memory window (RC_BAR1) */
	mmio_clear32(base + PCIE_MISC_RC_BAR1_CONFIG_LO,
				 RC_BAR1_CONFIG_LO_SIZE_MASK);

	/* Disable the PCIe->SCB memory window (RC_BAR3) */
	mmio_clear32(base + PCIE_MISC_RC_BAR3_CONFIG_LO,
				 RC_BAR3_CONFIG_LO_SIZE_MASK);

	/* Mask all interrupts since we are not handling any yet */
	mmio_write32(0xffffffff, base + PCIE_MSI_INTR2_MASK_SET);

	/* Clear any interrupts we find on boot */
	mmio_write32(0xffffffff, base + PCIE_MSI_INTR2_CLR);

	if (ctlr->gen)
		brcm_pcie_set_gen(ctlr, ctlr->gen);

	/* Unassert the fundamental reset */
	if (ctlr->bcm2712_mode)
		mmio_set32(ctlr->base + BCM2712_PCIE_MISC_PCIE_CTRL, BCM2712_PCIE_MISC_PCIE_CTRL_PERSTB_MASK);
	else
		mmio_clear32(ctlr->base + PCIE_RGR1_SW_INIT_1,
					 PCIE_RGR1_SW_INIT_1_PERST_MASK);
	/* 100ms after PERST# deassertion per PCIe CEM */
	delay_ms(100);

	/* Give the RC/EP time to wake up, before trying to configure RC.
	 * Intermittently check status for link-up, up to a total of 100ms.
	 */
	for (u32 i = 0; i < 100 && !brcm_pcie_link_up(ctlr); i += 5)
		delay_ms(5);

	if (!brcm_pcie_link_up(ctlr))
	{
		Kprintf("[pcie] %s: link down\n", __func__);
		if (!ctlr->bcm2712_mode)
			return -EINVAL;
		/* On Pi 5 FPC slot, keep Root Complex enumerated even with no card attached */
	}

	if (!brcm_pcie_rc_mode(ctlr))
	{
		Kprintf("[pcie] %s: PCIe misconfigured; is in EP mode\n", __func__);
		return -EINVAL;
	}

	u32 num_out_wins = 0;
	for (u32 i = 0; i < ctlr->region_count; i++)
	{
		struct pci_region *reg = &ctlr->regions[i];

		if (reg->flags != PCI_REGION_MEM)
			continue;

		if (num_out_wins >= BRCM_NUM_PCIE_OUT_WINS)
			return -EINVAL;

		brcm_pcie_set_outbound_win(ctlr, num_out_wins, reg->phys_start, reg->bus_start, reg->size);

		num_out_wins++;
	}

	/*
	 * For config space accesses on the RC, show the right class for
	 * a PCIe-PCIe bridge (the default setting is to be EP mode).
	 */
	mmio_update32(base + PCIE_RC_CFG_PRIV1_ID_VAL3,
				  PCIE_RC_CFG_PRIV1_ID_VAL3_CLASS_CODE_MASK, 0x060400);

#ifdef DEBUG
	BOOL ssc_good = FALSE;
#endif
	if (ctlr->ssc)
	{
		ret = brcm_pcie_set_ssc(ctlr->base);
		if (ret)
			Kprintf("[pcie] %s: failed attempt to enter SSC mode\n", __func__);
#ifdef DEBUG
		else
			ssc_good = TRUE;
#endif
	}

#ifdef DEBUG
	u16 lnksta = mmio_read16(base + BRCM_PCIE_CAP_REGS + PCI_EXP_LNKSTA);
	u16 cls = lnksta & PCI_EXP_LNKSTA_CLS, nlw = (lnksta & PCI_EXP_LNKSTA_NLW) >> PCI_EXP_LNKSTA_NLW_SHIFT;

	Kprintf("[pcie] %s: link up, %s Gbps x%lu %s\n", __func__, link_speed_to_str(cls), nlw, ssc_good ? "(SSC)" : "(!SSC)");
#endif

	/* PCIe->SCB endian mode for BAR */
	mmio_update32(base + PCIE_RC_CFG_VENDOR_VENDOR_SPECIFIC_REG1,
				  PCIE_RC_CFG_VENDOR_VENDOR_SPECIFIC_REG1_ENDIAN_MODE_BAR2_MASK,
				  VENDOR_SPECIFIC_REG1_LITTLE_ENDIAN);

	/*
	 * RootCtl bits are reset by perst_n, which undoes pci_enable_crs()
	 * called prior to pci_add_new_bus() during probe. Re-enable here.
	 */
	u16 capreg = mmio_read16(base + BRCM_PCIE_CAP_REGS + PCI_EXP_RTCAP);
	if (capreg & PCI_EXP_RTCAP_CRSVIS)
	{
		KprintfT("[pcie] %s: enabling CRS\n", __func__);
		mmio_set16(base + BRCM_PCIE_CAP_REGS + PCI_EXP_RTCTL,
				   PCI_EXP_RTCTL_CRSSVE);
	}

	mmio_clear32(base + PCIE_RC_CFG_PRIV1_LINK_CAPABILITY,
				 LINK_CAPABILITY_ASPM_SUPPORT_MASK);

	ctlr->hw_rev = mmio_read32(base + PCIE_MISC_REVISION);
	Kprintf("[pcie] %s: controller hw_rev=0x%lx\n", __func__, ctlr->hw_rev);
	if (!ctlr->bcm2712_mode && ctlr->hw_rev < BRCM_PCIE_HW_REV_33)
	{
		Kprintf("[pcie] %s: controller is pre-3.3 revision, unsupported\n", __func__);
		return -ENODEV;
	}

	/* Open gic400 (used by the MSI demux ISR and per-device INTx) before any
	 * interrupt registration; on Pi 5 polled mode gic400 is optional. */
	if (brcm_pcie_open_gic400(ctlr) < 0)
	{
		if (!ctlr->bcm2712_mode)
			return -ENODEV;
		Kprintf("[pcie] %s: Pi 5 PCIe1 running without gic400 (polled mode)\n", __func__);
		return 0;
	}

	// Configure MSI
	ret = brcm_msi_demux_enable(ctlr);
	if (ret)
	{
		Kprintf("[pcie] %s: failed to enable MSI\n", __func__);
		brcm_pcie_close_gic400(ctlr);
		if (!ctlr->bcm2712_mode)
			return ret;
	}

	return 0;
}

s32 brcm_pcie_remove(struct pci_controller *pcie)
{
	struct ExecBase *SysBase = pcie->sysBase;
	if (pcie->gic400Base)
	{
		brcm_msi_demux_disable(pcie);
		brcm_pcie_close_gic400(pcie);
	}

	void *base = pcie->base;

	if (pcie->bcm2712_mode)
	{
		mmio_clear32(base + BCM2712_PCIE_MISC_PCIE_CTRL, BCM2712_PCIE_MISC_PCIE_CTRL_PERSTB_MASK);
		mmio_set32(base + BCM2712_PCIE_MISC_HARD_DEBUG, PCIE_HARD_DEBUG_SERDES_IDDQ_MASK);
	}
	else
	{
		/* Assert fundamental reset */
		mmio_set32(base + PCIE_RGR1_SW_INIT_1, PCIE_RGR1_SW_INIT_1_PERST_MASK);

		/* Turn off SerDes */
		mmio_set32(base + PCIE_MISC_HARD_PCIE_HARD_DEBUG,
				   PCIE_HARD_DEBUG_SERDES_IDDQ_MASK);

		/* Shutdown bridge */
		mmio_set32(base + PCIE_RGR1_SW_INIT_1, PCIE_RGR1_SW_INIT_1_INIT_MASK);
	}

	if (pcie->regions)
	{
		FreeVec(pcie->regions);
	}
	return 0;
}
