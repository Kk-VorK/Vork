cmake_minimum_required(VERSION 3.25)
project(vork VERSION 3.2.1 LANGUAGES CXX)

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
option(VORK_ENABLE_MATH "Enable Eigen3 math headers and visualizer support" OFF)
option(VORK_ENABLE_VISUALIZERS "Build Raylib visualizer targets (implies VORK_ENABLE_MATH)" OFF)

# Raylib visualizer targets require the optional math headers.
if(VORK_ENABLE_VISUALIZERS AND NOT VORK_ENABLE_MATH)
    message(STATUS "VORK_ENABLE_VISUALIZERS=ON: enabling VORK_ENABLE_MATH")
    set(VORK_ENABLE_MATH ON CACHE BOOL
        "Enable Eigen3 math headers and visualizer support" FORCE)
endif()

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
if(VORK_ENABLE_MATH)
    find_package(Eigen3 REQUIRED NO_MODULE)
endif()
find_package(Python3 3.13 COMPONENTS Interpreter Development REQUIRED)
find_package(pybind11 CONFIG REQUIRED)

# Full header-only math layout. Explicit entries are supplemented by a
# recursive scan so new math headers are registered automatically.
set(VORK_MATH_HEADERS
    "${CMAKE_CURRENT_SOURCE_DIR}/include/vork/math.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/include/vork/math/analysis.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/include/vork/math/fields.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/include/vork/math/fractal.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/include/vork/math/probability.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/include/vork/math/space.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/include/vork/math/time.hpp"
)
file(GLOB_RECURSE VORK_MATH_HEADERS_DISCOVERED CONFIGURE_DEPENDS
    "${CMAKE_CURRENT_SOURCE_DIR}/include/vork/math/*.hpp"
)
list(APPEND VORK_MATH_HEADERS ${VORK_MATH_HEADERS_DISCOVERED})
list(REMOVE_DUPLICATES VORK_MATH_HEADERS)
list(SORT VORK_MATH_HEADERS)

# Eukaryotic Cell headers (Layer 1 and Layer 2)
add_library(vork_headers INTERFACE)
target_include_directories(vork_headers INTERFACE
    ${CMAKE_CURRENT_SOURCE_DIR}/include
)
target_sources(vork_headers INTERFACE
    ${VORK_MATH_HEADERS}
)
if(VORK_ENABLE_MATH)
    target_link_libraries(vork_headers INTERFACE
        Eigen3::Eigen
    )
endif()
if(WIN32)
    target_link_libraries(vork_headers INTERFACE
        ws2_32
        advapi32
        bcrypt
    )
endif()

# ==============================================================================
# LAYER 1.5: Inter-node encrypted transport (vork::net)
# ==============================================================================
set(VORK_CRYPTO_BACKEND "BUILTIN" CACHE STRING "Crypto backend (BUILTIN)")
set_property(CACHE VORK_CRYPTO_BACKEND PROPERTY STRINGS BUILTIN)

if(VORK_CRYPTO_BACKEND STREQUAL "BUILTIN")
    set(VORK_NET_CRYPTO_SOURCES src/net/crypto_primitives.cpp)
    set(VORK_NET_CRYPTO_DEFINITIONS VORK_CRYPTO_BACKEND_BUILTIN=1)
else()
    message(FATAL_ERROR
        "Unsupported VORK_CRYPTO_BACKEND='${VORK_CRYPTO_BACKEND}' (available: BUILTIN)")
endif()

add_library(vork_net STATIC
    ${VORK_NET_CRYPTO_SOURCES}
    src/net/secure_channel.cpp
    src/net/node_transport.cpp
)
target_link_libraries(vork_net PUBLIC vork_headers Threads::Threads)
target_compile_definitions(vork_net PUBLIC ${VORK_NET_CRYPTO_DEFINITIONS})

# ==============================================================================
# LAYER 1.6: Encrypted cluster membership and WAL replication (vork::cluster)
# ==============================================================================
add_library(vork_cluster STATIC
    src/cluster/membership.cpp
    src/cluster/replicator.cpp
)
target_link_libraries(vork_cluster PUBLIC vork_net Threads::Threads)

# ==============================================================================
# LAYER 1.7: Verified backups, master-key vault envelopes and metrics
# ==============================================================================
add_library(vork_storage STATIC
    src/storage/backup.cpp
    src/core/metrics.cpp
)
target_link_libraries(vork_storage PUBLIC vork_net Threads::Threads)
set_target_properties(vork_storage vork_net vork_cluster PROPERTIES POSITION_INDEPENDENT_CODE ON)

set(VORK_RAYLIB_ENABLED OFF)
if(VORK_ENABLE_MATH AND VORK_ENABLE_VISUALIZERS)
    find_package(raylib QUIET)
    if(TARGET raylib)
        set(VORK_RAYLIB_ENABLED ON)
    elseif(TARGET raylib::raylib)
        set(VORK_RAYLIB_ENABLED ON)
    endif()
endif()

# ==============================================================================
# LAYER 2: Nuclear Membrane (IPC daemon and multicall CLI)
# ==============================================================================
if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/src/vorkd.cpp")
    add_executable(vorkd src/vorkd.cpp)
    target_link_libraries(vorkd PRIVATE vork_storage vork_net vork_cluster Threads::Threads)
endif()

if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/src/vork_cli.cpp")
    add_executable(vork-cli src/vork_cli.cpp)
    target_link_libraries(vork-cli PRIVATE vork_storage vork_net vork_cluster Threads::Threads)
