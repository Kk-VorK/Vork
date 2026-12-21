cmake_minimum_required(VERSION 3.20)
project(klib VERSION 2.2.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(NOT CMAKE_BUILD_TYPE)
    set(CMAKE_BUILD_TYPE Release)
endif()

add_compile_options(-Wall -Wextra -Wpedantic)

# 1. Librería Core C++23 (Header-Only)
add_library(klib_headers INTERFACE)
target_include_directories(klib_headers INTERFACE
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
    $<INSTALL_INTERFACE:include>
)

# 2. Demonio residente klibd (Capa 2: Membrana Nuclear)
if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/src/klibd.cpp")
    find_package(Threads REQUIRED)
    add_executable(klibd src/klibd.cpp)
    target_link_libraries(klibd PRIVATE klib_headers Threads::Threads)
endif()

# 3. CLI de administracion estilo BusyBox: k-cli + alias k-*
if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/src/k_cli.cpp")
    add_executable(k-cli src/k_cli.cpp)
    target_link_libraries(k-cli PRIVATE klib_headers)

    set(KLIB_CLI_ALIASES
        k-ping k-stats k-tables k-keys k-put k-get k-del k-scan k-last k-save
    )
    foreach(ALIAS_NAME ${KLIB_CLI_ALIASES})
        add_custom_command(TARGET k-cli POST_BUILD
            COMMAND ${CMAKE_COMMAND} -E create_symlink
                "$<TARGET_FILE_NAME:k-cli>"
                "${CMAKE_CURRENT_BINARY_DIR}/${ALIAS_NAME}"
            COMMENT "Creando alias CLI: ${ALIAS_NAME} -> k-cli"
        )
    endforeach()
endif()

# 4. Puente RESP / Redis: klib-redis (Capa 3: Membrana Plasmatica)
if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/src/klib_redis.cpp")
    find_package(Threads REQUIRED)
    add_executable(klib-redis src/klib_redis.cpp)
    target_link_libraries(klib-redis PRIVATE klib_headers Threads::Threads)
endif()

# 5. Bindings de Python (pybind11)
find_package(Python3 COMPONENTS Interpreter Development REQUIRED)
find_package(pybind11 CONFIG QUIET)
find_package(Eigen3 REQUIRED)

if(pybind11_FOUND AND EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/py/module.cpp")
    pybind11_add_module(klib
        py/module.cpp
        py/math.cpp
        py/sys.cpp
        py/core.cpp
    )
    target_link_libraries(klib PRIVATE klib_headers Eigen3::Eigen)
endif()

# 6. Visor 3D opcional (Raylib)
find_package(raylib QUIET)
if(raylib_FOUND AND EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/examples/visor_vorcore.cpp")
    add_executable(visor_vorcore examples/visor_vorcore.cpp)
    target_link_libraries(visor_vorcore PRIVATE klib_headers raylib)
endif()
