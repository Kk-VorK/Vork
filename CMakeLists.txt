cmake_minimum_required(VERSION 3.18)
project(klib VERSION 1.0.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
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

find_library(RAYLIB_LIB raylib)
if(RAYLIB_LIB)
    set(KLIB_RAYLIB_TARGETS ${RAYLIB_LIB} GL m pthread dl rt X11)
endif()

# 2. Módulos Python (pybind11)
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

if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/py/core_bindings.cpp")
    pybind11_add_module(klib_core py/core_bindings.cpp)
    target_link_libraries(klib_core PRIVATE klib_headers)
endif()

if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/py/math_bindings.cpp")
    pybind11_add_module(klib_math py/math_bindings.cpp)
    target_link_libraries(klib_math PRIVATE klib_headers)
endif()

if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/py/sys_bindings.cpp")
    pybind11_add_module(klib_sys py/sys_bindings.cpp)
    target_link_libraries(klib_sys PRIVATE klib_headers)
endif()

# 3. Ejecutables C++ nativos (solo si raylib está instalado)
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
