cmake_minimum_required(VERSION 3.16.0)
project(capguard-worker C)

file(GLOB static src/*.c)
add_executable(capguard-worker EXCLUDE_FROM_ALL ${static})
target_include_directories(capguard-worker PRIVATE ../common/include)
target_link_libraries(
    capguard-worker
    PUBLIC
        sel4_autoconf
        muslc
        sel4
        sel4runtime
        sel4muslcsys
)
target_compile_options(capguard-worker PRIVATE -Werror -g)
