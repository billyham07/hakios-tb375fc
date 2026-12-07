#!/bin/bash
# TB375FC iOS 16.5 MaliMetal/PanVK userland, independent of the G4 build.
# Prerequisites: the G4 work/mesa-ios build, LLVM/Clang 19, Rust 1.98.0
# (prepare installs Rust privately), fixed reference checkouts in docs/references.md.
# Usage: bin/tb375fc-malimetal-build.sh prepare|mesa|bridge|plugin|ca|all
set -euo pipefail
ROOT=$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)
cd "$ROOT"
W=${TB375FC_METAL_WORK:-$ROOT/work/metal-ios}
export TB375FC_METAL_WORK=$W
S=$ROOT/devices/tb375fc/userland/metal
mkdir -p "$W"
prepare() {
    test -d work/mesa-ios/src
    if ! grep -q panthor_kmod_bo_import_handle "$W/src/src/panfrost/lib/kmod/pan_kmod.c" 2>/dev/null &&
       ! grep -q pan_kmod_bo_import_host "$W/src/src/panfrost/lib/kmod/panthor_kmod.c" 2>/dev/null; then
        test ! -e "$W/src" || { echo "Existing unrecognized Mesa tree: $W/src" >&2; return 1; }
        rsync -a --exclude .git work/mesa-ios/src/ "$W/src/"
        python3 "$S/rebase-mesa.py" "$W/src" work/references/ken-malimetal/mesa-patches
    fi
    for name in prefix venv compat-include; do
        test -e "$W/$name" || ln -s "$ROOT/work/mesa-ios/$name" "$W/$name"
    done
    if [ ! -d "$W/m2v/.git" ]; then
        git clone --filter=blob:none --no-checkout https://github.com/steelbrain/metal2vulkan.git "$W/m2v"
        git -C "$W/m2v" checkout --detach 720ef1ce9ae2a2068999a8675717418b9416283e
    fi
    test "$(git -C "$W/m2v" rev-parse HEAD)" = 720ef1ce9ae2a2068999a8675717418b9416283e
    export RUSTUP_HOME=$W/rust/rustup CARGO_HOME=$W/rust/cargo
    if [ ! -x "$CARGO_HOME/bin/rustup" ]; then
        mkdir -p "$W/rust"
        curl -fsSL https://sh.rustup.rs -o "$W/rust/rustup-init.sh"
        sh "$W/rust/rustup-init.sh" -y --no-modify-path --profile minimal --default-toolchain 1.98.0 --target aarch64-apple-ios
    fi
    "$CARGO_HOME/bin/rustup" toolchain install 1.98.0 --profile minimal --target aarch64-apple-ios
}
mesa() { bash "$S/build-mesa.sh" ios; }
bridge() { bash "$S/build-bridge.sh"; }
plugin() { bash "$S/build-plugin.sh"; }
ca() {
    local library=${CA_QC_METALLIB:-$W/qc17/default.metallib}
    if [ ! -f "$library" ]; then
        "${PYTHON:-$ROOT/work/mesa-ios/venv/bin/python}" "$S/fetch-quartzcore.py"
    fi
    CA_QC_METALLIB="$library" python3 work/references/scion-hackios-xnu/tools/ca-metallib.py "$W/qc16" \
        work/variants/ipad-pro-105-16.5-20F66/sysimage/rootfs
}
case "${1:-all}" in
    prepare) prepare ;; mesa) mesa ;; bridge) bridge ;; plugin) plugin ;; ca) ca ;;
    all) prepare; mesa; bridge; plugin; ca ;;
    *) echo "usage: $0 prepare|mesa|bridge|plugin|ca|all" >&2; exit 2 ;;
esac
