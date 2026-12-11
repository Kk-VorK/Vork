cmake_minimum_required(VERSION 3.16)
project(raspi_monitor VERSION 0.1.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

add_compile_options(-Wall -Wextra -Wpedantic)

find_package(Eigen3 REQUIRED)

# 1. Objetivo C++ puro (CLI + Análisis)
add_executable(monitor_cli src/main.cpp)
target_include_directories(monitor_cli PRIVATE include)
target_link_libraries(monitor_cli PRIVATE Eigen3::Eigen)

# 2. Objetivo Python (pybind11)
find_package(pybind11 CONFIG REQUIRED)

# Módulo Python 1: Telemetría y Tiempo (ligero, sin Eigen)
pybind11_add_module(klib_sys py/sys_bindings.cpp)
target_include_directories(klib_sys PRIVATE include)

# Módulo Python 2: Matemáticas y Análisis Topológico (enlazado a Eigen3)
pybind11_add_module(klib_math py/math_bindings.cpp)
target_include_directories(klib_math PRIVATE include)
target_link_libraries(klib_math PRIVATE Eigen3::Eigen)


# 3. Objetivo Visual 3D (raylib)
find_package(raylib REQUIRED)
add_executable(helix src/helix.cpp)
target_include_directories(helix PRIVATE include)
target_link_libraries(helix PRIVATE raylib)

# 4. Objetivo Dato
add_executable(vortex_view src/vortex_view.cpp)
target_include_directories(vortex_view PRIVATE include)
target_link_libraries(vortex_view PRIVATE raylib)

