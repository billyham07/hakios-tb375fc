#!/bin/bash
set -euo pipefail
ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/../../../.." && pwd)"
W=${TB375FC_METAL_WORK:-$ROOT/work/metal-ios}
MM=$ROOT/work/references/ken-malimetal
A=/usr/lib/llvm-19/bin
SDK=$ROOT/work/toolchains/theos/sdks/iPhoneOS16.5.sdk
export RUSTUP_HOME=$W/rust/rustup CARGO_HOME=$W/rust/cargo
export PATH=$CARGO_HOME/bin:$PATH
M2V=$W/m2v
OUT=$W/bridge-build
mkdir -p "$OUT" "$W/bridge" "$W/frontend"
if [ ! -f "$M2V/.tb375fc-patched" ]; then
 for p in $(git -C "$ROOT/work/references/AdrenoMetal" ls-tree --name-only d6ca655 bridge/patches/ | sort); do
  git -C "$ROOT/work/references/AdrenoMetal" show "d6ca655:$p" | git -C "$M2V" apply -
 done
 python3 - "$M2V" <<'PY'
from pathlib import Path
import sys
p=Path(sys.argv[1])/'crates/metal2vulkan-runtime/src/memory.rs'
s=p.read_text(); old='pub(super) const BLOCK_BYTES: u64 = 64 << 20;'
assert s.count(old)==1
p.write_text(s.replace(old,'pub(super) const BLOCK_BYTES: u64 = 8 << 20;'))
PY
 for p in "$MM"/metal-plugin/m2v-patches/0*.patch; do git -C "$M2V" apply "$p"; done
 touch "$M2V/.tb375fc-patched"
fi
# Applies to the pinned 720ef1ce TB375FC runtime; keep the older bridge recipes unchanged.
a8_patch=$ROOT/devices/tb375fc/patches/m4-metal-a8-plane-offset.patch
if patch --dry-run --forward --batch --fuzz=0 -d "$M2V" -p1 -i "$a8_patch" >/dev/null; then
 patch --forward --batch --fuzz=0 -d "$M2V" -p1 -i "$a8_patch"
else
 patch --dry-run --reverse --force --fuzz=0 -d "$M2V" -p1 -i "$a8_patch" >/dev/null
