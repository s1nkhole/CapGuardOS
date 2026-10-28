#!/usr/bin/env bash
set -euo pipefail

echo "=== Installing system dependencies (requires sudo) ==="
sudo pacman -S --needed --noconfirm \
    base-devel cmake ninja python python-pip git qemu-full \
    aarch64-linux-gnu-gcc aarch64-linux-gnu-binutils \
    protobuf abseil-cpp libarchive

echo "=== Installing Python dependencies ==="
pip install --user --break-system-packages \
    west pyfdt jinja2 ply lxml protobuf grpcio-tools \
    libarchive-c pyelftools jsonschema pyyaml

echo "=== Installing the Google repo tool (not in the official Arch repos) ==="
mkdir -p "$HOME/.local/bin"
if ! command -v repo >/dev/null 2>&1; then
    curl -fsSL https://storage.googleapis.com/git-repo-downloads/repo -o "$HOME/.local/bin/repo"
    chmod +x "$HOME/.local/bin/repo"
fi

echo "=== Done. Make sure ~/.local/bin is in your PATH. ==="
