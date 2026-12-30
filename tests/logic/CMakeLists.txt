# The logic tier's programs, run under vamos on the host (emu68-common's
# emu68_logic_program()). Each includes the source under test, so its static functions are in
# reach. No debug definitions here: nothing answers at the debug port under vamos.
find_package(Emu68Common 3.0 CONFIG REQUIRED)
find_package(GIC400 1.3 CONFIG REQUIRED)
find_package(InterruptLibrary 2.1 CONFIG REQUIRED)

# LogicBridge: what the BCM2711's module, and the code both modules share, read from the tree.
emu68_logic_program(LogicBridge
    SOURCES bridge.c describe.c lines.c ${PROJECT_SOURCE_DIR}/hostbridge/brcmstb/brcmstb.c
            ${PROJECT_SOURCE_DIR}/hostbridge/brcmstb/brcmstb_irq.c
            ${PROJECT_SOURCE_DIR}/hostbridge/brcmstb/brcmstb_windows.c ${PROJECT_SOURCE_DIR}/hostbridge/support/pci_dt.c
    INCLUDES ${PROJECT_SOURCE_DIR} ${CMAKE_CURRENT_SOURCE_DIR}
             ${PROJECT_SOURCE_DIR}/hostbridge/bcm2711 ${PROJECT_SOURCE_DIR}/hostbridge/brcmstb
             ${PROJECT_SOURCE_DIR}/hostbridge/support ${PROJECT_SOURCE_DIR}/hostbridge/include
             ${PROJECT_SOURCE_DIR}/pcie.library/include ${PCIE_GENERATED_INCLUDE_DIR}
    LIBRARIES GIC400::gic400_headers InterruptLibrary::interrupt_headers
    OPTIONS ${PCIE_TEST_WARNINGS})

# LogicBridge2712: what the BCM2712's module reads from the tree.
emu68_logic_program(LogicBridge2712
    SOURCES bridge2712.c describe.c lines.c ${PROJECT_SOURCE_DIR}/hostbridge/brcmstb/brcmstb.c
            ${PROJECT_SOURCE_DIR}/hostbridge/brcmstb/brcmstb_irq.c
            ${PROJECT_SOURCE_DIR}/hostbridge/brcmstb/brcmstb_windows.c ${PROJECT_SOURCE_DIR}/hostbridge/support/pci_dt.c
    INCLUDES ${PROJECT_SOURCE_DIR} ${CMAKE_CURRENT_SOURCE_DIR}
             ${PROJECT_SOURCE_DIR}/hostbridge/bcm2712 ${PROJECT_SOURCE_DIR}/hostbridge/brcmstb
             ${PROJECT_SOURCE_DIR}/hostbridge/support ${PROJECT_SOURCE_DIR}/hostbridge/include
             ${PROJECT_SOURCE_DIR}/pcie.library/include ${PCIE_GENERATED_INCLUDE_DIR}
    LIBRARIES GIC400::gic400_headers InterruptLibrary::interrupt_headers
    OPTIONS ${PCIE_TEST_WARNINGS})

# LogicCore: pcie.library's search for bridges, its regions, tags and address translation.
file(GLOB pcie_core_sources CONFIGURE_DEPENDS ${PROJECT_SOURCE_DIR}/pcie/src/*.c)
emu68_logic_program(LogicCore
    SOURCES core.c ${pcie_core_sources}
            ${PROJECT_SOURCE_DIR}/pcie.library/src/pcie_board.c ${PROJECT_SOURCE_DIR}/pcie.library/src/pcie_find.c
            ${PROJECT_SOURCE_DIR}/pcie.library/src/pcie_io.c ${PROJECT_SOURCE_DIR}/pcie.library/src/pcie_irq.c
            ${PROJECT_SOURCE_DIR}/pcie.library/src/pcie_mem.c
    INCLUDES ${PROJECT_SOURCE_DIR} ${PROJECT_SOURCE_DIR}/hostbridge/include
             ${PROJECT_SOURCE_DIR}/hostbridge/support ${PCIE_GENERATED_INCLUDE_DIR}
    LIBRARIES InterruptLibrary::interrupt_headers
    OPTIONS ${PCIE_TEST_WARNINGS})
# As in pcie.library/CMakeLists.txt: two of its headers define the same constants
target_include_directories(LogicCore SYSTEM PRIVATE
    ${PROJECT_SOURCE_DIR}/pcie/include ${PROJECT_SOURCE_DIR}/pcie.library/include)

foreach(program LogicBridge LogicBridge2712 LogicCore)
    add_dependencies(${program} pcie_library_sfd_headers)
endforeach()
