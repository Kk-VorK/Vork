cmake_minimum_required(VERSION 3.25)
project(klib VERSION 2.5.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

include(GNUInstallDirs)

option(KLIB_ENABLE_NATIVE_OPT "Compilar con optimizaciones nativas de la CPU (-march=native)" OFF)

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

# Cabeceras de la Célula Eucariota (Capa 1 y Capa 2)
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
# CAPA 2: Membrana Nuclear (Demonio IPC y CLI multicall)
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
# CAPA 3: Membrana Plasmática (Puentes externos RESP y HTTP/REST)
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
# BINDINGS PYTHON 3.13 (Única instancia del módulo)
# ==============================================================================
pybind11_add_module(klib MODULE
    py/module.cpp
    py/core.cpp
    py/math.cpp
    py/sys.cpp
)
target_link_libraries(klib PRIVATE klib_headers Threads::Threads)

# ==============================================================================
# INSTALACIÓN DE BINARIOS
# ==============================================================================
install(TARGETS klibd k-cli klib-redis klib-http
    RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR}
)
# ==============================================================================
# INSTALACIÓN DE MÓDULO NATIVO Y SDK PYTHON (paquete klib_sdk)
# ==============================================================================
install(TARGETS klib
    LIBRARY DESTINATION ${Python3_SITEARCH}
    RUNTIME DESTINATION ${Python3_SITEARCH}
)

# Se instala como paquete klib_sdk para no sombrear el módulo nativo klib.so
# (en Debian Python3_SITEARCH y Python3_SITELIB coinciden).
install(DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}/sdk/python/"
    DESTINATION "${Python3_SITELIB}/klib_sdk"
    FILES_MATCHING PATTERN "*.py"
)

# ==============================================================================
# PRUEBAS UNITARIAS CTest (C++23, runner propio sin dependencias externas)
# ==============================================================================
enable_testing()
add_executable(klib_tests
    tests/test_main.cpp
    tests/test_vor.cpp
    tests/test_vordb.cpp
    tests/test_wal.cpp
    tests/test_vault.cpp
    tests/test_integration.cpp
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
add_test(NAME klib_ipc      COMMAND klib_tests ipc)
add_test(NAME klib_http     COMMAND klib_tests http)
add_test(NAME klib_security COMMAND klib_tests security)
add_test(NAME klib_platform COMMAND klib_tests platform)
