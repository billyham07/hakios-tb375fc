#!/usr/bin/env bash
# TB375FC stage0 device steps. Each subcommand does exactly one thing; none reboots.
#   precheck            read-only: boot_a/backup hashes, slot metadata, battery
#   reset-precheck      read-only: require the paired LK/TEE used to derive reset ABI
#   write <build-dir>   WRITES boot_a (ADB root dd of the full 64 MiB candidate + readback)
#   collect             read-only after boot: stage0 property, kernel, slot, root
#   restore             WRITES boot_a back to the exact pre-experiment backup (+ readback)
# Rebooting is never done here: it needs a separate, explicit user confirmation.
# Fastboot fallback if the device does not come back (run on host, device in Fastboot):
#   $FASTBOOT -s "$SERIAL" flash boot_a "$BACKUP" && $FASTBOOT -s "$SERIAL" reboot
set -euo pipefail
PROJECT_ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
source "$PROJECT_ROOT/../bin/common.sh"
BACKUP="$PROJECT_ROOT/../.local/postinstall/root-gapps/post-root-backup/boot_a.img"
BACKUP_SHA=eaa05f16578fb9c70a7931b87577096509ee4423d11db43b41abfb044e97e2bf
PART=/dev/block/by-name/boot_a
TMP=/data/local/tmp/tb375fc-stage0-boot.img
umask 077

root() { adb_s exec-out su -c "$1"; }
part_sha() { root "sha256sum $PART" | awk '{print $1}'; }
reset_firmware_matches() {
  local lk_hash tee_hash
  lk_hash="$(root 'sha256sum /dev/block/by-name/lk_a' | awk '{print $1}')"
  tee_hash="$(root 'sha256sum /dev/block/by-name/tee_a' | awk '{print $1}')"
  [[ "$lk_hash" == c944247d201586107f447e3a2fbbca6f3ccbfee682019e335eff74a9aa8e33a8 &&
     "$tee_hash" == 8b3a340bba0827d3a4a4b9e6e6648d4c62e37dbf9207bdec173091fac4dc2c60 ]] || {
    echo 'LK/TEE differs from the exact reset ABI evidence; refusing reset candidate' >&2; return 1;
  }
  echo 'paired LK/TEE reset ABI hashes match'
}
evidence_dir() {
  local d="$PROJECT_ROOT/work/evidence/stage0-$1-$(date -u +%Y%m%dT%H%M%SZ)"
  mkdir -p "$d"
  printf '%s\n' "$d"
}

write_image() { # <image> <expected sha>
  local image="$1" want="$2" got
  [[ "$(stat -c %s "$image")" == 67108864 ]] || { echo 'image must be exactly 64 MiB' >&2; exit 1; }
  [[ "$(sha256sum "$image" | awk '{print $1}')" == "$want" ]] || { echo 'host image hash mismatch' >&2; exit 1; }
  adb_s push "$image" "$TMP" >/dev/null
  got="$(root "sha256sum $TMP" | awk '{print $1}')"
  [[ "$got" == "$want" ]] || { root "rm -f $TMP"; echo "pushed copy hash mismatch: $got" >&2; exit 1; }
  root "dd if=$TMP of=$PART bs=4194304 conv=fsync 2>&1 && sync"
  root "rm -f $TMP"
  got="$(part_sha)"
  printf 'boot_a readback sha256: %s\n' "$got"
  [[ "$got" == "$want" ]] || { echo 'READBACK MISMATCH: run restore now, do not reboot' >&2; exit 2; }
}

