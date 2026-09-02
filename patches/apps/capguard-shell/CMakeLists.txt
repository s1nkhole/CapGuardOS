cmake_minimum_required(VERSION 3.16.0)
project(capguard-shell C)

file(GLOB static src/*.c)
add_executable(capguard-shell EXCLUDE_FROM_ALL ${static})
target_include_directories(capguard-shell PRIVATE ../common/include)
target_link_libraries(
    capguard-shell
    PUBLIC
        sel4_autoconf
        muslc
        sel4
        sel4runtime
        sel4muslcsys
)
target_compile_options(capguard-shell PRIVATE -Werror -g)
