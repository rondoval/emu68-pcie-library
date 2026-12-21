// SPDX-License-Identifier: GPL-2.0-only
//
// Forwarding shim: a library under an older name whose every call is a jump
// to the same LVO of pcie.library.  pci_dev pointers pass through unchanged,
// so a program using a shim and one using pcie.library can share a device.
//
// Built twice (compat/CMakeLists.txt):
//
//   openpci.library   for programs written for the Amiga PCI bridgeboards'
//                     library: the original openpci calls, LVO -30 to -252
//   bcmpcie.library   pcie.library's name before 3.0: all of its calls, to
//                     -378 (SHIM_PCIE_EXTENSIONS)

#include <exec/types.h>
#include <exec/resident.h>
#include <exec/libraries.h>
#include <exec/memory.h>

#define __NOLIBBASE__
#define EXEC_BASE_NAME SysBase /* a local in every function, from base->sysBase */

#ifdef __INTELLISENSE__
#include <clib/exec_protos.h>
#else
#include <proto/exec.h>
#endif

/* -----------------------------------------------------------------------
 * Compile-time defaults (overridden by CMake)
 * ----------------------------------------------------------------------- */
#if !defined(LIBRARY_NAME) || !defined(LIBRARY_IDSTRING) || !defined(LIBRARY_VERSION) || !defined(LIBRARY_REVISION)
#error "LIBRARY_NAME, LIBRARY_IDSTRING, LIBRARY_VERSION and LIBRARY_REVISION come from CMake"
#endif

/* The library the calls go to, and the first version of it under that name */
#define TARGET_LIBRARY_NAME "pcie.library"
#define TARGET_LIBRARY_VERSION 3

#ifndef LIBRARY_PRIORITY
#define LIBRARY_PRIORITY 0
#endif

/* -----------------------------------------------------------------------
 * Library base
 *
 * struct Library  = 34 bytes (Node=14, Flags=1, Pad=1, NegSize=2,
 *                             PosSize=2, Version=2, Revision=2,
 *                             IdString=4, Sum=4, OpenCnt=2)
 * segList         = 4 bytes at offset 34
 * pcieBase        = 4 bytes at offset 38: the trampolines load it from there
 * sysBase         = after pcieBase, so offset 38 stays put
 * ----------------------------------------------------------------------- */
struct ShimBase {
    struct Library   libNode;
    ULONG            segList;
    struct Library  *pcieBase;
    struct ExecBase *sysBase; /* from LibInit's a6; MUST stay after pcieBase */
};

/* -----------------------------------------------------------------------
 * Forward declarations
 * ----------------------------------------------------------------------- */
LONG __attribute__((used, section(".text.entry"))) doNotExecute(void);
extern const UBYTE endOfCode;

static const char libraryName[]     = LIBRARY_NAME;
static const char libraryIdString[] = LIBRARY_IDSTRING;
static const APTR initTable[4];

/* -----------------------------------------------------------------------
 * Resident tag
 * ----------------------------------------------------------------------- */
const struct Resident shimResident __attribute__((used, section(".text.modhdr"))) = {
    RTC_MATCHWORD,
    (struct Resident *)&shimResident,
    (APTR)&endOfCode,
    RTF_AUTOINIT,
    LIBRARY_VERSION,
    NT_LIBRARY,
    LIBRARY_PRIORITY,
    (APTR)&libraryName,
    (APTR)&libraryIdString,
    (APTR)initTable,
};

/* -----------------------------------------------------------------------
 * Entry point — returns -1 if the binary is executed directly
 * ----------------------------------------------------------------------- */
LONG __attribute__((used, section(".text.entry"))) doNotExecute(void)
{
    return -1;
}

/* -----------------------------------------------------------------------
 * Standard library vectors
 * ----------------------------------------------------------------------- */
static ULONG LibExpunge(struct ShimBase *base asm("a6"))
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

static ULONG LibClose(struct ShimBase *base asm("a6"))
{
    struct ExecBase *SysBase = base->sysBase;
    base->libNode.lib_OpenCnt--;
    if (base->libNode.lib_OpenCnt == 0)
    {
        CloseLibrary(base->pcieBase);
        base->pcieBase = NULL;
        if (base->libNode.lib_Flags & LIBF_DELEXP)
            return LibExpunge(base);
    }
    return 0;
}

