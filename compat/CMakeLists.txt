cmake_minimum_required(VERSION 3.14.0)
# The version here is openpci.library's: it keeps the version line of the library it
# stands in for, and the stack's CMakeLists.txt reads it from this line.
project(pcie-compat VERSION 45.14 LANGUAGES C ASM)

# Forwarding shims: pcie.library under the names older programs open.  One source
# (src/shim_main.c, src/shim_trampolines.S), built once per name.

string(TIMESTAMP CURRENT_DATE "(%d.%m.%Y)")
if(EMU68_BUILD_STAMP)   # local-build marker from the stack's build.sh; empty in releases
    string(APPEND CURRENT_DATE " ${EMU68_BUILD_STAMP}")
endif()

# CPU/FPU/frame-pointer flags come from the stack toolchain (cmake/toolchain.cmake,
# knobs M68K_CPU / M68K_FPU) and must not be repeated here: a hardcoded -m68040 is
# emitted after CMAKE_C_FLAGS and would silently override M68K_CPU.
add_compile_options(
    -Os
    -ffreestanding
    -Wall
    -Wextra
    -Wconversion
    -Wsign-conversion
    -Wshadow
    -Wmissing-prototypes
    -Wstrict-prototypes
)
add_link_options(
    -nostdlib
    -nostartfiles
    -Wall
    -Wextra
    -s
)

# pcie_shim(<name> <version> <revision> [PCIE_EXTENSIONS]) - <name>.library.
# PCIE_EXTENSIONS forwards pcie.library's own calls too (LVO -258 and beyond), which
# the original openpci.library never had.
function(pcie_shim name version revision)
    cmake_parse_arguments(ARG "PCIE_EXTENSIONS" "" "" ${ARGN})
    set(target ${name}_library)

    add_executable(${target}
        src/shim_main.c
        src/shim_trampolines.S
    )
    target_compile_definitions(${target}
        PRIVATE
            LIBRARY_NAME="${name}.library"
            LIBRARY_IDSTRING="$VER: ${name}.library ${version}.${revision} ${CURRENT_DATE}"
            LIBRARY_VERSION=${version}
            LIBRARY_REVISION=${revision}
            $<$<BOOL:${ARG_PCIE_EXTENSIONS}>:SHIM_PCIE_EXTENSIONS>
    )
    target_link_libraries(${target} PRIVATE gcc)
    set_target_properties(${target} PROPERTIES
        OUTPUT_NAME ${name}
        SUFFIX ".library"
    )
    # Layout contract (entry at offset 0, RT_ENDSKIP, no writable sections) belongs to
    # the linker, not to source order -- see Emu68CommonModuleLayout.cmake.
    emu68_module_layout(${target})
    install(TARGETS ${target} RUNTIME DESTINATION LIBS)
endfunction()

pcie_shim(openpci ${PROJECT_VERSION_MAJOR} ${PROJECT_VERSION_MINOR})
# bcmpcie.library carries pcie.library's version, so that a program asking for 2 gets it.
pcie_shim(bcmpcie ${CMAKE_PROJECT_VERSION_MAJOR} ${CMAKE_PROJECT_VERSION_MINOR} PCIE_EXTENSIONS)
