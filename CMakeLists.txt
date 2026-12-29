cmake_minimum_required(VERSION 3.25)
project(vork VERSION 2.10.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

include(GNUInstallDirs)

set(VORK_ENABLE_NATIVE_OPT_DEFAULT OFF)
if(DEFINED KLIB_ENABLE_NATIVE_OPT)
    message(DEPRECATION "KLIB_ENABLE_NATIVE_OPT is deprecated; use VORK_ENABLE_NATIVE_OPT")
    set(VORK_ENABLE_NATIVE_OPT_DEFAULT "${KLIB_ENABLE_NATIVE_OPT}")
endif()
option(VORK_ENABLE_NATIVE_OPT "Build with native CPU optimizations (-march=native)" ${VORK_ENABLE_NATIVE_OPT_DEFAULT})

if(NOT CMAKE_BUILD_TYPE)
    set(CMAKE_BUILD_TYPE Release)
endif()

if(MSVC)
    add_compile_options(/W4 /permissive-)
else()
    add_compile_options(-Wall -Wextra -Wpedantic)
    add_compile_options($<$<CONFIG:Release>:-O3>)
    if(VORK_ENABLE_NATIVE_OPT)
        include(CheckCXXCompilerFlag)
        check_cxx_compiler_flag("-march=native" VORK_HAS_MARCH_NATIVE)
        if(VORK_HAS_MARCH_NATIVE)
            add_compile_options($<$<CONFIG:Release>:-march=native>)
        endif()
    endif()
endif()

find_package(Threads REQUIRED)
find_package(Eigen3 3.4 REQUIRED NO_MODULE)
find_package(Python3 3.13 COMPONENTS Interpreter Development REQUIRED)
find_package(pybind11 CONFIG REQUIRED)

# Eukaryotic Cell headers (Layer 1 and Layer 2)
add_library(vork_headers INTERFACE)
target_include_directories(vork_headers INTERFACE
    ${CMAKE_CURRENT_SOURCE_DIR}/include
)
target_link_libraries(vork_headers INTERFACE
    Eigen3::Eigen
)
if(WIN32)
    target_link_libraries(vork_headers INTERFACE
        ws2_32
        advapi32
        bcrypt
    )
endif()

# ==============================================================================
# LAYER 2: Nuclear Membrane (IPC daemon and multicall CLI)
# ==============================================================================
if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/src/vorkd.cpp")
    add_executable(vorkd src/vorkd.cpp)
    target_link_libraries(vorkd PRIVATE vork_headers Threads::Threads)
endif()

if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/src/vork_cli.cpp")
    add_executable(vork-cli src/vork_cli.cpp)
    target_link_libraries(vork-cli PRIVATE vork_headers Threads::Threads)
endif()

# ==============================================================================
# LAYER 3: Plasma Membrane (external RESP and HTTP/REST bridges)
# ==============================================================================
if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/src/redis.cpp")
    add_executable(vork-redis src/redis.cpp)
    target_link_libraries(vork-redis PRIVATE vork_headers Threads::Threads)
endif()

if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/src/http.cpp")
    add_executable(vork-http src/http.cpp)
    target_link_libraries(vork-http PRIVATE vork_headers Threads::Threads)
endif()

# ==============================================================================
# PYTHON 3.13 BINDINGS (Single module instance)
# ==============================================================================
pybind11_add_module(vork MODULE
    py/module.cpp
    py/core.cpp
    py/math.cpp
    py/sys.cpp
)
target_link_libraries(vork PRIVATE vork_headers Threads::Threads)

# ==============================================================================
# BINARY INSTALLATION
# ==============================================================================
install(TARGETS vorkd vork-cli vork-redis vork-http
    RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR}
)

# BusyBox-compatible aliases plus the legacy k-cli name point at vork-cli.
set(VORK_CLI_ALIASES
    k-get k-put k-del k-scan k-keys k-tables k-stats k-ping k-save
    k-config k-inspect k-overlay k-last k-cli
)
foreach(alias IN LISTS VORK_CLI_ALIASES)
    install(CODE "
        execute_process(COMMAND \"\${CMAKE_COMMAND}\" -E create_symlink
            vork-cli \"\$ENV{DESTDIR}\${CMAKE_INSTALL_PREFIX}/${CMAKE_INSTALL_BINDIR}/${alias}\")
    ")
endforeach()

# ==============================================================================
# NATIVE MODULE AND PYTHON SDK INSTALLATION (vork_sdk package)
# ==============================================================================
install(TARGETS vork
    LIBRARY DESTINATION ${Python3_SITEARCH}
    RUNTIME DESTINATION ${Python3_SITEARCH}
)

# Installed as the vork_sdk package to avoid shadowing the native vork.so module
# (on Debian Python3_SITEARCH and Python3_SITELIB are the same).
install(DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}/sdk/python/"
    DESTINATION "${Python3_SITELIB}/vork_sdk"
    FILES_MATCHING PATTERN "*.py"
)

# Deprecated compatibility package for existing klib_sdk imports.
install(DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}/sdk/legacy/klib_sdk/"
    DESTINATION "${Python3_SITELIB}/klib_sdk"
    FILES_MATCHING PATTERN "*.py"
)

# ==============================================================================
# CTest UNIT TESTS (C++23, custom runner with no external dependencies)
# ==============================================================================
enable_testing()
add_executable(vork_tests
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
target_link_libraries(vork_tests PRIVATE vork_headers Threads::Threads)
target_compile_definitions(vork_tests PRIVATE
    VORK_BIN_VORKD="$<TARGET_FILE:vorkd>"
    VORK_BIN_VORK_CLI="$<TARGET_FILE:vork-cli>"
    VORK_BIN_VORK_HTTP="$<TARGET_FILE:vork-http>"
    VORK_BIN_VORK_REDIS="$<TARGET_FILE:vork-redis>"
)
add_test(NAME vork_vor      COMMAND vork_tests vor)
add_test(NAME vork_vordb    COMMAND vork_tests vordb)
add_test(NAME vork_wal      COMMAND vork_tests wal)
add_test(NAME vork_vault    COMMAND vork_tests vault)
add_test(NAME vork_config   COMMAND vork_tests config)
add_test(NAME vork_inspector COMMAND vork_tests inspector)
add_test(NAME vork_ipc      COMMAND vork_tests ipc)
add_test(NAME vork_routing  COMMAND vork_tests routing)
add_test(NAME vork_overlay  COMMAND vork_tests overlay)
add_test(NAME vork_http     COMMAND vork_tests http)
add_test(NAME vork_security COMMAND vork_tests security)
add_test(NAME vork_platform COMMAND vork_tests platform)
add_test(NAME vork_migrate
    COMMAND ${Python3_EXECUTABLE}
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/test_vork_migrate.py
        $<TARGET_FILE:vorkd>
        $<TARGET_FILE:vork-http>
)
set_tests_properties(vork_migrate PROPERTIES TIMEOUT 120)