static struct ShimBase *LibOpen(ULONG version asm("d0"), struct ShimBase *base asm("a6"))
{
    struct ExecBase *SysBase = base->sysBase;
    (void)version;
    if (!base->pcieBase)
    {
        base->pcieBase = OpenLibrary((CONST_STRPTR)TARGET_LIBRARY_NAME, TARGET_LIBRARY_VERSION);
        if (!base->pcieBase)
            return NULL;
    }
    base->libNode.lib_OpenCnt++;
    base->libNode.lib_Flags &= (UBYTE)~LIBF_DELEXP;
    return base;
}

static ULONG LibNull(void)
{
    return 0;
}

static struct Library *LibInit(struct Library *libBase asm("d0"), ULONG seglist asm("a0"),
                                struct ExecBase *SysBase asm("a6"))
{
    struct ShimBase *base = (struct ShimBase *)libBase;
    base->sysBase = SysBase;

    base->segList                = seglist;
    base->libNode.lib_Revision   = (UWORD)LIBRARY_REVISION;
    base->pcieBase                = NULL;

    return libBase;
}

/* -----------------------------------------------------------------------
 * Trampolines — implemented in shim_trampolines.S.  Each naked stub
 * loads pcieBase from offset 38 in the shim's base (a6) and jumps to the
 * matching LVO in pcie.library.
 * ----------------------------------------------------------------------- */
extern void ShimPCIBus(void);
extern void ShimPCIInb(void);
extern void ShimPCIOutb(void);
extern void ShimPCIInw(void);
extern void ShimPCIOutw(void);
extern void ShimPCIInl(void);
extern void ShimPCIOutl(void);
extern void ShimPCIToHostCpy(void);
extern void ShimHostToPCICpy(void);
extern void ShimPCIToPCICpy(void);
extern void ShimFindDevice(void);
extern void ShimFindClass(void);
extern void ShimFindSlot(void);
extern void ShimReadConfigByte(void);
extern void ShimReadConfigWord(void);
extern void ShimReadConfigLong(void);
extern void ShimWriteConfigByte(void);
extern void ShimWriteConfigWord(void);
extern void ShimWriteConfigLong(void);
extern void ShimSetMaster(void);
extern void ShimAddIntServer(void);
extern void ShimRemIntServer(void);
extern void ShimAllocDMAMem(void);
extern void ShimFreeDMAMem(void);
extern void ShimLogicToPhysic(void);
extern void ShimPhysicToLogic(void);
extern void ShimObtainCard(void);
extern void ShimReleaseCard(void);
extern void ShimFindBoardA(void);
extern void ShimGetBoardAttrsA(void);
extern void ShimSetBoardAttrsA(void);
extern void ShimAllocDMAForBoard(void);
extern void ShimReleaseDMAForBoard(void);
extern void ShimAddMemHandler(void);
extern void ShimRemMemHandler(void);
extern void ShimObtainPCIRegion(void);
extern void ShimReleasePCIRegion(void);
#ifdef SHIM_PCIE_EXTENSIONS
extern void ShimFindCapability(void);
extern void ShimFindExtCapability(void);
extern void ShimEnableMSI(void);
extern void ShimDisableMSI(void);
extern void ShimFLR(void);
extern void ShimReadExtConfigByte(void);
extern void ShimReadExtConfigWord(void);
extern void ShimReadExtConfigLong(void);
extern void ShimWriteExtConfigByte(void);
extern void ShimWriteExtConfigWord(void);
extern void ShimWriteExtConfigLong(void);
extern void ShimMaskMSI(void);
extern void ShimUnmaskMSI(void);
extern void ShimCheckSetINTxMask(void);
extern void ShimAllocIntVectors(void);
extern void ShimFreeIntVectors(void);
extern void ShimAddIntVectorServer(void);
extern void ShimRemIntVectorServer(void);
extern void ShimMaskIntVector(void);
extern void ShimUnmaskIntVector(void);
extern void ShimGetIntVectorType(void);
#endif

/* -----------------------------------------------------------------------
 * Function table and init table
 * ----------------------------------------------------------------------- */
