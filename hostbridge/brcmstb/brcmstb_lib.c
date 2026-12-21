// SPDX-License-Identifier: GPL-2.0-only
/*
 * Broadcom STB PCIe host bridge: the module's library side.
 *
 * The same file makes each Broadcom module; the build gives it the name and
 * version.  The calls are those of pcihostbridge.sfd, in its order.
 */

#include <exec/types.h>
#include <exec/resident.h>
#include <exec/libraries.h>
#include <exec/memory.h>

#define __NOLIBBASE__
#define EXEC_BASE_NAME SysBase /* a local in every function, from base->sysBase */

#ifdef __INTELLISENSE__
#include <clib/exec_protos.h>
#define asm(x)
#define __attribute__(x)
#else
#include <proto/exec.h>
#endif

#include <brcmstb.h>

/* LIBRARY_NAME, LIBRARY_IDSTRING, LIBRARY_VERSION and LIBRARY_REVISION come from cmake */

/* With the rest of the ROM set, below romboot (-40): the device tree and
 * gic400.library come from Emu68's board ROM, which romboot starts.  Being
 * resident before pcie.library is first opened is all that is needed. */
#ifndef LIBRARY_PRIORITY
#define LIBRARY_PRIORITY (-41)
#endif

struct BrcmHostBase
{
	struct Library libNode;
	ULONG segList;
	struct ExecBase *sysBase; /* from LibInit's a6 */
};

LONG __attribute__((used, section(".text.entry"))) doNotExecute(void);
LONG __attribute__((used, section(".text.entry"))) doNotExecute(void)
{
	return -1;
}

extern const UBYTE endOfCode;
static const char libraryName[] = LIBRARY_NAME;
static const char libraryIdString[] = LIBRARY_IDSTRING;
static const APTR initTable[4];

const struct Resident hostbridgeResident __attribute__((used, section(".text.modhdr"))) = {
	RTC_MATCHWORD,
	(struct Resident *)&hostbridgeResident,
	(APTR)&endOfCode,
	RTF_AUTOINIT | RTF_COLDSTART,
	LIBRARY_VERSION,
	NT_LIBRARY,
	LIBRARY_PRIORITY,
	(APTR)&libraryName,
	(APTR)&libraryIdString,
	(APTR)initTable,
};

/* ---- standard library vectors ---- */

static struct Library *LibInit(struct Library *libBase asm("d0"), ULONG seglist asm("a0"), struct ExecBase *SysBase asm("a6"))
{
	struct BrcmHostBase *base = (struct BrcmHostBase *)libBase;

	base->sysBase = SysBase;
	base->segList = seglist;
	base->libNode.lib_Revision = (UWORD)LIBRARY_REVISION;
	return libBase;
}

static struct BrcmHostBase *LibOpen(ULONG version asm("d0"), struct BrcmHostBase *base asm("a6"))
{
	(void)version;
	base->libNode.lib_OpenCnt++;
	base->libNode.lib_Flags &= (UBYTE)~LIBF_DELEXP;
	return base;
}

static ULONG LibExpunge(struct BrcmHostBase *base asm("a6"))
{
	struct ExecBase *SysBase = base->sysBase;
	ULONG segList = base->segList;

	if (base->libNode.lib_OpenCnt > 0)
	{
		base->libNode.lib_Flags |= LIBF_DELEXP;
		return 0;
	}

	Remove((struct Node *)base);
	FreeMem((APTR)((ULONG)base - base->libNode.lib_NegSize), (ULONG)base->libNode.lib_NegSize + base->libNode.lib_PosSize);
	return segList;
}

static ULONG LibClose(struct BrcmHostBase *base asm("a6"))
{
	if (--base->libNode.lib_OpenCnt == 0 && (base->libNode.lib_Flags & LIBF_DELEXP))
		return LibExpunge(base);
	return 0;
}

static ULONG LibNull(void)
{
	return 0;
}

/* ---- pcihostbridge.sfd ---- */

static struct PCIHostBridge *LibHBAttach(APTR node asm("a0"), struct BrcmHostBase *base asm("a6"))
{
	struct brcm_pcie *pcie = brcm_pcie_attach(base->sysBase, node);

	return pcie ? &pcie->hb : NULL;
}

static void LibHBDetach(struct PCIHostBridge *hb asm("a0"))
{
	brcm_pcie_detach((struct brcm_pcie *)hb);
}

static APTR LibHBMapConfig(struct PCIHostBridge *hb asm("a0"), ULONG bus asm("d0"), ULONG devfn asm("d1"))
{
	return brcm_pcie_map_config((struct brcm_pcie *)hb, bus, devfn);
}

static void LibHBBusReady(struct PCIHostBridge *hb asm("a0"))
{
	if (brcm_pcie_soc.bus_ready)
		brcm_pcie_soc.bus_ready((struct brcm_pcie *)hb);
}

static LONG LibHBAddIntServer(struct PCIHostBridge *hb asm("a0"), ULONG source asm("d0"), struct Interrupt *isr asm("a1"))
{
	return brcm_irq_add_server((struct brcm_pcie *)hb, source, isr);
}

static void LibHBRemIntServer(struct PCIHostBridge *hb asm("a0"), ULONG source asm("d0"), struct Interrupt *isr asm("a1"))
{
	brcm_irq_rem_server((struct brcm_pcie *)hb, source, isr);
}

static void LibHBSetIntMask(struct PCIHostBridge *hb asm("a0"), ULONG source asm("d0"), BOOL masked asm("d1"))
{
	brcm_irq_set_mask((struct brcm_pcie *)hb, source, masked);
}

static const APTR funcTable[] = {
	(APTR)LibOpen,
	(APTR)LibClose,
	(APTR)LibExpunge,
	(APTR)LibNull,
	(APTR)LibHBAttach,		 /* -30 */
	(APTR)LibHBDetach,		 /* -36 */
	(APTR)LibHBMapConfig,	 /* -42 */
	(APTR)LibHBBusReady,	 /* -48 */
	(APTR)LibHBAddIntServer, /* -54 */
	(APTR)LibHBRemIntServer, /* -60 */
	(APTR)LibHBSetIntMask,	 /* -66 */
	(APTR)-1,
};

static const APTR initTable[4] = {
	(APTR)sizeof(struct BrcmHostBase),
	(APTR)funcTable,
	NULL,
	(APTR)LibInit,
};
