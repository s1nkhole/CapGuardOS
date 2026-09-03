# Developing CapGuardOS in Docker

The `Dockerfile` in this repo provides the full seL4/AArch64
cross-build toolchain (cross-compiler, QEMU with the ROM files it
needs, device-tree-compiler, xmllint, the `repo` tool, Python
dependencies). It works identically on any host OS that runs Docker -
Arch, Ubuntu, macOS, or Windows - so `install-deps.sh` (Arch/pacman
only) is no longer the only supported path.

## One-time setup

```bash
docker build -t capguardos-dev .
docker volume create capguard-workspace
```

The named volume `capguard-workspace` holds the cloned seL4 source
tree (`~/capguard-workspace` inside the container). It's created once
and persists across container runs, so `repo sync` doesn't have to
re-download the entire seL4 tree every time you start a new container.

## Everyday use

From the repo root:

```bash
docker run -it --rm \
    -v "$(pwd)":/workspace \
    -v capguard-workspace:/root/capguard-workspace \
    capguardos-dev
```

This drops you into a bash shell inside the container, with:
- `/workspace` = this repo (live-mounted, so edits from your host
  editor are immediately visible inside the container)
- `/root/capguard-workspace` = the persistent seL4 checkout/build

Inside the container:

```bash
./setup.sh                                    # first run: clones + builds
~/capguard-workspace/build-capguard/simulate  # boot it
```

On subsequent runs, `setup.sh` skips `repo init/sync` if the workspace
already exists (see setup.sh's own check), so it mainly just re-copies
patches and rebuilds - fast.

## Notes

- QEMU runs in pure software emulation here (no `-enable-kvm`), same
  as CI - no special host virtualization support is required, but
  boot will be a bit slower than on bare metal with KVM.
- This container is for **building and simulating**, not for real
  hardware deployment - flashing a Raspberry Pi 3 still needs to
  happen from the host.
- The exact package list here is kept in sync with
  `.github/workflows/build.yml` - if CI ever needs a new package,
  add it here too (see PITFALLS.md for why each one is needed).