static const APTR funcTable[] = {
    /* Standard library vectors */
    (APTR)LibOpen,
    (APTR)LibClose,
    (APTR)LibExpunge,
    (APTR)LibNull,
    /* the original openpci calls */
    (APTR)ShimPCIBus,              /* -30  */
    (APTR)ShimPCIInb,              /* -36  */
    (APTR)ShimPCIOutb,             /* -42  */
    (APTR)ShimPCIInw,              /* -48  */
    (APTR)ShimPCIOutw,             /* -54  */
    (APTR)ShimPCIInl,              /* -60  */
    (APTR)ShimPCIOutl,             /* -66  */
    (APTR)ShimPCIToHostCpy,        /* -72  */
    (APTR)ShimHostToPCICpy,        /* -78  */
    (APTR)ShimPCIToPCICpy,         /* -84  */
    (APTR)ShimFindDevice,          /* -90  */
    (APTR)ShimFindClass,           /* -96  */
    (APTR)ShimFindSlot,            /* -102 */
    (APTR)ShimReadConfigByte,      /* -108 */
    (APTR)ShimReadConfigWord,      /* -114 */
    (APTR)ShimReadConfigLong,      /* -120 */
    (APTR)ShimWriteConfigByte,     /* -126 */
    (APTR)ShimWriteConfigWord,     /* -132 */
    (APTR)ShimWriteConfigLong,     /* -138 */
    (APTR)ShimSetMaster,           /* -144 */
    (APTR)ShimAddIntServer,        /* -150 */
    (APTR)ShimRemIntServer,        /* -156 */
    (APTR)ShimAllocDMAMem,         /* -162 */
    (APTR)ShimFreeDMAMem,          /* -168 */
    (APTR)ShimLogicToPhysic,       /* -174 */
    (APTR)ShimPhysicToLogic,       /* -180 */
    (APTR)ShimObtainCard,          /* -186 */
    (APTR)ShimReleaseCard,         /* -192 */
    (APTR)LibNull,                 /* -198 private placeholder */
    (APTR)ShimFindBoardA,          /* -204 */
    (APTR)ShimGetBoardAttrsA,      /* -210 */
    (APTR)ShimSetBoardAttrsA,      /* -216 */
    (APTR)ShimAllocDMAForBoard,    /* -222 */
    (APTR)ShimReleaseDMAForBoard,  /* -228 */
    (APTR)ShimAddMemHandler,       /* -234 */
    (APTR)ShimRemMemHandler,       /* -240 */
    (APTR)ShimObtainPCIRegion,     /* -246 */
    (APTR)ShimReleasePCIRegion,    /* -252 */
#ifdef SHIM_PCIE_EXTENSIONS
    /* pcie.library's own calls */
    (APTR)ShimFindCapability,      /* -258 */
    (APTR)ShimFindExtCapability,   /* -264 */
    (APTR)ShimEnableMSI,           /* -270 */
    (APTR)ShimDisableMSI,          /* -276 */
    (APTR)ShimFLR,                 /* -282 */
    (APTR)ShimReadExtConfigByte,   /* -288 */
    (APTR)ShimReadExtConfigWord,   /* -294 */
    (APTR)ShimReadExtConfigLong,   /* -300 */
    (APTR)ShimWriteExtConfigByte,  /* -306 */
    (APTR)ShimWriteExtConfigWord,  /* -312 */
    (APTR)ShimWriteExtConfigLong,  /* -318 */
    (APTR)ShimMaskMSI,             /* -324 */
    (APTR)ShimUnmaskMSI,           /* -330 */
    (APTR)ShimCheckSetINTxMask,    /* -336 */
    (APTR)ShimAllocIntVectors,     /* -342 */
    (APTR)ShimFreeIntVectors,      /* -348 */
    (APTR)ShimAddIntVectorServer,  /* -354 */
    (APTR)ShimRemIntVectorServer,  /* -360 */
    (APTR)ShimMaskIntVector,       /* -366 */
    (APTR)ShimUnmaskIntVector,     /* -372 */
    (APTR)ShimGetIntVectorType,    /* -378 */
#endif
    (APTR)-1,
};

static const APTR initTable[4] = {
    (APTR)sizeof(struct ShimBase),
    (APTR)funcTable,
    NULL,
    (APTR)LibInit,
};
