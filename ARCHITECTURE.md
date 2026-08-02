# CapGuardOS Architecture

## Philosophy
The root task is a dispatcher only: it bootstraps the allocator/vka/vspace,
creates all other components, and grants each one the minimal set of
capabilities it needs to do its job. It performs no application logic
itself. All real work (console I/O, command parsing, utilities, storage)
lives in isolated components with minimal capability sets.

## Layers

seL4 kernel (formally verified, untouched)
        |
capguard-root (root task / dispatcher)
  - owns: allocator, vka, vspace
  - owns: capability to the serial device (until moved to console)
  - creates all other components
  - routes IPC between shell and utilities
        |
   +----+-----------+-----------+----------------+
   |                |           |                |
capguard-console  capguard-shell  echo        (future:
(owns serial)    (no serial cap) (isolated)   storage, net, crypto)

## Components (target state)

- capguard-console: the only component with a capability to the
  serial device. Reads/writes raw bytes on request via IPC. No parsing.
- capguard-shell: has no serial capability. Receives input via IPC
  from capguard-console, parses commands, dispatches requests to
  utilities via IPC, sends output back to capguard-console.
- utilities (echo, later ls/cat/storage): each has a capability
  to exactly one endpoint used to talk to capguard-shell. No access to
  serial, no access to each other.

## Capability model per component

| Component        | Has capability to                                   |
|-------------------|------------------------------------------------------|
| root task          | everything (allocator, vka, all endpoints)           |
| capguard-console    | serial device, endpoint to shell                     |
| capguard-shell     | endpoint to console, endpoint to each utility        |
| echo               | endpoint to shell only                                |
| storage (future)   | endpoint to shell only + its own backing memory       |

## IPC protocol (v1, simplified)

Fixed-format messages via seL4_MessageInfo + machine registers:
- MR0 = request type (1=read_char, 2=write_char, 3=run_echo, 4=run_ls, ...)
- MR1..N = payload data

This is a deliberate simplification. Longer payloads (e.g. file
contents) will require a shared-memory transport in a later iteration.

## Roadmap

- Step A: extract serial into capguard-console; root task talks to it
  via IPC (shell logic stays in root task for now)
- Step B: extract shell logic out of root task into capguard-shell;
  root task becomes a pure dispatcher
- Step C: extract echo into its own isolated process; shell calls it
  via IPC instead of printf directly
- Step D: simple in-memory filesystem as capguard-storage; ls/cat/write

## Explicitly out of scope for now
- Networking, Tor, VM layer - deferred to year 2+
- Encryption, duress password - deferred to year 2+, tied to the
  storage component once it exists
- Multiple users/profiles - not considered yet
