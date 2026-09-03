cmake_minimum_required(VERSION 3.16.0)
project(capguard-storage C)

file(GLOB static src/*.c)
add_executable(capguard-storage EXCLUDE_FROM_ALL ${static})
target_include_directories(capguard-storage PRIVATE ../common/include)
target_link_libraries(
    capguard-storage
    PUBLIC
        sel4_autoconf
        muslc
        sel4
        sel4runtime
        sel4muslcsys
)
target_compile_options(capguard-storage PRIVATE -Werror -g)
