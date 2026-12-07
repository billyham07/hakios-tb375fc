#!/usr/bin/env bash
# Write work/ipados27-images/{os,systemos}.apfs into tb_ipados (sdc83) and verify by device-side sha256.
# Layout (MiB offsets in sdc83): OS at 0, SystemOS at 9168 (= LUN2 LBA 14393088 / 16740096).
set -uo pipefail
cd /root/tb375fc-adb/ipados-port
I=work/ipados27-images
A="adb -s HA25JSNJ"
dev=$($A shell su -c "readlink -f /dev/block/by-name/tb_ipados" | tr -d "\r")
[ "$dev" = /dev/block/sdc83 ] || { echo "tb_ipados is $dev"; exit 1; }
start=$($A shell su -c "cat /sys/class/block/sdc83/start" | tr -d "\r")
[ "$start" = $((14393088*8)) ] || { echo "sdc83 start $start"; exit 1; }
for spec in "os 0" "systemos 9168"; do
  set -- $spec; k=$1; off=$2
  f=$I/$k.apfs; mib=$(( $(stat -c %s $f) / 1048576 ))
  [ $(( mib * 1048576 )) = $(stat -c %s $f) ] || { echo "$k not MiB aligned"; exit 1; }
  want=$(sha256sum $f | cut -d" " -f1)
  have=$($A shell su -c "sh /data/local/tmp/sumrange.sh $off $mib" | tr -d "")
  if [ "$have" = "$want" ]; then echo "$k already present ($mib MiB at $off)"; continue; fi
  echo "== write $k $mib MiB at $off MiB $(date +%T)"
  $A exec-in su -c "dd of=$dev bs=1048576 seek=$off conv=fsync 2>/dev/null" < $f || { echo "write failed"; exit 2; }
  have=$($A shell su -c "sh /data/local/tmp/sumrange.sh $off $mib" | tr -d "")
  echo "$k readback $have $([ "$have" = "$want" ] && echo MATCH || echo MISMATCH) $(date +%T)"
  [ "$have" = "$want" ] || exit 3
done
echo done
