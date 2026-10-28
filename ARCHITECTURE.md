# CapGuardOS Architecture

## Philosophy
The root task is a dispatcher only: it bootstraps the allocator/vka/vspace,
creates all other components, and grants each one the minimal set of
capabilities it needs to do its job. It performs no application logic
itself and holds no capability to the serial device. All real work
(console I/O, command parsing, utilities, storage) lives in isolated
components with minimal capability sets.

## Layers (current state)

seL4 kernel (formally verified, untouched)
        |
capguard-root (root task / pure dispatcher)
  - owns: allocator, vka, vspace, all master capabilities
  - creates every other component, grants minimal capabilities, then
    suspends its own TCB (seL4_TCB_Suspend) - performs NO further
    work and is entirely out of the scheduling picture afterwards
        |
   +----+-----------+-----------------------------+
   |                |                              |
capguard-console  capguard-worker (echo)      capguard-shell
(owns UART frame  (isolated, one endpoint      (no serial cap, no
 + one endpoint)   to shell)                    allocator/vka/vspace;
                                                 owns endpoint to
                                                 console + endpoint
                                                 to worker)

## Components (current implementation)

- **capguard-root**: pure dispatcher. Bootstraps allocator/vka/vspace,
  retypes the UART's physical page into a Frame capability, maps it
  into capguard-console's vspace (not its own), spawns console/worker/
  shell in that order, grants each the minimal capabilities below,
  then calls seL4_TCB_Suspend(seL4_CapInitThreadTCB) on itself.
- **capguard-console**: the ONLY component with access to the physical
  UART (PL011 on qemu-arm-virt, mapped at a Frame given to it by root
  at spawn time). Drives the UART registers directly - no platsupport,
  no stdio. Serves PUTCHAR/GETCHAR requests over IPC in a persistent
  seL4_Recv/seL4_ReplyRecv loop.
- **capguard-worker**: the echo utility. One endpoint, granted by root.
  Persistent seL4_Recv/seL4_ReplyRecv loop, echoes back whatever
  characters it receives.
- **capguard-shell**: application logic only - command parsing, line
  editing (cursor movement, backspace, insert), command history.
  Has NO serial capability and NO allocator/vka/vspace of its own.
  Owns exactly three capabilities, all endpoints granted by root at
  spawn time: one to capguard-console (all I/O), one to
  capguard-worker (the echo utility), one to capguard-storage. Cannot touch hardware even if
  fully compromised.

## Capability model per component (current)

| Component        | Has capability to                                          |
|-------------------|--------------------------------------------------------------|
| capguard-root       | everything (allocator, vka, all master capabilities)        |
| capguard-console    | UART Frame (physical PL011 registers), endpoint to shell     |
| capguard-worker     | endpoint to shell only                                        |
| capguard-shell      | endpoint to console, endpoint to worker - NOTHING else        |

## IPC protocols (v1)

**Console protocol** - fixed-format messages via seL4_MessageInfo + MRs:
- MR0 = request type (1 = PUTCHAR, 2 = GETCHAR)
- MR1 = character to write (PUTCHAR only)
- Reply MR0 = 0 (ack) for PUTCHAR, or the received character for GETCHAR

**Echo protocol** - fixed-format messages via seL4_MessageInfo + MRs:
- MR0 = length of text (0..100)
- MR1..MRN = one character per register (the text itself)
- Reply uses the exact same layout - length + characters back

Both are a deliberate simplification. Longer payloads (e.g. file
contents) will require a shared-memory transport in a later iteration.

## A scheduling gotcha worth remembering

