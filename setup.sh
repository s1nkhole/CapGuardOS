#!/usr/bin/env bash
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
WORKSPACE="$HOME/capguard-workspace"

echo "=== CapGuardOS setup ==="
echo "Workspace: $WORKSPACE"

# Check for .repo/ specifically, not just the workspace directory -
# a Docker named volume mount point exists (and is auto-created by
# `docker run -v`) even when completely empty, so testing for the
# directory alone falsely looks like "already set up" on a fresh
# volume and silently skips the clone.
if [ ! -d "$WORKSPACE/.repo" ]; then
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
# Copy every component directory under patches/apps/ (including
# capguard-* apps AND the shared common/ IPC library) - this way a
# new component never needs a matching update here, unlike the old
# version of this script which named capguard-root/capguard-worker
# explicitly and silently went stale as console/shell/storage/common
# were added (a bug only caught by CI running a clean checkout).
for app_dir in "$SCRIPT_DIR"/patches/apps/*/; do
    app_name="$(basename "$app_dir")"
    rm -rf "projects/sel4test/apps/$app_name"
    cp -r "$app_dir" "projects/sel4test/apps/$app_name"
done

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
