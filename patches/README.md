# How to integrate the CapGuardOS root task into a fresh sel4test-manifest checkout

1. Clone and sync sel4test-manifest as usual (repo init/sync).
2. Copy apps/capguard-root/ from this folder into projects/sel4test/apps/
3. In projects/sel4test/CMakeLists.txt, replace the line:
   add_subdirectory(apps/sel4test-driver)
   with:
   add_subdirectory(apps/capguard-root)
4. Build:
   mkdir build-capguard && cd build-capguard
   ../init-build.sh -DPLATFORM=qemu-arm-virt -DSIMULATION=1 -DAARCH64=1
   ninja
   ./simulate
