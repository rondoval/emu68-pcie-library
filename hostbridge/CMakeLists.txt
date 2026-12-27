cmake_minimum_required(VERSION 3.14.0)
project(pcie-hostbridges VERSION ${CMAKE_PROJECT_VERSION})

# Host-bridge modules: one AmigaOS library per SoC, "<name>.hostbridge", where <name> is
# the node's device-tree "compatible" string without its vendor prefix.  pcie.library
# opens them by that name and calls them through sfd/pcihostbridge.sfd.

string(TIMESTAMP CURRENT_DATE "(%d.%m.%Y)")
if(EMU68_BUILD_STAMP)   # local-build marker from the stack's build.sh; empty in releases
    string(APPEND CURRENT_DATE " ${EMU68_BUILD_STAMP}")
endif()

find_package(Emu68Common 3.0 CONFIG REQUIRED)
find_package(GIC400 1.3 CONFIG REQUIRED)
find_package(InterruptLibrary 2.1 CONFIG REQUIRED) # headers only; 2.1: the final offsets of its calls

# CPU/FPU/frame-pointer flags come from the stack toolchain; see bcmpcie.library.
add_compile_options(
    -O3
    -ffreestanding
    -Wall
    -Wextra
    -Wconversion
    -Wsign-conversion
    -Wshadow
    -Wmissing-prototypes
    -Wstrict-prototypes
)
emu68_debug_definitions()
add_link_options(
    -nostdlib
    -nostartfiles
    -Wall
    -Wextra
    -s
)

# brcm_hostbridge(<soc>) - bcm<soc>-pcie.hostbridge: the shared Broadcom STB bridge code
# (brcmstb/) compiled with that SoC's file and its brcm_soc.h.  The sources are compiled
# per module, not shared as a static library, so that LTO folds the SoC's constant
# configuration into them and neither binary carries the other's code.
function(brcm_hostbridge soc)
    set(target ${soc}_pcie_hostbridge)
    set(name "${soc}-pcie.hostbridge")

    add_executable(${target}
        brcmstb/brcmstb_lib.c       # first: the resident
        brcmstb/brcmstb.c
        brcmstb/brcmstb_irq.c
        brcmstb/brcmstb_windows.c
        ${soc}/${soc}.c
        support/pci_dt.c
    )
    target_compile_definitions(${target}
        PRIVATE
            LIBRARY_NAME="${name}"
            LIBRARY_IDSTRING="$VER: ${name} ${PROJECT_VERSION_MAJOR}.${PROJECT_VERSION_MINOR} ${CURRENT_DATE}"
            LIBRARY_VERSION=${PROJECT_VERSION_MAJOR}
            LIBRARY_REVISION=${PROJECT_VERSION_MINOR}
    )
    target_include_directories(${target}
        PRIVATE
            ${CMAKE_CURRENT_SOURCE_DIR}/${soc}
            ${CMAKE_CURRENT_SOURCE_DIR}/brcmstb
            ${CMAKE_CURRENT_SOURCE_DIR}/support
            ${CMAKE_CURRENT_SOURCE_DIR}/include
            ${CMAKE_SOURCE_DIR}/pcie.library/include     # libraries/pci_constants.h
            ${PCIE_GENERATED_INCLUDE_DIR}
    )
    add_dependencies(${target} pcie_library_sfd_headers)
    target_link_libraries(${target}
        PRIVATE
            Emu68Common::common
            GIC400::gic400_headers
            InterruptLibrary::interrupt_headers
            gcc
    )

    # ROM-able, and its interrupt server must answer with the Z flag: see bcmpcie.library.
    emu68_module_layout(${target})
    emu68_enable_lto(${target})
    emu68_isr_z_check(${target} SERVERS brcm_msi_demux_isr)

    set_target_properties(${target} PROPERTIES
        OUTPUT_NAME "${soc}-pcie"
        SUFFIX ".hostbridge"
    )
    install(TARGETS ${target} RUNTIME DESTINATION LIBS)
endfunction()

brcm_hostbridge(bcm2711)
brcm_hostbridge(bcm2712)

install(
    DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR}/include/
    DESTINATION include
)
