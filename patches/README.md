> **Note:** this file describes the early root+worker milestone. For the current components (console, shell, storage) see ../ARCHITECTURE.md. setup.sh copies every directory under patches/apps/ automatically.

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

## Real serial I/O notes (important gotchas found the hard way)
- Must build with `-DLibSel4PlatSupportUseDebugPutChar=OFF`, otherwise
  the serial device's read function is never initialised (NULL), and
  reading input causes a crash (jump to address 0).
- Must call `platsupport_serial_setup_simple()` BEFORE any printf() call
  anywhere in the root task process - an early printf lazily triggers a
  fallback serial setup with its own temporary vka/simple, which then
  conflicts with the explicit setup (kernel error: "Destination not empty").
- Any isolated child process (e.g. capguard-worker) that does NOT have a
  capability to the serial device must NOT call printf()/stdio functions -
  doing so triggers the same lazy serial setup and crashes (fault label 5,
  VM fault). Use seL4_DebugPutString() for child-process diagnostics instead.
- Reading input requires __arch_getchar() (from <arch_stdio.h>), not the
  standard getchar() - the latter goes through sys_readv, which is not
  implemented in this muslc/sel4muslcsys configuration (assertion failure).
