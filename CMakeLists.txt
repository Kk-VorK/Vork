cmake_minimum_required(VERSION 3.18)
project(klib VERSION 2.1.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(NOT CMAKE_BUILD_TYPE)
    set(CMAKE_BUILD_TYPE Release)
endif()

add_compile_options(-O3 -Wall -Wextra)

# 1. Cabeceras base + Eigen3 + raylib
add_library(klib_headers INTERFACE)
target_include_directories(klib_headers INTERFACE
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
    "/usr/include/eigen3"
)

find_package(Threads REQUIRED)

find_library(RAYLIB_LIB raylib)
if(RAYLIB_LIB)
    set(KLIB_RAYLIB_TARGETS ${RAYLIB_LIB} GL m pthread dl rt X11)
endif()

# 2. Demonio residente klibd (Unix Domain Socket + Multi-Bóveda + WAL .w)
if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/src/klibd.cpp")
    add_executable(klibd src/klibd.cpp)
    target_link_libraries(klibd PRIVATE klib_headers Threads::Threads)
endif()

# 3. Herramienta CLI estilo BusyBox (k-cli + symlinks k-ping, k-stats, k-get, k-put...)
if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/src/k_cli.cpp")
    add_executable(k-cli src/k_cli.cpp)
    target_link_libraries(k-cli PRIVATE klib_headers Threads::Threads)

    set(K_SYMLINKS k-ping k-stats k-tables k-keys k-put k-get k-del k-scan k-last k-save)
    foreach(SYM ${K_SYMLINKS})
        add_custom_command(TARGET k-cli POST_BUILD
            COMMAND ${CMAKE_COMMAND} -E create_symlink k-cli "${CMAKE_CURRENT_BINARY_DIR}/${SYM}"
            COMMENT "Creando alias CLI ${SYM} -> k-cli"
        )
    endforeach()
endif()

# 4. Módulos Python (pybind11)
set(PYBIND11_FINDPYTHON ON)
find_package(pybind11 CONFIG QUIET)
if(NOT pybind11_FOUND)
    execute_process(
        COMMAND python3 -m pybind11 --cmakedir
        OUTPUT_VARIABLE pybind11_DIR
        OUTPUT_STRIP_TRAILING_WHITESPACE
    )
    find_package(pybind11 CONFIG REQUIRED)
endif()

if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/py/module.cpp")
    pybind11_add_module(klib
        py/module.cpp
        py/math.cpp
        py/sys.cpp
        py/core.cpp
    )
    target_link_libraries(klib PRIVATE klib_headers Threads::Threads)
endif()

# 5. Ejecutables C++ nativos gráficos (solo si raylib está instalado)
if(KLIB_RAYLIB_TARGETS)
    if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/src/helix.cpp")
        add_executable(helix src/helix.cpp)
        target_link_libraries(helix PRIVATE klib_headers ${KLIB_RAYLIB_TARGETS})
    endif()

    if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/src/visualizer3d.cpp")
        add_executable(visor_vorcore src/visualizer3d.cpp)
        target_link_libraries(visor_vorcore PRIVATE klib_headers ${KLIB_RAYLIB_TARGETS})
    endif()
endif()
