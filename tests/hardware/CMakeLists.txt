# The Pi 5's host-bridge module with a firmware's part added (firmware2712.c). Built like the
# modules in hostbridge/, and never installed: the test copies it to LIBS: by hand.
find_package(Emu68Common 3.0 CONFIG REQUIRED)
find_package(GIC400 1.3 CONFIG REQUIRED)
find_package(InterruptLibrary 2.1 CONFIG REQUIRED)

emu68_debug_definitions()

set(HOSTBRIDGE ${PROJECT_SOURCE_DIR}/hostbridge)

add_executable(firmware2712
    firmware2712.c      # first: the resident
    ${HOSTBRIDGE}/brcmstb/brcmstb.c
    ${HOSTBRIDGE}/brcmstb/brcmstb_irq.c
    ${HOSTBRIDGE}/brcmstb/brcmstb_windows.c
    ${HOSTBRIDGE}/bcm2712/bcm2712.c
    ${HOSTBRIDGE}/support/pci_dt.c
)
target_compile_options(firmware2712 PRIVATE -O3 -ffreestanding ${PCIE_TEST_WARNINGS})
target_compile_definitions(firmware2712
    PRIVATE
        LIBRARY_NAME="bcm2712-pcie.hostbridge"
        LIBRARY_IDSTRING="$VER: bcm2712-pcie.hostbridge ${PROJECT_VERSION_MAJOR}.${PROJECT_VERSION_MINOR} test: plays the firmware"
        LIBRARY_VERSION=${PROJECT_VERSION_MAJOR}
        LIBRARY_REVISION=${PROJECT_VERSION_MINOR}
)
target_include_directories(firmware2712
    PRIVATE
        ${PROJECT_SOURCE_DIR}
        ${HOSTBRIDGE}/bcm2712
        ${HOSTBRIDGE}/brcmstb
        ${HOSTBRIDGE}/support
        ${HOSTBRIDGE}/include
        ${PROJECT_SOURCE_DIR}/pcie.library/include
        ${PCIE_GENERATED_INCLUDE_DIR}
)
add_dependencies(firmware2712 pcie_library_sfd_headers)
target_link_libraries(firmware2712
    PRIVATE
        Emu68Common::common
        GIC400::gic400_headers
        InterruptLibrary::interrupt_headers
        gcc
)
target_link_options(firmware2712 PRIVATE -nostdlib -nostartfiles -s)
emu68_module_layout(firmware2712)
emu68_enable_lto(firmware2712)
set_target_properties(firmware2712 PROPERTIES OUTPUT_NAME "bcm2712-pcie-firmware" SUFFIX ".hostbridge")
