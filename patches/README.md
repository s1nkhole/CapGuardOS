# How to integrate CapGuardOS into a fresh sel4test-manifest checkout

1. Clone and sync sel4test-manifest as usual (repo init/sync).
2. Copy apps/capguard-root/ and apps/capguard-worker/ from this folder
   into projects/sel4test/apps/
3. In projects/sel4test/CMakeLists.txt, replace the line:
   add_subdirectory(apps/sel4test-driver)
   with:
   add_subdirectory(apps/capguard-root)
   (do NOT add a separate add_subdirectory line for capguard-worker -
   it is pulled in from inside capguard-root/CMakeLists.txt, so that
   it shares the same musllibc/sel4runtime build environment)
4. Build:
   mkdir build-capguard && cd build-capguard
   ../init-build.sh -DPLATFORM=qemu-arm-virt -DSIMULATION=1 -DAARCH64=1
   ninja
   ./simulate

## Architecture notes
- capguard-root is the seL4 rootserver: it bootstraps an allocator/vka/vspace,
  then spawns capguard-worker as a FULLY ISOLATED process (separate cspace
  and vspace), granting it exactly one capability (an IPC endpoint).
- capguard-worker demonstrates the isolation model: it can do nothing except
  send on the one endpoint it was given.
- IMPORTANT: use sel4utils_spawn_process_v (not sel4utils_spawn_process) when
  the child is built with the standard musllibc/sel4runtime startup, since
  that startup expects a full System V ABI stack (argv/envp/auxv).
