# CapGuardOS

[![Build and boot smoke test](https://github.com/s1nkhole/CapGuardOS/actions/workflows/build.yml/badge.svg)](https://github.com/s1nkhole/CapGuardOS/actions/workflows/build.yml)
![License: MIT](https://img.shields.io/badge/license-MIT-blue.svg)
![Platform: seL4 / AArch64 (QEMU)](https://img.shields.io/badge/platform-seL4%20%7C%20AArch64%20%7C%20QEMU-lightgrey.svg)

A capability-based userland on the [seL4](https://sel4.systems) microkernel.
Every component runs in its own address space and capability space and
holds only the rights it needs. A compromised component can do exactly
what its capabilities allow, and nothing else.

**Status:** early-stage research and learning project. It runs in
simulation only (QEMU `virt`, AArch64). It is not a general-purpose OS
and has no networking or persistent storage yet.

## Design goals

- **Least privilege by construction.** Authority is a capability that
  root hands out at spawn time, with attenuated rights. There is no
  ambient authority to fall back on.
- **Small trusted base.** Root is a dispatcher and fault supervisor. It
  contains no application logic.
- **Contained, observable failures.** A crash in one component is
  reported by root and does not take the others down.
- **Honest about the limits.** What is enforced, how it was checked,
  and what is not claimed are all written down (see
  [Known limitations](#known-limitations)).

## Demo

```text
root: allocator/vka/vspace ready
root: supervisor fault endpoint ready, badged caps minted
root: capguard-console spawned
capguard-console: driving PL011 UART directly, ready
root: capguard-worker spawned
root: capguard-storage spawned
root: capguard-shell spawned - entering fault supervisor loop

CapGuardOS shell - type 'help' for commands
capguard> write a hello
wrote 5 bytes to a
capguard> write b x
wrote 1 byte to b
capguard> cat a
hello
capguard> ls
a b
capguard> rm a
removed a
```

## Architecture

```mermaid
flowchart TB
    K[seL4 kernel]
    R["capguard-root<br/>spawns components, grants capabilities,<br/>supervises faults"]
    C["capguard-console<br/>only holder of the UART frame"]
    S["capguard-shell<br/>no hardware access"]
    W["capguard-worker<br/>echo service"]
    T["capguard-storage<br/>in-memory files"]

    K --> R
    R -.->|spawn + grant| C
    R -.->|spawn + grant| S
    R -.->|spawn + grant| W
    R -.->|spawn + grant| T
    S -->|IPC| C
    S -->|IPC| W
    S -->|IPC| T
```

| Component | Capabilities held | Rights |
|---|---|---|
| `capguard-root` | all initial capabilities (part of the trusted base) | everything |
| `capguard-console` | UART frame (PL011 MMIO), console endpoint | frame mapped read/write; endpoint: Read (receive) |
| `capguard-worker` | echo endpoint | Read |
| `capguard-storage` | storage endpoint | Read |
| `capguard-shell` | endpoints to console, worker, storage (badge 1) | Write + GrantReply (call only) |
| every child | badged copy of the supervisor fault endpoint | Write + GrantReply |

Details, IPC protocols and the scheduling notes are in
[ARCHITECTURE.md](ARCHITECTURE.md).

## Security model

What is enforced today:

- **Attenuated endpoint rights.** Clients can only call, servers can
  only receive. A client cannot `Recv` on a server endpoint, so it
  cannot impersonate or eavesdrop on the server. The same holds for the
  fault endpoint: a component can raise a fault but cannot receive its
  siblings' faults.
- **Client authentication by badge.** Root mints each client capability
  with a badge. Console, worker and storage check the badge of every
  request and refuse unknown callers.
- **Input validation in servers.** Every server checks the length of
  the incoming message before reading its registers, and replies carry
  exact lengths, so stale register contents are not leaked.
- **Fault containment.** Root receives every child's faults through a
  badged endpoint and reports the component, the fault type and the
  relevant addresses. Other components keep running.

How it was checked: building a temporary debug command into the shell
that called `seL4_Recv` on its console endpoint produced a capability
fault, reported by root while the rest of the system kept running:

```text
root: [FAULT SUPERVISOR] component crashed: capguard-shell - capability fault (bad/missing capability)
root: [FAULT SUPERVISOR]   ip=0x400478 cptr=0x8 recv_phase=1
root: [FAULT SUPERVISOR] rest of the system remains isolated and running.
```

That was a manual experiment on the console endpoint only. Turning it
into an automated CI test that covers all endpoints is the next
milestone (see the roadmap).

## Known limitations

Please read these before relying on any isolation claim.

- **Debug builds bypass the console.** `seL4_DebugPutString` is a kernel
  debug syscall available to every thread, so any component can write
  to the serial line in this configuration. UART isolation currently
  holds for the MMIO capability, not for that syscall. A release
  configuration must remove it and log through the console instead.
- **Root is trusted.** Root keeps the UART frame capability it mapped
  into the console and holds every master capability.
- **Verification scope.** seL4's proofs cover specific kernel
  configurations and platforms. This userland is not verified, and
  `qemu-arm-virt` with a debug kernel is a development configuration.
- **No restart on crash.** A faulted component stays dead, and a client
  blocked on a dead server stays blocked.
- **Console busy-polls the UART.** It does not use interrupts, so an
  idle system spins a CPU, and a pending read blocks other clients.
- **Small fixed limits.** Storage holds 8 files with names of up to 32
  bytes and contents of up to 80 bytes, entirely in memory. Echo
  messages are limited to 100 bytes. The wire format carries one
  character per message register.
- **Byte-oriented line editor.** UTF-8 input can render oddly while it
  is being edited.
- **Unpinned dependencies.** The seL4 tree is fetched from
  `sel4test-manifest` at setup time and is not pinned to a revision.
- **One platform.** Only QEMU `virt` (AArch64, Cortex-A53) is built and
  tested. There is no real-hardware port yet.

## Quick start

CI builds and boots the system on every push. To do the same locally:

**Arch Linux**

```bash
git clone https://github.com/s1nkhole/CapGuardOS.git
cd CapGuardOS
./install-deps.sh        # one-time; uses sudo and installs the `repo` tool
./setup.sh               # fetches seL4 on first run, then builds
cd ~/capguard-workspace/build-capguard && ./simulate
```

**Any OS with Docker**: see [DOCKER.md](DOCKER.md).

Run `./simulate` from inside the build directory, because it uses a
relative path to the kernel image. Exit QEMU with `Ctrl-A`, then `X`.

### Shell commands

| Command | Description |
|---|---|
| `help` | list commands |
| `whoami` | describe the shell process |
| `echo <text>` | send text through the isolated worker and print it back |
| `ls` | list files (sorted by name) |
| `cat <file>` | print a file |
| `write <file> <text>` | create or overwrite a file |
| `rm <file>` | remove a file |

## Repository layout

```text
patches/apps/capguard-root      root task: spawner and fault supervisor
patches/apps/capguard-console   PL011 UART driver and console service
patches/apps/capguard-shell     interactive shell (no hardware access)
patches/apps/capguard-storage   in-memory file service
patches/apps/capguard-worker    echo service
patches/apps/common/include     shared IPC protocol definitions (capguard_ipc.h)
setup.sh, install-deps.sh       build integration for a sel4test-manifest checkout
Dockerfile, DOCKER.md           reproducible toolchain container
.github/workflows/build.yml     CI: build + boot smoke test
```

Components are copied into a `sel4test-manifest` checkout by `setup.sh`.
A dedicated manifest with pinned revisions is planned.

## Documentation

- [ARCHITECTURE.md](ARCHITECTURE.md): components, capability model, IPC protocols, fault handling
- [PITFALLS.md](PITFALLS.md): a log of what went wrong during development, how it was diagnosed and fixed (scheduling starvation, CMake integration, CI toolchain, and more)
- [DOCKER.md](DOCKER.md): containerised development
- [patches/README.md](patches/README.md): early integration notes

## Roadmap

- [x] Console, shell, worker and storage as isolated components
- [x] Fault supervisor with badged fault endpoints
- [x] Attenuated endpoint rights, client badges, input length validation
- [ ] Automated tests in CI: interactive shell session and capability-violation checks against all endpoints
- [ ] Interrupt-driven console and a UTF-8-aware line editor
- [ ] Pinned seL4 manifest and a one-command build
- [ ] Restart-on-crash policy for components
- [ ] Encryption component between shell and storage, so storage only sees ciphertext
- [ ] Host-side fuzzing of the server request handlers
- [ ] Release configuration without the debug syscall

## Contributing

Issues and pull requests are welcome. Good starting points are the
items on the roadmap and the limitations above. Please open an issue
first for larger changes so the design can be discussed. Keep the
capability story intact: a change that gives a component more
authority should say so explicitly.

## License

MIT, see [LICENSE](LICENSE). seL4 and its libraries are fetched at
build time and are covered by their own licenses; see the seL4
repositories for details.

## Acknowledgements

Built on [seL4](https://sel4.systems) and its user-level libraries.
Thanks to the seL4 project and its contributors.

Author: [@s1nkhole](https://github.com/s1nkhole)
