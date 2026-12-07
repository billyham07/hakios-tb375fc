#!/bin/bash
# metal2vulkan d9236a8a (RUNTIME_VERSION 2342) + AdrenoMetal fix/main-runtime-development-d923 (1a241f2): its bridge, its frontend
# and its one cumulative runtime patch 0045-main-runtime-on-development-d9236a8a.patch, which replaces 0002-0041.
# Was: metal2vulkan 555b13d5 + AdrenoMetal 73d582f bridge (lowering thread, commit submission, warm pass,
# compile on the asking thread), carrying Ken-u/MaliMetal@ed4d549's message-kind table.
# Ken's YCbCr runtime patches 0100/0101 are not applied: upstream skips unchanged planes itself (ycbcr.rs),
# and the device filter (mali-ycbcr-filter=device) was not the default.
# usage: TB375FC_METAL_WORK=work/metal-ios-m2vd923 bash devices/tb375fc/userland/metal/build-bridge-m2vd923.sh
set -euo pipefail
ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/../../../.." && pwd)"
W=${TB375FC_METAL_WORK:-$ROOT/work/metal-ios-m2vd923}
case $W in /*) ;; *) W=$ROOT/$W ;; esac
MM=$ROOT/work/references/ken-malimetal
AM=$ROOT/work/references/AdrenoMetal
AREV=1a241f23f7260e4c1751cc993704cfd11581622b
MREV=d9236a8a11d3b90a1aa27b54e2d74d3891c4d2e5
A=/usr/lib/llvm-19/bin
SDK=$ROOT/work/toolchains/theos/sdks/iPhoneOS16.5.sdk
export RUSTUP_HOME=$W/rust/rustup CARGO_HOME=$W/rust/cargo
export PATH=$CARGO_HOME/bin:$PATH
M2V=$W/m2v
OUT=$W/bridge-build
mkdir -p "$OUT" "$W/bridge" "$W/frontend"
test "$(git -C "$M2V" rev-parse HEAD)" = $MREV
if [ ! -f "$M2V/.tb375fc-patched" ]; then
 git -C "$AM" show "$AREV:bridge/patches/0045-main-runtime-on-development-d9236a8a.patch" | git -C "$M2V" apply -
 touch "$M2V/.tb375fc-patched"
fi
# TB375FC: answer Metal's 16 for minimumLinearTextureAlignmentForPixelFormat: (and the bytes-per-row SPI and the
# device's private linear alignment, which derive from it), as the 720ef1ce runtime did. On PanVK the probe finds
# 4096 (the host-import image's memory alignment); with that answer backboardd's CoreAnimation never rendered a
# layer (0 commits, black screen; m2v555-20261114/props). Textures at 16 are still made, in place or shadowed.
python3 - "$M2V" <<'PY'
from pathlib import Path
import sys
p=Path(sys.argv[1])/'crates/metal2vulkan-runtime/src/texture/linear_alignment.rs'
s=p.read_text()
old='''    pub(crate) fn linear_texture_alignment(&self, pf: PixelFormat) -> u64 {
        let shared = self.shared();'''
new='''    pub(crate) fn linear_texture_alignment(&self, pf: PixelFormat) -> u64 {
        // TB375FC: Metal's 16, not the probe's (see build-bridge-m2vd923.sh).
        if std::env::var_os("M2V_LINEAR_ALIGNMENT_PROBE").is_none() {
            let _ = pf;
            return LINEAR_ALIGNMENT;
        }
        let shared = self.shared();'''
if 'M2V_LINEAR_ALIGNMENT_PROBE' not in s:
    assert s.count(old)==1
    p.write_text(s.replace(old,new))
PY
# TB375FC: no VK_EXT_host_image_copy unless M2V_HOST_IMAGE_COPY is set. With it a new Shared texture was zeroed and read back
# through PanVK's host copies (WC mappings of the image's memory), and a render into it read back with 16-848 of 4096 pixels still
# zero, in 64-byte lines, in 7 of 12 processes; a texture over a Shared buffer never (m2v555-20261114/cohere4, cohere5). Without it
# the texture is zeroed by a clear and its getBytes copies through a submission, as on the 720ef1ce runtime.
python3 - "$M2V" <<'PY'
from pathlib import Path
import sys
p=Path(sys.argv[1])/'crates/metal2vulkan-runtime/src/device/create.rs'
s=p.read_text()
old='''    supported: impl FnOnce() -> bool,
) -> bool {
    names.iter().all(|&name| listed.contains(name)) && supported()
}'''
new='''    supported: impl FnOnce() -> bool,
) -> bool {
    // TB375FC: off unless M2V_HOST_IMAGE_COPY is set (see build-bridge-m2vd923.sh).
    std::env::var_os("M2V_HOST_IMAGE_COPY").is_some()
        && names.iter().all(|&name| listed.contains(name))
        && supported()
}'''
if 'M2V_HOST_IMAGE_COPY' not in s:
    assert s.count(old)==1
    p.write_text(s.replace(old,new))
PY
for f in NativeMetalBridge.rs NativeMetalObjects.rs NativeMetalPurge.rs NativeMetalBridge.h NativeMetalObjects.h; do
 git -C "$AM" show "$AREV:bridge/$f" > "$W/bridge/$f"
done
cp "$MM/metal-plugin/bridge/scanout_convert.ll" "$W/bridge/"
python3 "$ROOT/devices/tb375fc/userland/metal/port-bridge-kinds.py" "$MM/metal-plugin/bridge/NativeMetalObjects.rs" "$W/bridge/NativeMetalObjects.rs"
# TB375FC: BatchOrderPolicy::Exact unless M2V_BATCH_ORDER_ENDS is set. Under Ends (the default, for drivers that run no two
# submissions of a queue side by side) every batch ends with a barrier on all its commands, so on PanVK a frame's vertex and tiler
# work waited for the whole of the frame before: GPU time per frame was lower than the 720ef1ce runtime's at every load, yet heavy
# (blur) frames took three vsyncs 3.5 times as often and CoreAnimation kept one frame in flight where the old one kept two
# (m2v555-20261114/tel1, tlkpx.py). Exact plans a barrier for each access that depends on an earlier batch's, as within a batch.
python3 - "$W/bridge/NativeMetalObjects.rs" <<'PY'
from pathlib import Path
import sys
p=Path(sys.argv[1]); s=p.read_text()
old='''        options.policy.pipeline_waits = metal2vulkan::device::PipelineWaitPolicy::Exact;
'''
new=old+'''        // TB375FC: batches ordered by their dependencies, not their ends (see build-bridge-m2vd923.sh).
        if std::env::var_os("M2V_BATCH_ORDER_ENDS").is_none() {
            options.policy.batch_order = metal2vulkan::device::BatchOrderPolicy::Exact;
        }
'''
if 'M2V_BATCH_ORDER_ENDS' not in s:
    assert s.count(old)==1
    p.write_text(s.replace(old,new))
PY
# TB375FC: HeapAnswerPolicy::Metal unless M2V_HEAP_ANSWERS_DEVICE is set. Under Device (the default since RUNTIME_VERSION 2097)
# heapTextureSizeAndAlign answered the PanVK image's 22966272/4096 for the 2944x1840 BGRA8 texture where 555b13d5 and the
# 720ef1ce runtime answer Metal's 22118400/128; it was the one answer of metal-props that differed, and with it backboardd's
# CoreAnimation committed nothing (c0/0, 0 frames; m2v7ef-20261115/new, props).
python3 - "$W/bridge/NativeMetalObjects.rs" <<'PY'
from pathlib import Path
import sys
p=Path(sys.argv[1]); s=p.read_text()
old='''        options.policy.pipeline_waits = metal2vulkan::device::PipelineWaitPolicy::Exact;
'''
new=old+'''        // TB375FC: Metal's heap texture sizes and alignments (see build-bridge-m2vd923.sh).
        if std::env::var_os("M2V_HEAP_ANSWERS_DEVICE").is_none() {
            options.policy.heap_answers = metal2vulkan::device::HeapAnswerPolicy::Metal;
        }
'''
if 'M2V_HEAP_ANSWERS_DEVICE' not in s:
    assert s.count(old)==1
    p.write_text(s.replace(old,new))
PY
# The frontend is AdrenoMetal's own at $AREV (matched to this runtime: surface imports in place, holds, waits,
# encoding thread), plus what the TB375FC plugin uses of Ken-u's (port-frontend-tb375fc.py). Ken's frontend
# (AdrenoMetal a11aeb9 + Ken) on this runtime left CoreAnimation committing nothing (black screen).
rm -rf "$W/frontend"; mkdir -p "$W/frontend/bridge"
for f in NativeBridgeMetalFrontend.mm NativeBridgeMetalFrontend.h NativeRenderServer.h SharedShaderCache.h QueuePriority.h NativeGpuTrace.h NativeGpuLatency.h LICENSE; do
 git -C "$AM" show "$AREV:$f" > "$W/frontend/$f"
done
python3 "$ROOT/devices/tb375fc/userland/metal/port-frontend-tb375fc.py" "$W/frontend"
# The frontend includes "bridge/NativeMetalObjects.h" next to itself.
cp "$W/bridge/NativeMetalBridge.h" "$W/bridge/NativeMetalObjects.h" "$W/frontend/bridge/"
python3 - "$M2V" "$W/bridge" "$OUT" <<'PY'
from pathlib import Path
import sys,subprocess
m,b,o=map(Path,sys.argv[1:])
files={
 'runtime_examples':m/'crates/metal2vulkan-validation/fixtures/public/examples/runtime_examples.ll',
 'function_constant':m/'crates/metal2vulkan-validation/fixtures/public/kernel_function_constant_gate_fold.ll',
 'scanout_convert':b/'scanout_convert.ll'}
for name,p in files.items():
 s=p.read_text().replace('captures(none)','nocapture')
 target=o/(name+'.ll');target.write_text(s)
 subprocess.run(['/usr/lib/llvm-19/bin/llvm-as',str(target),'-o',str(o/(name+'.air'))],check=True)
PY
ID=$(git -C "$M2V" diff | sha256sum | cut -c1-32)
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
EOF
export NMB_FIXTURE_AIR=$OUT/runtime_examples.air NMB_FC_AIR=$OUT/function_constant.air NMB_SCANOUT_AIR=$OUT/scanout_convert.air NMB_RUNTIME_ID=tb375fc-$ID
export IPHONEOS_DEPLOYMENT_TARGET=16.0 SDKROOT=$SDK
export CC_aarch64_apple_ios=$A/clang AR_aarch64_apple_ios=$A/llvm-ar
export CFLAGS_aarch64_apple_ios="-target arm64-apple-ios16.0 -isysroot $SDK"
export CARGO_TARGET_AARCH64_APPLE_IOS_LINKER=$A/clang
cargo +1.98.0 build --release --manifest-path "$OUT/Cargo.toml" --target aarch64-apple-ios --target-dir "$OUT/target"
echo BRIDGE-OK
