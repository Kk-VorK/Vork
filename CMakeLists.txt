cmake_minimum_required(VERSION 3.25)
project(klib VERSION 2.9.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

include(GNUInstallDirs)

option(KLIB_ENABLE_NATIVE_OPT "Build with native CPU optimizations (-march=native)" OFF)

if(NOT CMAKE_BUILD_TYPE)
    set(CMAKE_BUILD_TYPE Release)
endif()

if(MSVC)
    add_compile_options(/W4 /permissive-)
else()
    add_compile_options(-Wall -Wextra -Wpedantic)
    add_compile_options($<$<CONFIG:Release>:-O3>)
    if(KLIB_ENABLE_NATIVE_OPT)
        include(CheckCXXCompilerFlag)
        check_cxx_compiler_flag("-march=native" KLIB_HAS_MARCH_NATIVE)
        if(KLIB_HAS_MARCH_NATIVE)
            add_compile_options($<$<CONFIG:Release>:-march=native>)
        endif()
    endif()
endif()

find_package(Threads REQUIRED)
find_package(Eigen3 3.4 REQUIRED NO_MODULE)
find_package(Python3 3.13 COMPONENTS Interpreter Development REQUIRED)
find_package(pybind11 CONFIG REQUIRED)

# Eukaryotic Cell headers (Layer 1 and Layer 2)
add_library(klib_headers INTERFACE)
target_include_directories(klib_headers INTERFACE
    ${CMAKE_CURRENT_SOURCE_DIR}/include
)
target_link_libraries(klib_headers INTERFACE
    Eigen3::Eigen
)
if(WIN32)
    target_link_libraries(klib_headers INTERFACE
        ws2_32
        advapi32
        bcrypt
    )
endif()

# ==============================================================================
# LAYER 2: Nuclear Membrane (IPC daemon and multicall CLI)
# ==============================================================================
if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/src/klibd.cpp")
    add_executable(klibd src/klibd.cpp)
    target_link_libraries(klibd PRIVATE klib_headers Threads::Threads)
endif()

if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/src/k_cli.cpp")
    add_executable(k-cli src/k_cli.cpp)
    target_link_libraries(k-cli PRIVATE klib_headers Threads::Threads)
endif()

# ==============================================================================
# LAYER 3: Plasma Membrane (external RESP and HTTP/REST bridges)
# ==============================================================================
if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/src/redis.cpp")
    add_executable(klib-redis src/redis.cpp)
    target_link_libraries(klib-redis PRIVATE klib_headers Threads::Threads)
endif()

if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/src/http.cpp")
    add_executable(klib-http src/http.cpp)
    target_link_libraries(klib-http PRIVATE klib_headers Threads::Threads)
endif()

# ==============================================================================
# PYTHON 3.13 BINDINGS (Single module instance)
# ==============================================================================
pybind11_add_module(klib MODULE
    py/module.cpp
    py/core.cpp
    py/math.cpp
    py/sys.cpp
)
target_link_libraries(klib PRIVATE klib_headers Threads::Threads)

# ==============================================================================
# BINARY INSTALLATION
# ==============================================================================
install(TARGETS klibd k-cli klib-redis klib-http
    RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR}
)
# ==============================================================================
# NATIVE MODULE AND PYTHON SDK INSTALLATION (klib_sdk package)
# ==============================================================================
install(TARGETS klib
    LIBRARY DESTINATION ${Python3_SITEARCH}
    RUNTIME DESTINATION ${Python3_SITEARCH}
)

# Installed as the klib_sdk package to avoid shadowing the native klib.so module
# (on Debian Python3_SITEARCH and Python3_SITELIB are the same).
install(DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}/sdk/python/"
    DESTINATION "${Python3_SITELIB}/klib_sdk"
    FILES_MATCHING PATTERN "*.py"
)

# ==============================================================================
# CTest UNIT TESTS (C++23, custom runner with no external dependencies)
# ==============================================================================
enable_testing()
add_executable(klib_tests
    tests/test_main.cpp
    tests/test_vor.cpp
    tests/test_vordb.cpp
    tests/test_wal.cpp
    tests/test_vault.cpp
    tests/test_config.cpp
    tests/test_inspector.cpp
    tests/test_integration.cpp
    tests/test_routing.cpp
    tests/test_overlay.cpp
    tests/test_security.cpp
    tests/test_platform.cpp
)
target_link_libraries(klib_tests PRIVATE klib_headers Threads::Threads)
target_compile_definitions(klib_tests PRIVATE
    KLIB_BIN_KLIBD="$<TARGET_FILE:klibd>"
    KLIB_BIN_KCLI="$<TARGET_FILE:k-cli>"
    KLIB_BIN_KHTTP="$<TARGET_FILE:klib-http>"
    KLIB_BIN_KREDIS="$<TARGET_FILE:klib-redis>"
)
add_test(NAME klib_vor      COMMAND klib_tests vor)
add_test(NAME klib_vordb    COMMAND klib_tests vordb)
add_test(NAME klib_wal      COMMAND klib_tests wal)
add_test(NAME klib_vault    COMMAND klib_tests vault)
add_test(NAME klib_config   COMMAND klib_tests config)
add_test(NAME klib_inspector COMMAND klib_tests inspector)
add_test(NAME klib_ipc      COMMAND klib_tests ipc)
add_test(NAME klib_routing  COMMAND klib_tests routing)
add_test(NAME klib_overlay  COMMAND klib_tests overlay)
add_test(NAME klib_http     COMMAND klib_tests http)
add_test(NAME klib_security COMMAND klib_tests security)
add_test(NAME klib_platform COMMAND klib_tests platform)
add_test(NAME klib_migrate
    COMMAND ${Python3_EXECUTABLE}
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/test_klib_migrate.py
        $<TARGET_FILE:klibd>
        $<TARGET_FILE:klib-http>
)
set_tests_properties(klib_migrate PROPERTIES TIMEOUT 120)
