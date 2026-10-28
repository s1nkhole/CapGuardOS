cmake_minimum_required(VERSION 3.16.0)
project(capguard-root C)

find_package(musllibc REQUIRED)
find_package(util_libs REQUIRED)
find_package(seL4_libs REQUIRED)

set(UserLinkerGCSections OFF CACHE BOOL "" FORCE)
musllibc_setup_build_environment_with_sel4runtime()
sel4_import_libsel4()
util_libs_import_libraries()
sel4_libs_import_libraries()

add_subdirectory(../capguard-worker capguard-worker)
add_subdirectory(../capguard-console capguard-console)
add_subdirectory(../capguard-shell capguard-shell)
add_subdirectory(../capguard-storage capguard-storage)

file(GLOB static src/*.c)

include(cpio)
MakeCPIO(archive.o "$<TARGET_FILE:capguard-worker>;$<TARGET_FILE:capguard-console>;$<TARGET_FILE:capguard-shell>;$<TARGET_FILE:capguard-storage>")

add_executable(capguard-root EXCLUDE_FROM_ALL ${static} archive.o)
target_link_libraries(
    capguard-root
    PUBLIC
        sel4_autoconf
        muslc
        sel4
        sel4runtime
        sel4muslcsys
        sel4allocman
        sel4vka
        sel4utils
        sel4platsupport
)
target_include_directories(capguard-root PRIVATE ../common/include)
target_compile_options(capguard-root PRIVATE -Werror -g)

include(rootserver)
DeclareRootserver(capguard-root)
