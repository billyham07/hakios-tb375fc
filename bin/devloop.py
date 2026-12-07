#!/usr/bin/env python3
"""One unattended device round: candidate -> boot_a, arm misc request, reboot, collect, restore.

    python3 bin/devloop.py <stage0-build-dir | boot image> [--note TEXT] [--wait SECONDS]

Standing authorization: docs/experiment-policy.md "free zone". No prompts. Recovery chain:
ADB returns -> collect + restore; else Fastboot visible -> flash original boot_a + reboot;
else (watchdog should already have reset) -> report LOST and exit 3 (needs a human).
Each round appends one line to work/logs/devloop.tsv; raw files in work/logs/devloop/<id>/.
"""
import argparse, datetime, struct, zlib, fcntl, hashlib, importlib.util, json, pathlib, re, secrets, shlex, subprocess, sys, time

R = pathlib.Path(__file__).resolve().parent.parent
SERIAL = 'HA25JSNJ'
ADB = ['adb', '-s', SERIAL]
FASTBOOT = ['fastboot', '-s', SERIAL]
BACK = R.parent / '.local/postinstall/root-gapps/post-root-backup/boot_a.img'
ORIGINAL = 'eaa05f16578fb9c70a7931b87577096509ee4423d11db43b41abfb044e97e2bf'
# Firmware that must never change (need-confirmation zone). A change means something else wrote it: stop.
FIXED = {'lk_a': 'c944247d201586107f447e3a2fbbca6f3ccbfee682019e335eff74a9aa8e33a8',
         'tee_a': '8b3a340bba0827d3a4a4b9e6e6648d4c62e37dbf9207bdec173091fac4dc2c60',
         'init_boot_a': 'aa325874b5c368388d0fd1a87fa39eecf48642c8d135c8a5de2d739e7d94463b',
         'vbmeta_a': '842da241ba26ddbf65c10c2d248df8e1ac8ab998c7f958ca58c3ec2c1f513cc9',
         'vendor_boot_a': 'e1693860bb893176b8fa1701ae4519e2e03019a8d81cda2fcba672dc6f6a7098'}
TMP = '/data/local/tmp/devloop-'
TSV = R / 'work/logs/devloop.tsv'
KEYLINES = ('entry refused', 'panic(', 'pid 1 exited', 'Hello from user space', 'loader_return_after expired', 'loader orderly return', 'drivers stopped;',
            'wdt: ', 'xnu-return', 'xnu-did-not-return', 'restore not verified', 'M2c: ', 'tb375fc-key')


def sha(b): return hashlib.sha256(b).hexdigest()
def now(): return datetime.datetime.now(datetime.timezone.utc)


def candidate_boot_args(path):
    """Find the owning artifact even for offline-stage0/boot-candidate/*.img."""
    directory = path.resolve() if path.is_dir() else path.resolve().parent
    profile_metal = False
    for parent in (directory, *directory.parents):
        args = parent / 'boot-args.txt'
        if args.is_file():
            return args.read_text()
        profile = parent / 'userland-profile.json'
        if profile.is_file():
            profile_metal |= metal_enabled(json.loads(profile.read_text()).get('boot_args', ''))
        if parent == R or parent == R / 'work/artifacts':
            break
    if profile_metal:
        raise RuntimeError(f'Metal candidate has no boot-args.txt: {path}')
    return ''


def metal_enabled(boot_args):
    return any(token == 'metal=1' for token in boot_args.split())


def metal_registered_at(text):
    """Kernel uptime seconds of the first 'registered HakiosMetalDevice' line, or None."""
    for m in re.finditer(r'\[\s*([0-9]+(?:\.[0-9]+)?)\s*\]:.*registered HakiosMetalDevice', text):
        return float(m.group(1))
    if 'registered HakiosMetalDevice' in text:
        return 0.0
    return None
def module(name, path):
    s = importlib.util.spec_from_file_location(name, path); m = importlib.util.module_from_spec(s); s.loader.exec_module(m); return m


