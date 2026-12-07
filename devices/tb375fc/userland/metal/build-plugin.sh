#!/bin/bash
set -euo pipefail
ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/../../../.." && pwd)"
W=${TB375FC_METAL_WORK:-$ROOT/work/metal-ios}
MM=$ROOT/work/references/ken-malimetal
A=/usr/lib/llvm-19/bin
SDK=$ROOT/work/toolchains/theos/sdks/iPhoneOS16.5.sdk
OUT=$W/out
mkdir -p "$OUT/HakiosMetal.bundle"
# Always regenerate the pinned 720ef1ce frontend from the pristine reference
# checkout so incremental plugin rebuilds cannot accumulate duplicate edits.
if [ "$(git -C "$W/m2v" rev-parse HEAD)" = 720ef1ce9ae2a2068999a8675717418b9416283e ]; then
 cp "$MM/metal-plugin/frontend/NativeBridgeMetalFrontend.mm" "$W/frontend/NativeBridgeMetalFrontend.mm"
 cp "$MM/metal-plugin/frontend/NativeBridgeMetalFrontend.h" "$W/frontend/NativeBridgeMetalFrontend.h"
 rm -f "$W/frontend/NativeBridgeMetalFrontend.mm.orig" "$W/frontend/NativeBridgeMetalFrontend.mm.rej"
fi
# Ken-u frontend has only a size guard for the iOS 17 _MTLDevice ABI; it
# allocates the subclass dynamically, so it uses iOS 16's real base size.
python3 - "$W/frontend/NativeBridgeMetalFrontend.mm" <<'PY'
from pathlib import Path
import sys
p=Path(sys.argv[1]);s=p.read_text()
a='if(!base || class_getInstanceSize(base)!=536){NBLOG(@"native-metal: unexpected _MTLDevice ABI");return nil;}'
b='if(!base){NBLOG(@"native-metal: no _MTLDevice");return nil;}'
if a in s: s=s.replace(a,b)
else: assert b in s
p.write_text(s)
PY
# Only the Ken/720ef1ce frontend has this replay/scheduling lifecycle.
# Apply unified patches against the pristine frontend BEFORE patch-frontend-ios16.py
# so context lines (e.g. @synchronized(self) replaced by PR #79) always match cleanly.
if [ "$(git -C "$W/m2v" rev-parse HEAD)" = 720ef1ce9ae2a2068999a8675717418b9416283e ]; then
 if ! grep -q 'TB375FCCommandFence.h' "$W/frontend/NativeBridgeMetalFrontend.mm"; then
  patch --batch --fuzz=0 -d "$W/frontend" -p1 < "$ROOT/devices/tb375fc/patches/m4-command-buffer-fence.patch"
 fi
 alignment_patch=$ROOT/devices/tb375fc/patches/m4-metal-producer-alignment.patch
 if patch --dry-run --forward --batch --fuzz=0 -d "$W/frontend" -p1 < "$alignment_patch" >/dev/null; then
  patch --forward --batch --fuzz=0 -d "$W/frontend" -p1 < "$alignment_patch"
 else
  patch --dry-run --reverse --force --fuzz=0 -d "$W/frontend" -p1 < "$alignment_patch" >/dev/null
 fi
fi
python3 "$ROOT/devices/tb375fc/userland/metal/patch-frontend-ios16.py" "$W/frontend" "$ROOT/work/references/scion-hackios-xnu/tools/m2v/adrenometal-ios16.patch"
FLAGS=(-I"$ROOT/devices/tb375fc/userland/metal" -target arm64-apple-ios16.0 -isysroot "$SDK" -O2 -g0 -std=c++17 -fobjc-arc -Wall -Wextra -Wno-deprecated-declarations -Wno-unused-parameter -Wno-unused-variable -Wno-unused-function -Wno-unused-but-set-variable -I"$W" -I"$ROOT/devices/tb375fc/drivers/gpu" -fuse-ld=lld -B"$A" -Wl,-adhoc_codesign)
BRIDGE=$W/bridge-build/target/aarch64-apple-ios/release/libnative_metal_bridge.a
# the m2v555 frontend's work-counts reader (port-frontend-tb375fc.py), for metal-cohere; the 720ef1ce frontend has none
EXPORTS=()
grep -q native_bridge_metal_work_counts_text "$W/frontend/NativeBridgeMetalFrontend.mm" && EXPORTS=(-Wl,-exported_symbol,_native_bridge_metal_work_counts_text)
"$A/clang" "${FLAGS[@]}" -bundle -Wl,-dead_strip -Wl,-exported_symbol,_nmb_selftest -Wl,-exported_symbol,_tb375fc_metal_device "${EXPORTS[@]}" \
 -x objective-c++ "$ROOT/devices/tb375fc/userland/metal/TB375FCMaliMetal.mm" "$ROOT/devices/tb375fc/userland/metal/TB375FCMetalCA.mm" "$W/frontend/NativeBridgeMetalFrontend.mm" -x none "$BRIDGE" \
 -lobjc -lc++ -framework Foundation -framework Metal -framework IOSurface -framework ImageIO -framework CoreGraphics \
 -o "$OUT/HakiosMetal.bundle/HakiosMetal"
cp "$W/build/mesa-ios/src/panfrost/vulkan/libvulkan_panfrost.dylib" "$OUT/HakiosMetal.bundle/"
python3 - "$OUT/HakiosMetal.bundle/Info.plist" <<'PY'
import plistlib,sys
with open(sys.argv[1],'wb') as f:plistlib.dump(dict(CFBundleIdentifier='local.tb375fc.HakiosMetal',CFBundleExecutable='HakiosMetal',CFBundlePackageType='BNDL',CFBundleVersion='1',NSPrincipalClass='HakiosMetalDevice',MinimumOSVersion='16.0'),f)
PY
"$A/clang" "${FLAGS[@]}" -x objective-c++ "$ROOT/devices/tb375fc/userland/metal/metal-smoke.mm" -lobjc -lc++ -framework Foundation -framework Metal -framework IOSurface -o "$OUT/metal-smoke"
sha256sum "$OUT/HakiosMetal.bundle/"* "$OUT/metal-smoke" > "$OUT/sha256.txt"
echo PLUGIN-OK
