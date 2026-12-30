cmake_minimum_required(VERSION 3.14.0)
project(pcie.library VERSION ${CMAKE_PROJECT_VERSION})

# Version string
string(TIMESTAMP CURRENT_DATE "(%d.%m.%Y)")
if(EMU68_BUILD_STAMP)   # local-build marker from the stack's build.sh; empty in releases
    string(APPEND CURRENT_DATE " ${EMU68_BUILD_STAMP}")
endif()
set(VERSTRING "$VER: ${PROJECT_NAME} ${PROJECT_VERSION_MAJOR}.${PROJECT_VERSION_MINOR} ${CURRENT_DATE}")
string(REGEX REPLACE "\\.library$" "" LIBRARY_BASENAME "${PROJECT_NAME}")

# Dependencies
find_package(InterruptLibrary 2.1 CONFIG REQUIRED) # headers only: the library is in Emu68's ROM
find_package(Emu68Common 3.0 CONFIG REQUIRED) # 3.0: the major version; 2.5: be32(), __be32; 2.1: emu68_sfd_headers()

# SFD -> clib/inline/pragmas/proto headers (emu68-common's emu68_sfd_headers)
set(PCIE_GENERATED_INCLUDE_DIR ${CMAKE_CURRENT_BINARY_DIR}/generated/include
    CACHE INTERNAL "generated SFD headers of this repo")
emu68_sfd_headers(pcie_library_sfd_headers ALL
    OUTPUT_DIR ${PCIE_GENERATED_INCLUDE_DIR}
    SFD ${CMAKE_SOURCE_DIR}/sfd/pcie.sfd
        ${CMAKE_SOURCE_DIR}/sfd/pcihostbridge.sfd   # the library's calls into a host-bridge module
)

# Compile definitions and options
add_compile_definitions(
    PRIVATE
        LIBRARY_IDSTRING="${VERSTRING}"
        LIBRARY_VERSION=${PROJECT_VERSION_MAJOR}
        LIBRARY_REVISION=${PROJECT_VERSION_MINOR}
        LIBRARY_NAME="${PROJECT_NAME}"
)

# CPU/FPU/frame-pointer flags come from the stack toolchain (cmake/toolchain.cmake,
# knobs M68K_CPU / M68K_FPU) and must not be repeated here: a hardcoded -m68040 is
# emitted after CMAKE_C_FLAGS and would silently override M68K_CPU.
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

# Debug-output backend defines (EMU68_DEBUG_BACKEND, see emu68-common).
emu68_debug_definitions()

add_link_options(
    -nostdlib
    -nostartfiles
    -Wall
    -Wextra
    -s
)

# Source files
file(GLOB pcie_core_sources CONFIGURE_DEPENDS ${CMAKE_SOURCE_DIR}/pcie/src/*.c)

# Targets
add_library(pcie_headers INTERFACE)

add_executable(pcie_library
    src/pcie_main.c
    src/pcie_find.c
    src/pcie_board.c
    src/pcie_irq.c
    src/pcie_io.c
    src/pcie_mem.c
    ${pcie_core_sources}
)

# These run once, while a bus is scanned, and no Pi needs them: small rather than fast,
# as the library also goes into Kickstart ROMs. It saves 4 KB.
set_source_files_properties(
    ${CMAKE_SOURCE_DIR}/pcie/src/pci_bridge.c
    ${CMAKE_SOURCE_DIR}/pcie/src/pci_keep.c
    ${CMAKE_SOURCE_DIR}/pcie/src/pci_tree.c
    PROPERTIES COMPILE_OPTIONS -Os
)

target_include_directories(pcie_headers
    INTERFACE
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
        $<BUILD_INTERFACE:${PCIE_GENERATED_INCLUDE_DIR}>
        $<INSTALL_INTERFACE:include>
)

# Both pcie/include/pci.h and libraries/openpci.h define the same PCI config-space
# constants with semantically identical but syntactically different values.
# Mark both include roots as SYSTEM to suppress the resulting redefinition warnings.
target_include_directories(pcie_library SYSTEM
    PRIVATE
        ${CMAKE_SOURCE_DIR}/pcie/include
        ${CMAKE_CURRENT_SOURCE_DIR}/include
)

target_include_directories(pcie_library
    PRIVATE
        ${CMAKE_SOURCE_DIR}/hostbridge/include      # libraries/pcihostbridge.h
        ${CMAKE_SOURCE_DIR}/hostbridge/support      # pci_dt.h
        ${PCIE_GENERATED_INCLUDE_DIR}
)

add_dependencies(pcie_library pcie_library_sfd_headers)
add_dependencies(pcie_headers pcie_library_sfd_headers)

target_link_libraries(pcie_library
    PRIVATE
        Emu68Common::common
        InterruptLibrary::interrupt_headers    # pci_msg.c: message interrupts received outside the bridge
        gcc
)

# ROM-able: no writable .data/.bss may sneak in, whichever debug backend is built.
# Layout contract (entry at offset 0, RT_ENDSKIP, no writable sections) belongs to the
# linker, not to source order -- see Emu68CommonModuleLayout.cmake.
emu68_module_layout(pcie_library)

# The library has no interrupt server of its own: those are the host-bridge modules'.
emu68_enable_lto(pcie_library)

set_target_properties(pcie_library PROPERTIES
    OUTPUT_NAME pcie
    SUFFIX ".library"
)

# Install headers
install(
    DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR}/include/
    DESTINATION include
    PATTERN "pcie_private.h" EXCLUDE
)

install(
    DIRECTORY ${PCIE_GENERATED_INCLUDE_DIR}/
    DESTINATION include
)

# Install targets
install(
    TARGETS pcie_headers pcie_library
    EXPORT Emu68PCIeTargets
    RUNTIME DESTINATION LIBS
)

install(
    EXPORT Emu68PCIeTargets
    NAMESPACE Emu68PCIe::
    FILE Emu68PCIeTargets.cmake
    DESTINATION lib/cmake/Emu68PCIe
)

# CMake package config
include(CMakePackageConfigHelpers)

configure_package_config_file(
    ${CMAKE_SOURCE_DIR}/cmake/Emu68PCIeConfig.cmake.in
    ${CMAKE_CURRENT_BINARY_DIR}/Emu68PCIeConfig.cmake
    INSTALL_DESTINATION lib/cmake/Emu68PCIe
)

write_basic_package_version_file(
    ${CMAKE_CURRENT_BINARY_DIR}/Emu68PCIeConfigVersion.cmake
    VERSION ${PROJECT_VERSION}
    COMPATIBILITY SameMajorVersion
)

install(
    FILES
        ${CMAKE_CURRENT_BINARY_DIR}/Emu68PCIeConfig.cmake
        ${CMAKE_CURRENT_BINARY_DIR}/Emu68PCIeConfigVersion.cmake
    DESTINATION lib/cmake/Emu68PCIe
)