seL4_Yield() only cycles the ready queue WITHIN the caller's own
priority level - it does NOT block the caller. A "pure dispatcher"
root task that finishes its work and loops on seL4_Yield() will starve
any child spawned at a LOWER priority (the common default, since a
parent cannot grant a priority higher than its own): root keeps
re-entering the ready queue forever instead of ever truly yielding the
CPU. The correct way for root to fully step aside is to suspend its
own TCB: seL4_TCB_Suspend(seL4_CapInitThreadTCB). This bit us during
Step B and cost a full isolated-console-plus-shell debugging session
before the symptom (total silence, no kernel faults, no output at
all) was traced back to this.

## Fault handling (supervisor loop)

Root does not just spawn children and disappear - it stays alive as a
fault supervisor. Every child (console, worker, shell) is configured
with a BADGED copy of a single shared fault endpoint (badge 1/2/3
respectively), minted via vka_mint_object() from root's own cspace.
sel4utils_configure_process_custom() with process_config_fault_endpoint()
lets us override the automatically-created fault endpoint with this
badged one.

If any child hits an unhandled kernel fault (bad memory access, illegal
instruction, bad syscall, capability fault), the kernel itself sends a
fault message on that badged endpoint. Root's fault supervisor loop
(seL4_Recv on the endpoint) reads the badge to identify exactly which
component crashed and the fault label to describe why, then logs it -
all without the crash affecting any other component. This is verified:
deliberately crashing capguard-shell (NULL pointer write) is correctly
reported by root, while capguard-console and capguard-worker remain
unaffected.

MVP scope: root does not currently resume or restart a crashed
component - the faulted thread stays suspended per seL4 semantics.
Restart-on-crash is future work.

## Explicit process priorities

Console, worker, and shell are no longer spawned with sel4utils'
default priority. capguard-console is given seL4_MaxPrio (it services
real-time keyboard input); worker and shell get seL4_MaxPrio - 1. This
was also the fix for a scheduling starvation bug found during Step B
(see below) - explicit priorities make the intended scheduling
relationship clear instead of relying on undocumented defaults.

## Roadmap

- [x] Step A: extract serial into capguard-console
- [x] Step B: extract shell logic out of root task into capguard-shell;
  root task becomes a pure dispatcher
- [x] Fault handling: root supervises all children via badged fault
  endpoints, explicit process priorities
- [x] Shared IPC client library (capguard_ipc.h): protocol constants
  and client helpers in one place instead of duplicated per component
- [x] Step C: ~~extract echo into its own isolated process~~ - already
  done earlier (capguard-worker), kept here for roadmap history
- [x] Step D: simple in-memory filesystem as capguard-storage;
  ls/cat/write, badge 4, capability to shell only, own fixed-size
  in-memory file table (max 8 files, invisible to every other
  component except through the narrow protocol)

## Explicitly out of scope for now
- Networking, Tor, VM layer - deferred to year 2+
- Encryption, duress password - deferred to year 2+, tied to the
  storage component once it exists
- Multiple users/profiles - not considered yet

## Capability rights and client authentication

Endpoint capabilities are handed out with attenuated rights, not as
copies of root's master capability:

- clients (shell -> console / worker / storage): Write + GrantReply
  only. This is what seL4_Call needs; the client cannot Recv on the
  endpoint, so it cannot impersonate or eavesdrop on the server.
- servers: Read only (Recv / ReplyRecv).
- fault endpoints: every child holds a badged Write + GrantReply copy,
  so a component can raise a fault but cannot receive its siblings'.

Root mints each client's endpoint with a badge (CAPGUARD_BADGE_SHELL).
Servers check the badge of every request and the length of every
incoming message, and refuse anything else.

## Known limitations (read before trusting the isolation claims)

- seL4_DebugPutString is a kernel debug syscall available to every
  thread in a debug build, so in this configuration any component can
  write to the serial line without the console. A release build must
  drop it and log through capguard-console instead.
- Root keeps the UART frame capability it mapped into the console, and
  root is part of the trusted computing base alongside the kernel.
- The seL4 proofs cover specific kernel configurations; this userland
  (root and all components) is not verified, and the qemu-arm-virt
  debug build is a development configuration.
