// SPDX-License-Identifier: GPL-2.0-only
/*
 * Copyright (c) 2014 Google, Inc
 * Written by Simon Glass <sjg@chromium.org>
 */
#define __NOLIBBASE__
#define EXEC_BASE_NAME SysBase /* a local in every function, from its context's sysBase */
#include <pci.h>
#include <pci_host.h>
#include <iomem.h>
#include <errors.h>
#include <pci_util.h>
#include <pci_io.h>

#define PCI_CONFIG_SPACE_SIZE 4096 /* bytes of configuration space per function, extended space included */

/*
 * The two accessors everything else is built on.  The host bridge maps the
 * function's configuration space (pci_host.h); the access itself is ours.
 * A function that cannot be reached reads as all ones and swallows writes,
 * which is what an empty slot does on a real bus.
 */
s32 pci_bus_read_config(const struct pci_bus *bus, pci_dev_t bdf, u32 offset, u32 *valuep, enum pci_size_t size)
{
	if (offset >= PCI_CONFIG_SPACE_SIZE)
	{
		*valuep = pci_conv_32_to_size(0, offset, size);
		return -EINVAL;
	}

	volatile u8 *cfg = pci_host_map_config(pci_get_controller(bus), bdf);
	if (cfg == NULL)
	{
		*valuep = pci_get_ff(size);
		return 0;
	}

	switch (size)
	{
	case PCI_SIZE_8:
		*valuep = (u32)mmio_read8(cfg + offset);
		return 0;
	case PCI_SIZE_16:
		*valuep = (u32)mmio_read16(cfg + offset);
		return 0;
	case PCI_SIZE_32:
		*valuep = mmio_read32(cfg + offset);
		return 0;
	default:
		return -EINVAL;
	}
}

s32 pci_bus_write_config(const struct pci_bus *bus, pci_dev_t bdf, u32 offset, u32 value, enum pci_size_t size)
{
	if (offset >= PCI_CONFIG_SPACE_SIZE)
		return -EINVAL;

	volatile u8 *cfg = pci_host_map_config(pci_get_controller(bus), bdf);
	if (cfg == NULL)
		return 0;

	switch (size)
	{
	case PCI_SIZE_8:
		mmio_write8((u8)value, cfg + offset);
		return 0;
	case PCI_SIZE_16:
		mmio_write16((u16)value, cfg + offset);
		return 0;
	case PCI_SIZE_32:
		mmio_write32(value, cfg + offset);
		return 0;
	default:
		return -EINVAL;
	}
}

s32 pci_bus_clrset_config32(struct pci_bus *bus, pci_dev_t bdf, u32 offset, u32 clr, u32 set)
{
	u32 val;
	s32 ret = pci_bus_read_config(bus, bdf, offset, &val, PCI_SIZE_32);
	if (ret)
		return ret;

	val &= ~clr;
	val |= set;

	return pci_bus_write_config(bus, bdf, offset, val, PCI_SIZE_32);
}

static s32 pci_write_config(struct pci_device *dev, u32 offset, u32 value, enum pci_size_t size)
{
	return pci_bus_write_config(dev->bus, pci_get_bdf(dev), offset, value, size);
}

s32 pci_write_config8(struct pci_device *dev, u32 offset, u32 value)
{
	return pci_write_config(dev, offset, value, PCI_SIZE_8);
}

s32 pci_write_config16(struct pci_device *dev, u32 offset, u32 value)
{
	return pci_write_config(dev, offset, value, PCI_SIZE_16);
}

s32 pci_write_config32(struct pci_device *dev, u32 offset, u32 value)
{
	return pci_write_config(dev, offset, value, PCI_SIZE_32);
}

static s32 pci_read_config(const struct pci_device *dev, u32 offset, u32 *valuep, enum pci_size_t size)
{
	return pci_bus_read_config(dev->bus, pci_get_bdf(dev), offset, valuep, size);
}

s32 pci_read_config8(const struct pci_device *dev, u32 offset, u8 *valuep)
{
	u32 value;
	s32 ret = pci_read_config(dev, offset, &value, PCI_SIZE_8);
	if (ret)
	{
		*valuep = 0xff;
		return ret;
	}
	*valuep = (u8)value;

	return 0;
}

s32 pci_read_config16(const struct pci_device *dev, u32 offset, u16 *valuep)
{
	u32 value;
	s32 ret = pci_read_config(dev, offset, &value, PCI_SIZE_16);
	if (ret)
	{
		*valuep = 0xffff;
		return ret;
	}
	*valuep = (u16)value;

	return 0;
}

s32 pci_read_config32(const struct pci_device *dev, u32 offset, u32 *valuep)
{
	u32 value;
	s32 ret = pci_read_config(dev, offset, &value, PCI_SIZE_32);
	if (ret)
	{
		*valuep = 0xffffffff;
		return ret;
	}
	*valuep = value;

	return 0;
}

s32 pci_clrset_config8(struct pci_device *dev, u32 offset, u32 clr, u32 set)
{
	u8 raw;
	s32 ret = pci_read_config8(dev, offset, &raw);
	if (ret)
		return ret;

	u32 val = raw;
	val &= ~clr;
	val |= set;

	return pci_write_config8(dev, offset, val);
}

s32 pci_clrset_config16(struct pci_device *dev, u32 offset, u32 clr, u32 set)
{
	u16 raw;
	s32 ret = pci_read_config16(dev, offset, &raw);
	if (ret)
		return ret;

	u32 val = raw;
	val &= ~clr;
	val |= set;

	return pci_write_config16(dev, offset, val);
}

s32 pci_clrset_config32(struct pci_device *dev, u32 offset, u32 clr, u32 set)
{
	u32 val;
	s32 ret;

	ret = pci_read_config32(dev, offset, &val);
	if (ret)
		return ret;

	val &= ~clr;
	val |= set;

	return pci_write_config32(dev, offset, val);
}