fi
cp "$MM"/metal-plugin/bridge/* "$W/bridge/"
for header in NativeMetalBridge.h NativeMetalObjects.h; do
 git -C "$ROOT/work/references/AdrenoMetal" show "d6ca655:bridge/$header" > "$W/bridge/$header"
done
# Port AdrenoMetal 88c2867 deferred store actions & depth clip mode to the
# TB375FC bridge (needed by ANGLE/WebGL2 MSAA: MTLStoreActionUnknown ->
# setColorStoreAction:atIndex: MTLStoreActionMultisampleResolve).
python3 - "$W/bridge" <<'PY'
from pathlib import Path
import sys
b = Path(sys.argv[1])
rs = b / 'NativeMetalObjects.rs'
s = rs.read_text()
if 'nmb_render_set_color_store_action' not in s:
    old_imp = '    BlendFactor, BlendOperation, ColorWriteMask, CompareFunction, CullMode, DataType, IndexType, PixelFormat, PrimitiveTopologyClass,'
    new_imp = '    BlendFactor, BlendOperation, ColorWriteMask, CompareFunction, CullMode, DataType, DepthClipMode, IndexType, PixelFormat, PrimitiveTopologyClass,'
    assert old_imp in s
    s = s.replace(old_imp, new_imp, 1)
    anchor = '#[unsafe(no_mangle)]\npub extern "C" fn nmb_render_set_blend_color('
    assert anchor in s
    extra = '''#[unsafe(no_mangle)]
pub extern "C" fn nmb_render_set_depth_clip_mode(encoder: *mut NmbEncoder, mode: u64) -> bool {
    guard(false, || {
        render(encoder)?
            .set_depth_clip_mode(raw::<DepthClipMode>(mode, "depth clip mode")?)
            .map_err(e("depth clip mode"))?;
        Ok(true)
    })
}

#[unsafe(no_mangle)]
pub extern "C" fn nmb_render_set_color_store_action(encoder: *mut NmbEncoder, action: u64, index: u32) -> bool {
    guard(false, || {
        let action = StoreAction::from_raw(action).map_err(e("store action"))?;
        render(encoder)?
            .set_color_store_action(action, index)
            .map_err(e("color store action"))?;
        Ok(true)
    })
}

#[unsafe(no_mangle)]
pub extern "C" fn nmb_render_set_depth_store_action(encoder: *mut NmbEncoder, action: u64) -> bool {
    guard(false, || {
        let action = StoreAction::from_raw(action).map_err(e("store action"))?;
        render(encoder)?
            .set_depth_store_action(action)
            .map_err(e("depth store action"))?;
        Ok(true)
    })
}

#[unsafe(no_mangle)]
pub extern "C" fn nmb_render_set_stencil_store_action(encoder: *mut NmbEncoder, action: u64) -> bool {
    guard(false, || {
        let action = StoreAction::from_raw(action).map_err(e("store action"))?;
        render(encoder)?
            .set_stencil_store_action(action)
            .map_err(e("stencil store action"))?;
        Ok(true)
    })
}

'''
    s = s.replace(anchor, extra + anchor, 1)
    rs.write_text(s)
h = b / 'NativeMetalObjects.h'
hs = h.read_text()
if 'nmb_render_set_color_store_action' not in hs:
    hanchor = 'bool nmb_render_set_visibility_mode(NmbEncoder *, uint64_t mode, uint64_t offset);'
    assert hanchor in hs
    hs = hs.replace(hanchor, hanchor + '\nbool nmb_render_set_depth_clip_mode(NmbEncoder *, uint64_t mode);\nbool nmb_render_set_color_store_action(NmbEncoder *, uint64_t action, uint32_t index);\nbool nmb_render_set_depth_store_action(NmbEncoder *, uint64_t action);\nbool nmb_render_set_stencil_store_action(NmbEncoder *, uint64_t action);', 1)
    h.write_text(hs)
PY
cp -a "$MM"/metal-plugin/frontend/. "$W/frontend/"
# LLVM 19 spells the same no-capture argument attribute 'nocapture'. These
# fixtures are AIR bitcode inputs, not compiled native code.
python3 - "$M2V" "$MM" "$OUT" <<'PY'
from pathlib import Path
import sys,subprocess
m,mm,o=map(Path,sys.argv[1:])
files={
 'runtime_examples':m/'crates/metal2vulkan-validation/fixtures/public/examples/runtime_examples.ll',
 'function_constant':m/'crates/metal2vulkan-validation/fixtures/public/kernel_function_constant_gate_fold.ll',
 'scanout_convert':mm/'metal-plugin/bridge/scanout_convert.ll'}
for name,p in files.items():
 s=p.read_text().replace('captures(none)','nocapture')
 target=o/(name+'.ll');target.write_text(s)
 subprocess.run(['/usr/lib/llvm-19/bin/llvm-as',str(target),'-o',str(o/(name+'.air'))],check=True)
PY
ID=$(git -C "$M2V" diff | sha256sum | cut -c1-32)
# Ken-u/MaliMetal ed4d549 build-bridge.sh: cross-crate inlining on the
# encoder's hot path. PROFILE_EXTRA='' explicitly keeps the quick-build profile.
if [ -z "${PROFILE_EXTRA+x}" ]; then PROFILE_EXTRA=$'lto = "fat"\ncodegen-units = 1'; fi
cat > "$OUT/Cargo.toml" <<EOF
[package]
name = "native-metal-bridge"
version = "0.1.0"
edition = "2024"
rust-version = "1.98"
[workspace]
[lib]
crate-type = ["staticlib"]
path = "$W/bridge/NativeMetalBridge.rs"
[dependencies]
metal2vulkan = { path = "$M2V/crates/metal2vulkan", features = ["ash"] }
metal2vulkan-runtime = { path = "$M2V/crates/metal2vulkan-runtime" }
libc = "0.2"
sha2 = { version = "0.10", features = ["asm"] }
[profile.release]
panic = "unwind"
debug = 1
${PROFILE_EXTRA}
EOF
export NMB_FIXTURE_AIR=$OUT/runtime_examples.air NMB_FC_AIR=$OUT/function_constant.air NMB_SCANOUT_AIR=$OUT/scanout_convert.air NMB_RUNTIME_ID=tb375fc-$ID
export IPHONEOS_DEPLOYMENT_TARGET=16.0 SDKROOT=$SDK
export CC_aarch64_apple_ios=$A/clang AR_aarch64_apple_ios=$A/llvm-ar
export CFLAGS_aarch64_apple_ios="-target arm64-apple-ios16.0 -isysroot $SDK"
export CARGO_TARGET_AARCH64_APPLE_IOS_LINKER=$A/clang
cargo +1.98.0 build --release --manifest-path "$OUT/Cargo.toml" --target aarch64-apple-ios --target-dir "$OUT/target"
echo BRIDGE-OK
