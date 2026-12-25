cmake_minimum_required(VERSION 3.14.0)
project(emu68-pcie-library VERSION 3.0)

# Dependencies
find_package(Emu68Common 3.0 REQUIRED) # 3.0: the major version; 2.5: be32(), __be32; 2.1: emu68_sfd_headers()
find_package(GIC400 1.3 REQUIRED) # the host-bridge modules

# Set default install prefix to ./install subdirectory
if(CMAKE_INSTALL_PREFIX_INITIALIZED_TO_DEFAULT)
    set(CMAKE_INSTALL_PREFIX "${CMAKE_SOURCE_DIR}/install" CACHE PATH "Install path" FORCE)
endif()

# Subdirectories
add_subdirectory(pcie.library)
add_subdirectory(hostbridge)
add_subdirectory(compat)
add_subdirectory(lspci)
add_subdirectory(tests)
