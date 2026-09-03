# CapGuardOS development container.
#
# Provides the full seL4/AArch64 cross-build toolchain on a clean
# Ubuntu base - this exact package list was worked out the hard way
# by iterating on GitHub Actions CI (see PITFALLS.md), so it is
# known-good rather than guessed. Works identically whether you're on
# Arch, Ubuntu, macOS, or Windows - only Docker itself is required on
# the host.
#
# What this image does NOT contain: the seL4 source tree itself
# (~/capguard-workspace). That is cloned at first run via ./setup.sh
# into a named Docker volume, so it survives container restarts
# without being baked into (and going stale inside) the image.

FROM ubuntu:24.04

ENV DEBIAN_FRONTEND=noninteractive

RUN apt-get update && apt-get install -y --no-install-recommends \
        build-essential cmake ninja-build git \
        python3 python3-pip python3-venv \
        gcc-aarch64-linux-gnu g++-aarch64-linux-gnu binutils-aarch64-linux-gnu \
        qemu-system-arm qemu-system-data ipxe-qemu \
        cpio \
        device-tree-compiler libxml2-utils \
        protobuf-compiler libprotobuf-dev \
        curl ca-certificates less vim \
    && rm -rf /var/lib/apt/lists/*

# The "repo" tool (Google) - used to clone/sync sel4test-manifest.
RUN curl -s https://storage.googleapis.com/git-repo-downloads/repo \
        -o /usr/local/bin/repo \
    && chmod +x /usr/local/bin/repo

# Python dependencies needed by the seL4 build tooling.
RUN pip install --break-system-packages --no-cache-dir \
        west pyfdt jinja2 ply lxml protobuf grpcio-tools \
        libarchive-c pyelftools jsonschema pyyaml

# repo requires a git identity to be configured, even for a local
# read-only clone/sync.
RUN git config --global user.email "dev@localhost" \
    && git config --global user.name "CapGuardOS Dev Container"

WORKDIR /workspace

CMD ["/bin/bash"]
