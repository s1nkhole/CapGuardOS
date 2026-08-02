# CapGuardOS

An operating system built on the seL4 formally verified microkernel,
designed around strict capability-based isolation of components.

## Status
Milestone 4: isolated worker process with capability-restricted IPC,
real serial I/O (input + output), and a basic interactive shell
(help / whoami / echo).

## Quick start

```bash
git clone git@github.com:s1nkhole/CapGuardOS.git
cd CapGuardOS
./install-deps.sh   # one-time system setup (requires sudo)
./setup.sh          # clones seL4, builds CapGuardOS
~/capguard-workspace/build-capguard/simulate
```

See patches/README.md for architecture notes and troubleshooting.
