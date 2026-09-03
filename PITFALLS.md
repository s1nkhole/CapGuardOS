# CapGuardOS: Pitfalls, Gotchas, and Lessons Learned

A running log of everything that went wrong (or was non-obvious) during
development, and why. The goal is that neither the author nor anyone
else reading this repo later has to rediscover the same bug twice.
Organized roughly in the order these were hit during development.

## Toolchain / environment setup

- On Arch, `pip` is not installed by default: needed `python-pip`, and
  every `pip install` requires `--break-system-packages` (PEP 668).
- Python dependencies needed for the seL4 build tooling: `west pyfdt
  jinja2 ply lxml protobuf grpcio-tools libarchive-c pyelftools
  jsonschema pyyaml`.
- `protoc` failed with a missing `libabsl_log_initialize.so` symbol -
  fixed by explicitly installing `protobuf` and `abseil-cpp` via
  pacman (the two need to be in sync; installing just one broke it).
- A `qemu-common`/`qemu-block-gluster` package conflict appeared on a
  routine `pacman -Syu` - safe to resolve by removing
  `qemu-block-gluster` (GlusterFS network storage backend, unused by
  this project, which never touches disk images).

## Platform choice: qemu-arm-virt, not bcm2837

- First attempt targeted `bcm2837` (the real Raspberry Pi 3 SoC),
  first in AArch32 then AArch64 - it silently failed to boot under
  QEMU with no useful error.
- Root cause: **bcm2837 does not support QEMU simulation in seL4 at
  all** - it only supports real hardware boot via U-Boot. There is no
  amount of flag-tweaking that fixes this; the platform choice itself
  was wrong for simulation-based development.
- Fix: switched to `qemu-arm-virt` (a QEMU-only virtual platform), used
  for all development and testing. `bcm2837` / real Raspberry Pi 3
  remains the eventual hardware target, but is out of scope until the
  simulation-based architecture is solid.

## CMake integration gotchas

- `sel4test-driver`'s top-level `CMakeLists.txt` has
  `add_subdirectory(apps/sel4test-driver)` - this line must be
  replaced (not appended to) with
  `add_subdirectory(apps/capguard-root)`.
- `capguard-worker` (and later `capguard-console`, `capguard-shell`)
  must NOT get their own `add_subdirectory` line in the top-level
  CMakeLists - they are pulled in from *inside*
  `capguard-root/CMakeLists.txt` via their own `add_subdirectory(../
  capguard-worker capguard-worker)` calls, so that they share the same
  musllibc/sel4runtime build environment that `capguard-root`
  established with `musllibc_setup_build_environment_with_sel4runtime()`.
- `add_subdirectory` order for sibling apps (worker before/after
  console) does not matter - CMake generator expressions like
  `$<TARGET_FILE:capguard-worker>` are resolved at generate time, not
  as CMakeLists.txt is parsed line by line.
- **`MakeCPIO` signature**: it is `MakeCPIO(output_name input_files)`
  where `input_files` is ONE argument - a CMake **list** (semicolon-
  separated), not multiple separate positional arguments. Wrong:
  `MakeCPIO(archive.o "$<TARGET_FILE:a>" "$<TARGET_FILE:b>")` (fails
  with `Unknown arguments to MakeCPIO`). Right:
  `MakeCPIO(archive.o "$<TARGET_FILE:a>;$<TARGET_FILE:b>")`.
- A brand new CMake target (e.g. adding `capguard-console` for the
  first time) requires re-running `../init-build.sh ...` to regenerate
  the build cache - a plain `ninja` in an existing `build-capguard/`
  directory will not pick up an entirely new subdirectory/target on
  its own in all cases; safest to always re-run init-build.sh after
  adding a new component directory.

## Bootinfo / API naming gotchas

- `platsupport_get_bootinfo()` does not exist as a public symbol once
  `#include <sel4platsupport/platsupport.h>` is removed (which happens
  naturally once a component stops calling
  `platsupport_serial_setup_simple()` and no longer needs that header).
- The correct way to get `seL4_BootInfo*` without platsupport is
  `sel4runtime_bootinfo()` (declared in `<sel4runtime.h>`, already
  included everywhere) - NOT `sel4runtime_get_bootinfo()` (does not
  exist; the compiler's "did you mean" suggestion pointed at the right
  name immediately).
- `seL4_DebugPutString()` takes `char *`, not `const char *` - helper
  functions returning string literals for logging (e.g. a
  `fault_badge_name()` lookup table) must be declared to return
  `char *`, or `-Werror` turns the qualifier mismatch into a hard
  build failure.

## Real serial I/O (before it was isolated into capguard-console)

- Must build with `-DLibSel4PlatSupportUseDebugPutChar=OFF`, otherwise
  the serial device's read function is never initialised (NULL), and
  reading input crashes (jump to address 0).
