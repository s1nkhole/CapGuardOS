cmake_minimum_required(VERSION 3.16.0)
project(capguard-console C)

file(GLOB static src/*.c)
add_executable(capguard-console EXCLUDE_FROM_ALL ${static})
target_include_directories(capguard-console PRIVATE ../common/include)
target_link_libraries(
    capguard-console
    PUBLIC
        sel4_autoconf
        muslc
        sel4
        sel4runtime
        sel4muslcsys
)
target_compile_options(capguard-console PRIVATE -Werror -g)