cmd="${1:-}"
case "$cmd" in
  reset-precheck)
    need_device
    reset_firmware_matches
    ;;
  precheck)
    need_device
    d="$(evidence_dir precheck)"
    root "sha256sum $PART /dev/block/by-name/init_boot_a /dev/block/by-name/vbmeta_a; \
      blockdev --getsize64 $PART; getprop ro.boot.slot_suffix; getprop sys.boot_completed; \
      cat /sys/class/power_supply/battery/capacity" | tee "$d/state.txt"
    root "dd if=/dev/block/by-name/misc bs=2048 skip=1 count=1 2>/dev/null" | head -c 32 > "$d/misc-bootctrl.bin"
    od -A d -t x1 "$d/misc-bootctrl.bin" | tee -a "$d/state.txt"
    [[ "$(part_sha)" == "$BACKUP_SHA" ]] && echo 'boot_a matches rollback backup' || echo 'boot_a DIFFERS from backup'
    ;;
  write)
    need_device
    build="$(cd "${2:?stage0 build dir}" && pwd)"
    python3 -c 'import json,sys; r=json.load(open(sys.argv[1])); sys.exit(0 if r["passed"] else 1)' "$build/result.json"
    python3 -c 'import json,sys; r=json.load(open(sys.argv[1])); sys.exit("QEMU-only image: refusing device write" if r.get("qemu_only") or "qemu" in r.get("variant", "") else 0)' "$build/result.json"
    variant="$(python3 -c 'import json,sys; print(json.load(open(sys.argv[1]))["variant"])' "$build/result.json")"
    if [[ "$variant" == ufs-link-reset || "$variant" == ufs-link-reset-read || "$variant" == ufs-link-reset-read-m1a || "$variant" == ufs-link-reset-read-m1b ]]; then
      reset_firmware_matches
    fi
    [[ "$(part_sha)" == "$BACKUP_SHA" ]] || { echo 'boot_a no longer matches the rollback backup; refusing' >&2; exit 1; }
    [[ "$(sha256sum "$BACKUP" | awk '{print $1}')" == "$BACKUP_SHA" ]] || { echo 'host backup damaged' >&2; exit 1; }
    if python3 -c 'import json,sys; sys.exit(0 if json.load(open(sys.argv[1])).get("display_snapshot_readonly") else 1)' "$build/result.json"; then
      vendor_hash="$(root 'sha256sum /dev/block/by-name/vendor_boot_a' | awk '{print $1}')"
      [[ "$vendor_hash" == e1693860bb893176b8fa1701ae4519e2e03019a8d81cda2fcba672dc6f6a7098 ]] || {
        echo 'vendor_boot differs from the exact display module audit; refusing' >&2; exit 1;
      }
    fi
    image="$build/boot-candidate/boot-v4-UNSIGNED-OFFLINE.img"
    write_image "$image" "$(python3 -c 'import json,sys; print(json.load(open(sys.argv[1]))["boot_candidate_sha256"])' "$build/result.json")"
    echo 'stage0 candidate written to boot_a; NOT rebooted'
    ;;
  collect)
    need_device
    d="$(evidence_dir collect)"
    root "getprop sys.boot_completed; getprop ro.boot.slot_suffix; uname -r; id; sha256sum $PART" | tee "$d/state.txt"
    root "cat /proc/device-tree/chosen/tb375fc,stage0" > "$d/stage0-property.bin" || true
    root "dd if=/dev/block/by-name/misc bs=2048 skip=1 count=1 2>/dev/null" | head -c 32 > "$d/misc-bootctrl.bin"
    python3 - "$d" <<'PY'
import json, struct, sys
d = sys.argv[1]
raw = open(d + '/stage0-property.bin', 'rb').read()
names = ['x0', 'x1', 'x2', 'x3', 'CurrentEL', 'SCTLR', 'HCR_EL2', 'CNTFRQ', 'CNTPCT', 'MIDR',
         'MPIDR', 'DAIF', 'CTR', 'ID_AA64MMFR0', 'ID_AA64PFR0', 'stage0_base', 'linux_entry']
res = {'property_bytes': len(raw)}
if len(raw) == 16 + 8 * 17 and struct.unpack('>4I', raw[:16]) == (0x53304431, 1, 17, 0):
    res['diag'] = {n: hex(v) for n, v in zip(names, struct.unpack('>17Q', raw[16:]))}
res['present'] = 'diag' in res
open(d + '/stage0-diag.json', 'w').write(json.dumps(res, indent=2) + '\n')
print(json.dumps(res, indent=2))
PY
    printf 'evidence: %s\n' "$d"
    ;;
  restore)
    need_device
    write_image "$BACKUP" "$BACKUP_SHA"
    echo 'boot_a restored to the pre-experiment backup; NOT rebooted'
    ;;
  *)
    sed -n '2,10p' "$0" >&2
    exit 64
    ;;
esac