if(VORK_RAYLIB_ENABLED)
    if(TARGET raylib)
        target_link_libraries(vork-cli PRIVATE raylib)
    elseif(TARGET raylib::raylib)
        target_link_libraries(vork-cli PRIVATE raylib::raylib)
    endif()
    target_compile_definitions(vork-cli PRIVATE VORK_ENABLE_RAYLIB=1)
endif()
if(VORK_ENABLE_MATH)
    target_compile_definitions(vork-cli PRIVATE VORK_ENABLE_MATH=1)
endif()
endif()

# ==============================================================================
# LAYER 3: Plasma Membrane (external RESP and HTTP/REST bridges)
# ==============================================================================
if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/src/redis.cpp")
    add_executable(vork-redis src/redis.cpp)
    target_link_libraries(vork-redis PRIVATE vork_storage vork_net vork_cluster Threads::Threads)
endif()

if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/src/http.cpp")
    add_executable(vork-http src/http.cpp)
    target_link_libraries(vork-http PRIVATE vork_storage vork_net vork_cluster Threads::Threads)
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
target_link_libraries(vork PRIVATE vork_storage vork_net vork_cluster Threads::Threads)
if(VORK_ENABLE_MATH)
    target_compile_definitions(vork PRIVATE VORK_ENABLE_MATH=1)
endif()

# ==============================================================================
# BINARY INSTALLATION
# ==============================================================================
install(TARGETS vorkd vork-cli vork-redis vork-http
    RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR}
)

# BusyBox-compatible aliases plus the legacy k-cli name point at vork-cli.
set(VORK_CLI_ALIASES
    k-get k-put k-del k-scan k-keys k-tables k-stats k-ping k-save
    k-config k-inspect k-overlay k-last k-cli k-visualize k-backup k-vault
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

# Portable zero-dependency SDK sources for TypeScript/JS, Go and Rust.
install(DIRECTORY
    "${CMAKE_CURRENT_SOURCE_DIR}/sdk/typescript"
    "${CMAKE_CURRENT_SOURCE_DIR}/sdk/go"
    "${CMAKE_CURRENT_SOURCE_DIR}/sdk/rust"
    DESTINATION "${CMAKE_INSTALL_DATADIR}/vork/sdk"
    PATTERN "target" EXCLUDE
    PATTERN "Cargo.lock" EXCLUDE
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
    tests/test_net.cpp
    tests/test_cluster.cpp
    tests/test_ops_backups.cpp
)
target_link_libraries(vork_tests PRIVATE vork_storage vork_net vork_cluster Threads::Threads)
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
add_test(NAME vork_net      COMMAND vork_tests net)
add_test(NAME vork_cluster  COMMAND vork_tests cluster)
set_tests_properties(vork_cluster PROPERTIES TIMEOUT 120)
add_test(NAME vork_ops_backups COMMAND vork_tests ops)
set_tests_properties(vork_ops_backups PROPERTIES TIMEOUT 180)
add_test(NAME vork_migrate
    COMMAND ${Python3_EXECUTABLE}
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/test_vork_migrate.py
        $<TARGET_FILE:vorkd>
        $<TARGET_FILE:vork-http>
)
set_tests_properties(vork_migrate PROPERTIES TIMEOUT 120)
add_test(NAME vork_sdks
    COMMAND ${Python3_EXECUTABLE}
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/test_sdks.py
        $<TARGET_FILE:vorkd>
        $<TARGET_FILE:vork-http>
)
set_tests_properties(vork_sdks PROPERTIES TIMEOUT 600)

# ==============================================================================
# OPTIONAL MATH HEADER COMPILE CHECK (requires VORK_ENABLE_MATH=ON)
# ==============================================================================
if(VORK_ENABLE_MATH)
    add_executable(vork_math_tests
        tests/test_main.cpp
        tests/test_fractal_probability.cpp
    )
    target_link_libraries(vork_math_tests PRIVATE vork_headers)
    add_test(NAME vork_math COMMAND vork_math_tests math)

    set(VORK_MATH_HEADER_CHECK_SOURCES)
    foreach(math_header IN LISTS VORK_MATH_HEADERS)
        file(RELATIVE_PATH math_header_rel
            "${CMAKE_CURRENT_SOURCE_DIR}/include" "${math_header}")
        string(MAKE_C_IDENTIFIER "${math_header_rel}" math_header_id)
        set(math_header_check
            "${CMAKE_CURRENT_BINARY_DIR}/math_header_checks/${math_header_id}.cpp")
        file(GENERATE OUTPUT "${math_header_check}"
            CONTENT "#include <${math_header_rel}>\n")
        list(APPEND VORK_MATH_HEADER_CHECK_SOURCES "${math_header_check}")
    endforeach()

    set(VORK_MATH_HEADER_CHECK_MAIN
        "${CMAKE_CURRENT_BINARY_DIR}/math_header_checks/main.cpp")
    file(GENERATE OUTPUT "${VORK_MATH_HEADER_CHECK_MAIN}"
        CONTENT "int main() { return 0; }\n")

    add_library(vork_math_headers_check_obj OBJECT
        ${VORK_MATH_HEADER_CHECK_SOURCES})
    target_link_libraries(vork_math_headers_check_obj PRIVATE vork_headers)

    add_executable(vork_math_headers_check
        ${VORK_MATH_HEADER_CHECK_MAIN}
        $<TARGET_OBJECTS:vork_math_headers_check_obj>
    )
    target_link_libraries(vork_math_headers_check PRIVATE vork_headers)
    add_test(NAME vork_math_headers COMMAND vork_math_headers_check)
endif()
