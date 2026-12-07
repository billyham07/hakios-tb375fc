#!/usr/bin/env bash
# One TB375FC 27-line round: [CI build + receive] -> fixture candidate -> devloop -> mrdump logs.
# usage: round.sh <label> <note> <kernel-dir-or-RUN:SHA> [extra kernel args...]
set -uo pipefail
cd /root/tb375fc-adb/ipados-port
label=$1 note=$2 src=$3
shift 3
if [[ "$src" == RUN:* ]]; then
  IFS=: read -r _ RUN SHA <<<"$src"
  DEST=work/uefi/kernel-public-$RUN
  gh run watch "$RUN" --repo billyham07/UniXNU-tb375fc --exit-status --interval 30 >/tmp/ci-$RUN.log 2>&1 \
    || { echo CI-FAILED; gh run view "$RUN" --repo billyham07/UniXNU-tb375fc --log-failed | grep -E " error:|error:" | tail -30; exit 1; }
  gh run view "$RUN" --repo billyham07/UniXNU-tb375fc --json startedAt,updatedAt --jq '"ci "+.startedAt+" -> "+.updatedAt'
  [ -f "$DEST/kernel/kernel.macho" ] || python3 work/ci/UniXNU-tb375fc-public/ci/receive-build.py "$RUN" "$SHA" "$DEST" \
    --key work/ci/public-transfer/recipient.key 2>&1 | tail -2 || exit 2
  K=$DEST/kernel/kernel.macho
else
  K=$src/kernel/kernel.macho
fi
sha256sum "$K"
args=(--kernel-arg amfi_get_out_of_my_way=1)
for a in "$@"; do args+=(--kernel-arg "$a"); done
python3 work/ci/root-owner/run-fixture.py "$K" --label "$label" \
  --trust-cache ${TRUST:-work/ci/root-owner/recovery-trust/static-system-restore.bundle} ${FIXTURE_ARGS:-} "${args[@]}" > "/tmp/$label-build.json" 2>&1 \
  || { tail -30 "/tmp/$label-build.json"; exit 3; }
C=$(python3 -c "import json;print(json.load(open('work/ci/root-owner/active-$label.json'))['candidate'])")
python3 bin/devloop.py "$C" --wait 420 --note "$note" 2>&1 | tail -4
R=$(ls -td work/logs/devloop/*/ | head -1)
python3 bin/tb375fc-mrdump-shots.py "$R/diag" --kernel-log --uefi-log 2>&1 | tail -3
echo "RUN=$R"
grep -naE '^\[(sys|sysctl|ufault|crit|exit)\]|^\[wait\]|message:|TB375FC: dyld|panic' "$R/diag/kernel.log" | head -120
