#!/usr/bin/env bash
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
WORKSPACE="$HOME/capguard-workspace"

echo "=== CapGuardOS setup ==="
echo "Workspace: $WORKSPACE"

if [ ! -d "$WORKSPACE" ]; then
    echo "=== Cloning sel4test-manifest ==="
    mkdir -p "$WORKSPACE"
    cd "$WORKSPACE"
    repo init -u https://github.com/seL4/sel4test-manifest.git
    repo sync
else
    echo "=== Workspace already exists, skipping repo init/sync ==="
fi

cd "$WORKSPACE"

echo "=== Copying CapGuardOS apps into the workspace ==="
rm -rf projects/sel4test/apps/capguard-root
rm -rf projects/sel4test/apps/capguard-worker
cp -r "$SCRIPT_DIR/patches/apps/capguard-root" projects/sel4test/apps/
cp -r "$SCRIPT_DIR/patches/apps/capguard-worker" projects/sel4test/apps/

echo "=== Patching top-level CMakeLists.txt ==="
TOPLEVEL_CMAKE="projects/sel4test/CMakeLists.txt"
if grep -q "add_subdirectory(apps/capguard-root)" "$TOPLEVEL_CMAKE"; then
    echo "Already patched, skipping."
else
    sed -i 's|add_subdirectory(apps/sel4test-driver)|add_subdirectory(apps/capguard-root)|' "$TOPLEVEL_CMAKE"
    echo "Patched successfully."
fi

echo "=== Building CapGuardOS (qemu-arm-virt, AArch64) ==="
rm -rf build-capguard
mkdir build-capguard && cd build-capguard
../init-build.sh -DPLATFORM=qemu-arm-virt -DSIMULATION=1 -DAARCH64=1 -DLibSel4PlatSupportUseDebugPutChar=OFF
ninja

echo ""
echo "=== Build complete! ==="
echo "Run it with:"
echo "  $WORKSPACE/build-capguard/simulate"