class Round:
    def __init__(self, out):
        self.out = out; out.mkdir(parents=True)
        self.events = (out / 'events.log').open('a')

    def log(self, msg):
        line = f'{now().isoformat()} {msg}'
        self.events.write(line + '\n'); self.events.flush(); print(line, flush=True)

    def run(self, args, timeout=120, check=True, data=False):
        p = subprocess.run([str(a) for a in args], stdout=subprocess.PIPE, stderr=subprocess.PIPE, timeout=timeout)
        if check and p.returncode:
            raise RuntimeError(f'{args[:4]} exit {p.returncode}: {p.stderr.decode(errors="replace")[-300:]}')
        return p.stdout if data else p.stdout.decode(errors='replace').replace('\r', '')

    def su(self, cmd, timeout=120, check=True):
        return self.run(ADB + ['shell', '-T', 'su -c ' + shlex.quote(cmd)], timeout, check)

    def su_bin(self, cmd, timeout=120):
        return self.run(ADB + ['exec-out', 'su', '-c', cmd], timeout, data=True)

    def adb_ready(self):
        try:
            return subprocess.run(ADB + ['get-state'], capture_output=True, timeout=10).stdout.strip() == b'device'
        except subprocess.TimeoutExpired:
            return False

    def fastboot_ready(self):
        try:
            return SERIAL.encode() in subprocess.run(['fastboot', 'devices'], capture_output=True, timeout=10).stdout
        except subprocess.TimeoutExpired:
            return False

    def state(self):
        parts = ['boot_a', 'misc', *FIXED]
        t = self.su('getprop ro.boot.slot_suffix; getprop sys.boot_completed; cat /proc/sys/kernel/random/boot_id; '
                    'cat /sys/class/power_supply/battery/capacity; sha256sum ' + ' '.join('/dev/block/by-name/' + p for p in parts))
        lines = t.splitlines()
        return {'slot': lines[0], 'completed': lines[1], 'boot_id': lines[2], 'battery': int(lines[3]),
                'hashes': {p: h for h, p in re.findall(r'([0-9a-f]{64})\s+/dev/block/by-name/(\w+)', t)}}

    def write(self, name, data, part, seek, bs):
        path = TMP + name + '.bin'; local = self.out / (name + '.bin')
        local.write_bytes(data)
        self.run(ADB + ['push', local, path], 300)
        if self.su('sha256sum ' + path).split()[0] != sha(data):
            raise RuntimeError(name + ': pushed copy differs')
        out = self.su(f'dd if={path} of=/dev/block/by-name/{part} bs={bs} seek={seek} conv=fsync 2>&1; sync; rm -f {path}', 300)
        if f'{len(data)} bytes' not in out:
            raise RuntimeError(name + ': dd short or failed: ' + out[-200:])
        if part != 'misc':
            local.unlink()

    def restore(self, boot, misc, geometry):
        """Retry idempotent writes only if ADB disappears during LOS recovery."""
        for attempt in range(3):
            try:
                if self.su('sha256sum /dev/block/by-name/boot_a').split()[0] != ORIGINAL:
                    self.write('restore', boot, 'boot_a', 0, 4194304)
                self.write('misc-tail', misc[geometry['tail_offset_bytes']:], 'misc', geometry['tail_partition_lba'], 4096)
                final = self.state()
                return final['hashes']['boot_a'] == ORIGINAL and final['hashes']['misc'] == sha(misc)
            except RuntimeError as e:
                detail = str(e).lower()
                transient = ('adb' in detail and any(s in detail for s in (
                    'failed to read copy response: eof', 'error: closed', 'device offline',
                    'device not found', f"device '{SERIAL.lower()}' not found"))
                    or detail.rstrip().endswith('exit 255:'))   # adbd restarting: shell exits 255 with no output (20261126T162216Z)
                if not transient or attempt == 2:
                    raise
                self.log('ADB dropped during restore; waiting for LineageOS before retrying')
                if self.wait_boot('', 100) is None:
                    raise

    def wait_boot(self, old_id, limit):
        start = time.monotonic()
        while time.monotonic() - start < limit:
            time.sleep(3)
            if self.adb_ready():
                try:
                    t = self.su('getprop sys.boot_completed; cat /proc/sys/kernel/random/boot_id', 15, check=False).splitlines()
                    if len(t) >= 2 and t[0] == '1' and t[1] != old_id:
                        return round(time.monotonic() - start, 1)
                except subprocess.TimeoutExpired:
                    pass
        return None


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('candidate', type=pathlib.Path)
    ap.add_argument('--note', default='')
    ap.add_argument('--wait', type=int, default=240, help='seconds to wait for LOS after reboot (watchdog included)')
    ap.add_argument('--resident', action='store_true', help='monitor resident USB heartbeat until explicit return')
    ap.add_argument('--run-for', type=int, default=0, help='resident host observation seconds; 0 = indefinite')
    ap.add_argument('--no-usb-log', action='store_true', help='do not capture the live USB msgbuf stream (kernel tbusb>=6)')
    a = ap.parse_args()
    if a.run_for < 0 or (a.run_for and not a.resident):
        ap.error('--run-for requires --resident and must be nonnegative')
    cap = None
    lock = (R / 'work/device-experiment.lock').open('a'); fcntl.flock(lock, fcntl.LOCK_EX)
    image = a.candidate / 'boot-candidate/boot-v4-UNSIGNED-OFFLINE.img' if a.candidate.is_dir() else a.candidate
    boot_args = candidate_boot_args(a.candidate)  # validate before writing boot_a
    cand = image.read_bytes()
    if len(cand) != 64 << 20:
        sys.exit('candidate must be the full 64 MiB boot image')
    back = BACK.read_bytes()
    if sha(back) != ORIGINAL:
        sys.exit('host rollback image damaged')
    rid = now().strftime('%Y%m%dT%H%M%SZ')
    tag = 'devloop-' + rid
    r = Round(R / 'work/logs/devloop' / rid)
    res = {'id': rid, 'candidate': str(image), 'candidate_sha256': sha(cand), 'note': a.note, 'outcome': 'error'}
    placement = module('placement', R / 'bin/ipados-misc-request.py')
    protocol = module('protocol', R / 'bin/ipados-ufs-m1b-qemu-check.py')
    geometry = placement.layout(json.loads((R / 'devices/tb375fc/platform.json').read_text()))
    try:
        if not r.adb_ready() and r.fastboot_ready():
            r.log('device is in Fastboot: flashing original boot_a and rebooting before the round')
            r.run(FASTBOOT + ['flash', 'boot_a', BACK], 900); r.run(FASTBOOT + ['reboot'])
        if not r.adb_ready() and r.wait_boot('', 300) is None:
            raise RuntimeError('no ADB device before the round')
        before = r.state()
        while before['battery'] < 20:
            r.log(f'battery {before["battery"]}%: waiting to charge'); time.sleep(300); before = r.state()
        if before['slot'] != '_a' or before['completed'] != '1':
            raise RuntimeError(f'unexpected Android state {before}')
        bad = [p for p, h in FIXED.items() if before['hashes'].get(p) != h]
        if bad:
            raise RuntimeError(f'protected partitions changed outside devloop: {bad}; stopping, ask the user')
        if before['hashes']['boot_a'] != ORIGINAL:
            r.log('boot_a was left non-original by an earlier round: restoring first')
            r.write('restore-leftover', back, 'boot_a', 0, 4194304)
        misc = r.su_bin('dd if=/dev/block/by-name/misc bs=4096 count=128 2>/dev/null')
        if len(misc) != 524288:
            raise RuntimeError('misc read size')
        (r.out / 'misc-before.bin').write_bytes(misc)
        seq, token = int(time.time()) & 0xffffffff, secrets.randbits(32)
        req = protocol.request(seq, token, tag)
        armed = placement.arm(misc, req, geometry)
        r.log(f'writing candidate {sha(cand)[:12]} to boot_a')
        r.write('candidate', cand, 'boot_a', 0, 4194304)
        if r.su('sha256sum /dev/block/by-name/boot_a').split()[0] != sha(cand):
            raise RuntimeError('boot_a readback mismatch')
        r.write('request', req, 'misc', geometry['request_partition_lba'], 4096)
        placement.verify_armed(misc, r.su_bin('dd if=/dev/block/by-name/misc bs=4096 count=128 2>/dev/null'), req, geometry)
        cap = None
        if not a.no_usb_log:   # live kernel log over USB (bin/tb375fc-usb-logcap.py; user-space usbfs, no host driver)
            cap = subprocess.Popen([sys.executable, str(R / 'bin/tb375fc-usb-logcap.py'), str(r.out / 'usb-stream.log'),
                                    '--seconds', str(0 if a.resident else a.wait + 60)], stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
        boot_started = time.monotonic()
        r.log('rebooting'); r.run(ADB + ['reboot'], 30, check=False)
        if a.resident:
            control = module('usb_control', R / 'bin/tb375fc-usb-control.py')
            try:
                def resident_ended():
                    if r.fastboot_ready(): return True
                    if not r.adb_ready(): return False
                    return r.su('cat /proc/sys/kernel/random/boot_id', 15, check=False).strip() != before['boot_id']
                control.monitor(a.run_for, r.log, resident_ended)
            except Exception as e:
                r.log('resident monitor: ' + str(e) + '; waiting for watchdog/fastboot recovery')
        took = r.wait_boot(before['boot_id'], a.wait)
        res['via'] = 'adb'
        if took is None:
            if r.fastboot_ready():
                r.log('no LOS but Fastboot is visible: flashing original boot_a')
                r.run(FASTBOOT + ['flash', 'boot_a', BACK], 900); r.run(FASTBOOT + ['reboot'])
                res['via'] = 'fastboot'; took = r.wait_boot(before['boot_id'], 300)
            if took is None:
                res['outcome'] = 'LOST'
                r.log('LOST: neither ADB nor Fastboot. A human must long-press power; boot_a still holds the candidate.')
                return 3
        res['seconds_to_los'] = round(time.monotonic() - boot_started, 1)
        if cap:
            cap.terminate()
            try: cap.wait(15)
            except subprocess.TimeoutExpired: cap.kill()
            try: res['usb_log'] = json.loads((r.out / 'usb-stream.log.json').read_text())
            except Exception as e: res['usb_log'] = {'error': str(e)}
        r.log(f'LOS back after {took}s via {res["via"]}; collecting')
        after = r.su_bin('dd if=/dev/block/by-name/misc bs=4096 count=128 2>/dev/null')
        (r.out / 'misc-after.bin').write_bytes(after)
        try:
            raw = r.su_bin('cat /proc/device-tree/chosen/tb375fc,ufs-read 2>/dev/null')
            (r.out / 'read-property.bin').write_bytes(raw)
            dec = module('decoder', R / 'bin/ipados-ufs-read-result.py').decode(raw, after)
            (r.out / 'read-result.json').write_text(json.dumps(dec, indent=2) + '\n')
            tail = dec.get('m1a_tail', {}); text = tail.get('log_text', '')
            res['request_matched'] = tail.get('sequence') == seq and tail.get('tag') == tag
            res['m1a_state'] = dec.get('read', {}).get('m1a', {}).get('state_code')
        except Exception as e:  # no property: LK booted Android without stage0 output (e.g. after a watchdog reset)
            text = ''; res['decode_error'] = str(e)
        (r.out / 'xnu.log').write_text(text)
        res['log_bytes'] = len(text)
        # XNU's flight recorder (hakios.tb375fc_ufs_ro.c): the msgbuf tail it wrote every 3 s to LUN2 LBA
        # 128..135 = misc partition LBA 120..127. What is left of a run that hung (watchdog reset, no DRAM).
        fr = after[120 * 4096:128 * 4096]
        if len(fr) >= 64 and struct.unpack_from('>I', fr, 0)[0] == 0x52464254:
            _magic, _ver, fseq, flen, fms, fcrc = struct.unpack_from('>6I', fr, 0)
            body = fr[64:64 + min(flen, len(fr) - 64)]
            ok = (zlib.crc32(body) & 0xffffffff) == fcrc
            (r.out / 'flight.log').write_bytes(body)
            res['flight_record'] = {'seq': fseq, 'bytes': len(body), 'uptime_ms': fms, 'crc_ok': ok}
        res['key'] = [l.strip() for l in text.splitlines() if any(k in l for k in KEYLINES)][:12]
        logs = text
        for extra in (r.out / 'usb-stream.log', r.out / 'flight.log'):
            try:
                logs += '\n' + extra.read_text(errors='replace')
            except Exception:
                try:
                    logs += '\n' + extra.read_bytes().decode('utf-8', 'replace')
                except Exception:
                    pass
        res['metal'] = metal_enabled(boot_args)
        if res['metal']:
            at = metal_registered_at(logs)
            res['hakios_metal_registered_s'] = at
            if at is None or at > 60:
                res['invalid_reason'] = ('no registered HakiosMetalDevice within 60 s'
                                         if at is None else
                                         f'registered HakiosMetalDevice at {at:.3f}s (>60s)')
                r.log('INVALID: ' + res['invalid_reason'])
                (r.out / 'invalid').write_text(res['invalid_reason'] + '\n')
        r.log('restoring boot_a and misc tail')
        res['restored'] = r.restore(back, misc, geometry)
        if not res['restored']:
            raise RuntimeError('restore readback mismatch')
        if res.get('invalid_reason'):
            res['outcome'] = 'invalid'
            return 4
        res['outcome'] = 'returned'
        return 0
    except Exception as e:
        res['error'] = str(e); r.log('ERROR ' + str(e)); return 2
    finally:
        if cap and cap.poll() is None:
            cap.terminate()
            try: cap.wait(15)
            except subprocess.TimeoutExpired: cap.kill(); cap.wait()
        (r.out / 'result.json').write_text(json.dumps(res, indent=2) + '\n')
        new = not TSV.exists()
        with TSV.open('a') as f:
            if new:
                f.write('id\tcandidate\tnote\toutcome\tvia\tseconds\tlog_bytes\tkey_lines\n')
            f.write('\t'.join(str(x) for x in (rid, res['candidate_sha256'][:12], a.note, res['outcome'], res.get('via', ''),
                    res.get('seconds_to_los', ''), res.get('log_bytes', ''), ' | '.join(res.get('key', [])) or res.get('error', ''))) + '\n')
        print(json.dumps(res, indent=2))


if __name__ == '__main__':
    sys.exit(main())
