# The suite's programs (tests/README.md), built with the library and never installed.
set(PCIE_TEST_WARNINGS -Wall -Wextra -Wconversion -Wsign-conversion -Wshadow -Wmissing-prototypes
    -Wstrict-prototypes)

add_subdirectory(logic)
add_subdirectory(hardware)
