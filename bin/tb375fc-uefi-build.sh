#!/usr/bin/env bash
# UniXNU route: build the TB375FC Mu-Silicium FD and a stage0 candidate that chains it.
#   bash bin/tb375fc-uefi-build.sh [OUT]      (run on wo4 from the project root)
#   python3 bin/devloop.py OUT/offline-stage0 --wait 300 --note "..."
# One-time setup (done 2026-11-08): work/uefi/mu-tb375fc = clone of uefi-tb365fc 432ddec with
# submodules, Mu_Basecore patches from Resources/MuPatches applied, stuart --setup/--update, venv in
# work/uefi/venv; work/uefi/UniXNU = UniXNU 5dc00d2 with drivers/DarwinBoot.
# The platform packages are regenerated from the TB365FC ones each build (bin/tb375fc-uefi-port.py).
set -euo pipefail
ROOT=$(cd "$(dirname "$0")/.." && pwd)
MU=$ROOT/work/uefi/mu-tb375fc
OUT=${1:-$ROOT/work/artifacts/tb375fc-uefi-$(date -u +%Y%m%dT%H%M%SZ)}
WDT=${WDT:-30}
mkdir -p "$OUT"
python3 "$ROOT/bin/tb375fc-uefi-port.py" "$MU" "$ROOT/work/evidence/20261105T073419Z/fdt.dtb"
(
  cd "$MU"
  source ../venv/bin/activate
  export TB375FC_PACKAGE_PATHS=$MU/../UniXNU/package:$MU/../UniXNU/drivers/DarwinBoot
  python3 Platforms/Lenovo/tb375fcPkg/DeviceBuild.py TARGET=DEBUG ENABLE_SECUREBOOT=0 \
    FD_BASE=0x130000000 FD_SIZE=0x400000 FD_BLOCKS=0x400 DEVICE_MODEL=0 > "$OUT/uefi-build.log" 2>&1
) || { echo "UEFI build failed: $OUT/uefi-build.log"; exit 1; }
cp "$MU/Build/tb375fcPkg/DEBUG_CLANGPDB/FV/SILICIUM_UEFI.fd" "$OUT/"
source "$ROOT/work/env.sh"
ITEMS=("uefi=$OUT/SILICIUM_UEFI.fd")
if [ -n "${UNIXNU_PAYLOAD:-}" ]; then
  # UniXNU payload FAT (unixnu build payload): LZMA (Mu BaseTools LzmaCompress, the format of
  # MdeModulePkg's decoder) behind a 16-byte 'TBLZ' header; BootRamdiskDxe expands it.
  "$MU/Mu_Basecore/BaseTools/Bin/Mu-Basetools_extdep/Linux-x86/LzmaCompress" -e "$UNIXNU_PAYLOAD" -o "$OUT/payload.lzma"
  python3 - "$UNIXNU_PAYLOAD" "$OUT/payload.lzma" "$OUT/payload.tblz" <<'PY'
import struct, sys
from pathlib import Path
raw, packed = Path(sys.argv[1]).stat().st_size, Path(sys.argv[2]).read_bytes()
assert raw % 512 == 0 and raw < 1 << 32
Path(sys.argv[3]).write_bytes(b'TBLZ' + struct.pack('<III', raw, len(packed), 0) + packed)
print(f'payload {raw} -> {len(packed)} bytes (TBLZ)')
PY
  ITEMS+=("fat=$OUT/payload.tblz")
fi
python3 "$ROOT/work/sources/hakios-xnu-kernel/xnuloader/mkpayload.py" -o "$OUT/payload.bin" --no-version "${ITEMS[@]}"
IPADOS_XNU_PAYLOAD=$OUT/payload.bin STAGE0_UEFI=1 python3 "$ROOT/bin/ipados-stage0-build.py" \
  --variant ufs-link-reset-read-m1b --xnu-checkpoint 0 --wdt "$WDT" --display-console \
  --out "$OUT/offline-stage0" > "$OUT/stage0.log" 2>&1 || { echo "stage0 build failed: $OUT/stage0.log"; exit 1; }
echo "$OUT/offline-stage0"
