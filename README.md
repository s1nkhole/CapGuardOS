# CapGuardOS

[![Build and boot smoke test](https://github.com/s1nkhole/CapGuardOS/actions/workflows/build.yml/badge.svg)](https://github.com/s1nkhole/CapGuardOS/actions/workflows/build.yml)

An operating system built on the seL4 formally verified microkernel,
designed around strict capability-based isolation of components.

## Status

Root task is now a pure dispatcher with no application logic and no
serial capability. All real work lives in isolated, minimally-privileged
components talking to each other only via IPC:

- **capguard-console** - the only component with access to the physical
  UART (PL011). Drives it directly, no platsupport/stdio.
- **capguard-worker** - isolated echo utility.
- **capguard-shell** - interactive shell (help / whoami / echo, line
  editing, command history). Has no serial capability and no
  allocator/vka/vspace of its own - only three endpoints (console,
  worker, storage), granted by root at spawn time.
- **capguard-storage** - isolated in-memory filesystem (ls / cat /
  write / rm). Its only capability is one endpoint; file data is
  unreachable from every other component except through the IPC protocol.

See [ARCHITECTURE.md](ARCHITECTURE.md) for the full component layout,
capability model, IPC protocols, and roadmap.

## Quick start

```bash
git clone git@github.com:s1nkhole/CapGuardOS.git
cd CapGuardOS
./install-deps.sh   # one-time system setup (requires sudo)
./setup.sh          # clones seL4, builds CapGuardOS
~/capguard-workspace/build-capguard/simulate
```

See patches/README.md for build integration notes and troubleshooting.
