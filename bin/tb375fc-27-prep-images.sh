#!/usr/bin/env bash
# Wait for the 24A446 OS / SystemOS AEA downloads, decrypt them with blacktop/ipsw, check raw APFS and the
# OS profile image pins. Output: work/ipados27-images/{os,systemos}.apfs
set -uo pipefail
cd /root/tb375fc-adb/ipados-port
IPSW=work/uefi/UniXNU/out/ipsw/24A446
OUT=work/ipados27-images
mkdir -p "$OUT"
until [ -f /tmp/ipsw-fetch.done ]; do sleep 20; done
[ "$(cat /tmp/ipsw-fetch.done)" = 0 ] || { echo "fetch failed"; tail -20 /tmp/ipsw-fetch.log; exit 1; }
declare -A NAME=([os]=043-68950-668.dmg.aea [systemos]=043-69086-713.dmg.aea)
declare -A PIN=([os]=8a12cdad43f8f0d33dadcf01a800a560222baf40c05f71374c460ba57ba3a739 [systemos]=d5b4873d35c85f96eaafaa31c59602b485afe33b5067eff1af67ba31204cdb4a)
for k in os systemos; do
  a=$IPSW/${NAME[$k]}
  [ -f "$a" ] || { echo "missing $a"; exit 1; }
  rm -rf "$OUT/dec-$k"; mkdir -p "$OUT/dec-$k"
  echo "== decrypt $k $(date +%T)"
  ipsw fw aea -o "$OUT/dec-$k" "$a" 2>&1 | sed -E "s/[A-Za-z0-9+\/=]{40,}/<redacted>/g" | tail -3
  f=$(find "$OUT/dec-$k" -type f | head -1)
  [ -n "$f" ] || { echo "no output for $k"; exit 1; }
  mv "$f" "$OUT/$k.apfs"; rm -rf "$OUT/dec-$k"
  magic=$(dd if="$OUT/$k.apfs" bs=1 skip=32 count=4 2>/dev/null)
  size=$(stat -c %s "$OUT/$k.apfs")
  sum=$(sha256sum "$OUT/$k.apfs" | cut -d" " -f1)
  echo "$k: magic@32=$magic size=$size sha256=$sum pin=${PIN[$k]} $([ "$sum" = "${PIN[$k]}" ] && echo PIN-MATCH || echo PIN-DIFF)"
done
echo "== done $(date +%T)"