- Must call `platsupport_serial_setup_simple()` BEFORE any printf()
  call anywhere in the process - an early printf lazily triggers a
  fallback serial setup with its own temporary vka/simple, which then
  conflicts with the explicit setup later (kernel error: "Destination
  not empty").
- An isolated child process with no serial capability must not call
  printf()/stdio at all - doing so triggers the same lazy serial setup
  and crashes with a VM fault (fault label 5). Use
  `seL4_DebugPutString()` for diagnostics instead.
- Reading input requires `__arch_getchar()` (from `<arch_stdio.h>`),
  not the standard `getchar()` - the latter goes through `sys_readv`,
  unimplemented in this muslc/sel4muslcsys configuration (assertion
  failure).
- `stdout` must be set unbuffered (`setvbuf(stdout, NULL, _IONBF, 0)`),
  otherwise typed characters don't echo until a newline or full buffer.
- Don't name a local macro `LINE_MAX` - collides with musllibc's
  `limits.h`. Used `SHELL_LINE_MAX` instead.

(All of the above became moot once serial access was fully isolated
into `capguard-console` in Step A, which talks to the PL011 UART
registers directly via a mapped Frame capability and never touches
platsupport/stdio at all - but they're kept here since they explain
*why* the console driver is built the way it is.)

## IPC / process spawning

- `sel4utils_spawn_process_v` (the `_v` variant, not plain
  `sel4utils_spawn_process`) is required when the child uses the
  standard musllibc/sel4runtime startup - that startup expects a full
  System V ABI stack (argv/envp/auxv), which only `_v` sets up.
- To make a persistent IPC service (rather than a one-shot demo),
  `seL4_ReplyRecv` (reply to current caller AND block for next request
  in one syscall) is the correct primitive - not separate
  `seL4_Reply()` + `seL4_Recv()`.
- **The classic double-Recv deadlock**: converting a worker from "send
  once on startup" to "wait for a request" (`seL4_Recv` first) while
  the root task still expected to `seL4_Recv` an initial handshake
  message from that same worker caused both sides to block forever
  waiting for a message the other was never going to send. Fixed by
  removing the obsolete handshake entirely once the worker's role
  changed from "one-shot demo" to "persistent service".
- UTF-8 / multi-byte text (e.g. Cyrillic) passed through the character-
  per-register echo protocol works fine byte-for-byte, but each
  Cyrillic character consumes 2 protocol "characters" (bytes), roughly
  halving the effective text length before hitting the 100-character
  protocol cap.

## The seL4_Yield() scheduling starvation bug (Step B)

This was the hardest bug of the project so far: after making root a
"pure dispatcher" that spawns console/worker/shell and then does
`while (1) { seL4_Yield(); }`, the entire system went completely
silent - no console output (not even the console's own
unconditional debug string), no shell prompt, no kernel fault
messages, nothing. No matter what breadcrumbs were added, execution
never seemed to reach the newly spawned children at all.

**Root cause**: `seL4_Yield()` only cycles the ready queue *within the
caller's own priority level* - it does not block the caller. Child
processes created via `sel4utils_configure_process` got a *lower*
default priority than root (the common/safe default, since a parent
generally shouldn't grant more authority/priority than it has). Root,
endlessly re-entering the ready queue at its own (higher) priority
level, never actually yielded the CPU to lower-priority threads at
all - they were correctly spawned and just permanently starved.

**Fix**: root must fully remove itself from scheduling once its
dispatcher job is done, via `seL4_TCB_Suspend(seL4_CapInitThreadTCB)`,
not loop on `seL4_Yield()`. This was later superseded by giving root a
real reason to stay alive (the fault supervisor loop) plus explicit,
non-default priorities for every child (console at `seL4_MaxPrio`,
worker/shell one below) so this class of bug can't resurface silently.

**Diagnostic technique that found it**: bisecting with
`seL4_DebugPutString()` breadcrumbs at the very first line of each
child's `main()` and immediately before/after its first blocking IPC
call. The complete silence (no output, no fault) was itself the key
clue - it ruled out a crash (which produces kernel fault messages) and
pointed at "the child's thread is simply never running".

## Fault handling / badged capabilities

- `sel4utils_configure_process` (and `process_config_default*`)
  already create a fault endpoint *automatically* for every process by
  default (`config.create_fault_endpoint = true`) - it was simply
  never listened to before fault handling was added.
- To have ONE root-side loop distinguish faults from THREE different
  children, mint three *badged* copies of a single physical fault
  endpoint (badge 1/2/3) via `vka_mint_object(vka, &object, &path,
  rights, badge)`, and override each child's config with
  `process_config_fault_endpoint(config, badged_ep)` before calling
  `sel4utils_configure_process_custom()` (the `_custom` variant is
  required - the plain `sel4utils_configure_process()` does not accept
  a config with a substituted fault endpoint).
- The badge survives the plain `seL4_CNode_Copy` that
  `sel4utils_configure_process_custom` performs internally to place
  the fault endpoint into the child's cspace - badging happens once,
  at mint time in root's own cspace, not at copy time.
- Badge 0 is reserved by seL4 semantics (an unbadged capability always
  sends badge 0 on IPC) - component badges were numbered starting from
  1 to keep every real component distinguishable from "no badge set".
- A faulted thread stays suspended per seL4 semantics until explicitly
  resumed - the fault supervisor in this MVP deliberately does not
  reply to fault messages, so a crashed component simply stays dead
  (verified via a deliberate NULL-pointer-write test command that was
  later removed once the fault report was confirmed correct).

## Documentation practices adopted

- Keep architecture-level "what/why" in `ARCHITECTURE.md`, this file
  for "what went wrong and how it was found/fixed", and
  `patches/README.md` for "how to integrate this into a fresh
  checkout". Don't mix historical debugging narrative into
  ARCHITECTURE.md - it should always describe current state, not how
  it got there.
- Prefer one commit per completed architectural step (Step A, Step B,
  fault handling, etc.) over many small incremental commits - makes
  `git log` read as a roadmap and makes any step revertable as a unit.


## CI (GitHub Actions) - dependency hunting on a clean Ubuntu runner

Getting the build to pass on `ubuntu-latest` (rather than the Arch
laptop this project was developed on) took several iterations, each
exposing a dependency that was silently present locally but missing
on a clean runner:

- **`efi-virtio.rom` / "failed to find romfile"**: seL4's
  `config.cmake` invokes QEMU without any `-nic`/`-net` flag when
  dumping the device tree, but QEMU still tries to attach a default
  virtio-net-pci device requiring a network boot ROM. On Debian/
  Ubuntu, this ROM is **not** in `qemu-system-data` (which only has
  non-network firmware/keymaps) - it's in the separate `ipxe-qemu`
  package. Installing the "obviously right" package name is not
  enough; had to actually trace which package ships the specific
  file.
- **`dtc: command not found`**: after the DTB dumps successfully,
  converting it to DTS needs `device-tree-compiler` (provides `dtc`),
  not bundled with QEMU or the cross-compiler toolchain.
- **`aarch64-linux-gnu-g++ ... not found in PATH`**: CMake's
  `project()` call probes for a C++ compiler even in a pure-C
  codebase - `g++-aarch64-linux-gnu` is required alongside
  `gcc-aarch64-linux-gnu`, or configuration fails outright.
- **`xmllint: command not found`**: seL4's syscall header generation
  validates `syscall.xml` against its schema with `xmllint`, provided
  by `libxml2-utils` on Debian/Ubuntu - a package with a name that
  gives no hint it's needed for kernel header generation.
- **`cpio: command not found`**: needed to pack component binaries
  into the CPIO archive embedded in the root task
  (`MakeCPIO`/`cpio.cmake`). Present by default on `ubuntu-latest`
  GitHub Actions runners (which ship many more preinstalled utilities
  than a minimal image) but NOT in a clean `ubuntu:24.04` Docker
  image built from scratch - the same Ubuntu version, two different
  levels of "clean", two different outcomes.
- **`--no-install-recommends` is a double-edged sword**: it kept the
  CI image smaller, but silently dropped optional-looking packages
  (like the QEMU ROM data) that turned out to be load-bearing. Worth
  remembering before reaching for it as a default hardening measure.
- **The `simulate` script uses a path relative to its own directory**
  (`images/capguard-root-image-...`) - it must be invoked via `cd
  build-capguard && ./simulate`, never by absolute path from another
  working directory (e.g. `/path/to/build-capguard/simulate`), or it
  fails to find the kernel image even though the file exists.
- **A real bug this caught**: `setup.sh` named `capguard-root` and
  `capguard-worker` explicitly when copying components into the
  workspace - a holdover from Milestone 2-3. It silently never
  updated as `capguard-console`, `capguard-shell`, `capguard-storage`,
  and `common/` were added over many following steps, because local
  development always copied new components into the workspace by
  hand. Only a clean-checkout CI run exposed that `setup.sh` itself
  was stale. Fixed by iterating over every directory under
  `patches/apps/*/` generically instead of naming each one.

## Docker (local dev container mirroring CI)

- A `Dockerfile` based on `ubuntu:24.04` (matching the CI runner's
  Ubuntu version) reuses the exact same package list worked out above
  - keeping the container and CI in lockstep avoids ever having "works
  in one, not the other" divergence again.
- **Docker named volumes are pre-created and always "exist"**: `docker
  run -v capguard-workspace:/root/capguard-workspace` auto-creates the
  mount point even when the volume is empty. `setup.sh`'s original
  check (`[ ! -d "$WORKSPACE" ]`) therefore falsely detected "already
  set up" on a completely fresh volume and silently skipped `repo
  init`/`repo sync`, later failing confusingly when copying components
  into a `projects/sel4test/apps/` that was never cloned. Fixed by
  checking for `$WORKSPACE/.repo` specifically - a marker that only
  exists after a real clone, not just an empty mount point.
- **A one-off `repo init` TLS failure** (`GnuTLS recv error (-110)`)
  left `.repo/` in a half-initialized state (missing
  `.repo/manifest.xml`), which then made `repo sync` fail with a
  confusing "unparseable HEAD" error on retry. The fix was not a
  networking workaround - it was recognizing the half-initialized
  state and doing `rm -rf .repo` before retrying `repo init` cleanly.
  A transient network blip during clone can leave tooling in a state
  that looks like a deeper, unrelated problem on the next attempt.
