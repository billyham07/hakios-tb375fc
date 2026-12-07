#!/usr/bin/env bash
# Download and decrypt a data-seed workflow artifact. usage: tb375fc-27-receive-seed.sh RUN_ID
set -euo pipefail
cd /root/tb375fc-adb/ipados-port
run=$1
repo=billyham07/UniXNU-tb375fc
out=work/ipados27-images/data-seed-$run
[ -e "$out" ] && { echo "$out exists"; exit 1; }
info=$(gh api "repos/$repo/actions/runs/$run" --jq '[.conclusion,.path,.run_attempt]|@tsv')
read -r conclusion path attempt <<<"$info"
[ "$conclusion" = success ] && [ "$path" = .github/workflows/data-seed.yml ] || { echo "run $run: $info"; exit 1; }
mkdir -p "$out/encrypted"
gh run download "$run" --repo "$repo" --name "data-seed-encrypted-$run-$attempt" --dir "$out/encrypted"
want=$(python3 -c "import json,sys;print(json.load(open(sys.argv[1]))['ciphertext_sha256'])" "$out/encrypted/manifest.json")
have=$(sha256sum "$out/encrypted/seed.tar.gz.cms" | cut -d' ' -f1)
[ "$want" = "$have" ] || { echo "ciphertext hash mismatch"; exit 1; }
openssl cms -decrypt -binary -inform DER -in "$out/encrypted/seed.tar.gz.cms" \
  -inkey work/ci/public-transfer/recipient.key -out "$out/seed.tar.gz"
tar -xzf "$out/seed.tar.gz" -C "$out"
rm -f "$out/seed.tar.gz"
( cd "$out" && shasum -a 256 -c data.dbr.sha256 )
python3 -c "import json,sys;m=json.load(open(sys.argv[1]));print('uuid', m['data_volume_uuid'])" "$out/encrypted/manifest.json"
ls -la "$out"
