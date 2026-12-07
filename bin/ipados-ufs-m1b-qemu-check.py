#!/usr/bin/env python3
"""QEMU check: embedded XNUP returns at the requested checkpoint or after userland hello, with misc logging."""
import argparse,datetime,hashlib,importlib.util,json,os,re,struct,subprocess,sys,zlib
from pathlib import Path
ROOT=Path(__file__).resolve().parent.parent
def module(name,path):
    s=importlib.util.spec_from_file_location(name,path);m=importlib.util.module_from_spec(s);s.loader.exec_module(m);return m
def request(seq,token,tag):
    blk=bytearray(4096); tb=tag.encode()[:63]; blk[64:64+len(tb)]=tb
    struct.pack_into('>6I',blk,0,0x4d314152,1,1,seq,token,zlib.crc32(blk[64:4096])); return bytes(blk)
def main():
    parser=argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--out',type=Path,default=ROOT/'work/logs'/('m1b-qemu-'+datetime.datetime.now(datetime.timezone.utc).strftime('%Y%m%dT%H%M%SZ')))
    parser.add_argument('--checkpoint',type=int,default=1)
    parser.add_argument('--timeout',type=int,default=300)
    parser.add_argument('--next-hook',action='store_true')
    parser.add_argument('--rootfs-readonly',action='store_true',help='require M2c APFS md0 root, real PID1 file reads and rejected writes')
    parser.add_argument('--xnu-key',action='store_true',help='exercise key opt-in with physical MMIO explicitly skipped')
    parser.add_argument('--xnu-ufs-ro',action='store_true',help='require live XNU BSD block-device/userland read and negative checks')
    parser.add_argument('--rtclock',action='store_true',help='exercise isolated normal rtclock return (checkpoint 0)')
    parser.add_argument('--display-snapshot',action='store_true',help='exercise integration with physical MMIO explicitly skipped')
    parser.add_argument('--display-readprobe',action='store_true',help='exercise opt-in readprobe with physical MMIO explicitly skipped')
    args=parser.parse_args()
    if not 0 <= args.checkpoint <= 65535 or args.timeout < 1:
        parser.error('invalid checkpoint or timeout')
    if args.rtclock and args.checkpoint != 0:
        parser.error('--rtclock requires --checkpoint 0')
    if args.display_snapshot and args.display_readprobe:
        parser.error('choose --display-snapshot or --display-readprobe, not both')
    if (args.display_snapshot or args.display_readprobe) and (not args.rtclock or args.next_hook):
        parser.error('display reads require --rtclock and forbid --next-hook')
    if args.xnu_ufs_ro and (not args.rtclock or args.next_hook or args.display_snapshot or args.display_readprobe):
        parser.error('--xnu-ufs-ro requires isolated --rtclock')
    if args.xnu_key and (not args.rtclock or args.next_hook or args.xnu_ufs_ro or args.display_snapshot or args.display_readprobe):
        parser.error('--xnu-key requires isolated --rtclock')
    if args.rootfs_readonly and (not args.rtclock or args.next_hook or args.xnu_key or args.xnu_ufs_ro or args.display_snapshot or args.display_readprobe):
        parser.error('--rootfs-readonly requires isolated --rtclock without hardware opt-ins')
    out=args.out.resolve()
    if out.exists(): raise SystemExit('output exists')
    out.mkdir(parents=True)
    def run(a,**kw): return subprocess.run([str(x) for x in a],check=True,**kw)
    ent=module('cpio',ROOT/'bin/ipados-ufs-qemu-check.py').ent
    decode=module('decode',ROOT/'bin/ipados-ufs-read-result.py').decode
    init=out/'init'
    run(['clang','--target=aarch64-linux-gnu','-ffreestanding','-fno-builtin','-nostdlib','-static','-O2','-fno-pic','-fno-stack-protector','-Wall','-Werror','-fuse-ld=lld',ROOT/'stage0/qemu_init.c','-o',init])
    cpio=out/'initramfs.cpio'
    cpio.write_bytes(ent('dev',0o40755)+ent('dev/console',0o20600,rdev=(5,1))+ent('proc',0o40755)+ent('sys',0o40755)+ent('init',0o100755,init.read_bytes())+ent('TRAILER!!!',0))
    build=out/'ufs-link-reset-read-m1b-qemu'
    with (out/'build.log').open('w') as log:
        run([sys.executable,ROOT/'bin/ipados-stage0-build.py','--variant','ufs-link-reset-read-m1b-qemu','--xnu-checkpoint',str(args.checkpoint)]+(['--next-hook'] if args.next_hook else [])+(['--xnu-rtclock'] if args.rtclock else [])+(['--display-snapshot'] if args.display_snapshot else [])+(['--display-readprobe'] if args.display_readprobe else [])+(['--xnu-ufs-ro'] if args.xnu_ufs_ro else [])+(['--xnu-key'] if args.xnu_key else [])+['--out',build],stdout=log,stderr=subprocess.STDOUT)
    img=bytearray((i*37+(i//4096)*19+(i>>8))%256 for i in range(1<<20))
    placement=module('misc_request',ROOT/'bin/ipados-misc-request.py')
    geometry=placement.layout(json.loads((ROOT/'devices/tb375fc/platform.json').read_text()))
    misc_start=geometry['partition_start_lun_lba']*geometry['block_bytes']
    misc_end=misc_start+geometry['partition_bytes']
    misc_before=bytes(img[misc_start:misc_end])
    req=request(7,0x4d314200,'qemu-m1b')
    armed=placement.arm(misc_before,req,geometry)
    placement.verify_armed(misc_before,armed,req,geometry)
    img[misc_start:misc_end]=armed
    (out/'request-placement.json').write_text(json.dumps(geometry,indent=2)+'\n')
    disk=out/'lun.raw'; disk.write_bytes(img)
    print('PRE-LBA120', bytes(img[120*4096:120*4096+12]).hex(), hashlib.sha256(bytes(img)).hexdigest()[:16])
    cmd=['qemu-system-aarch64','-M','virt,virtualization=off,gic-version=3','-cpu','max','-smp','1','-m','4096','-nographic','-no-reboot','-nic','none',
         '-kernel',build/'stage0-payload.Image.gz','-initrd',cpio,
         '-append','console=ttyAMA0 earlycon=pl011,0x09000000 rdinit=/init panic=-1',
         '-drive',f'file={disk},if=none,id=lu,format=raw','-device','ufs,id=ufs0,addr=01.0,mcq=off','-device','ufs-lu,drive=lu,bus=ufs0,lun=2']
    logpath=out/'serial.log'
    with logpath.open('w') as log:
        try: rc=subprocess.run([str(x) for x in cmd],stdout=log,stderr=subprocess.STDOUT,timeout=args.timeout).returncode
        except subprocess.TimeoutExpired: rc=124
    serial=logpath.read_text(errors='replace')
    m=re.search(r'/proc/device-tree/chosen/tb375fc,ufs-read: ((?:[0-9a-f]{8} )+)',serial)
    raw=b''.join(int(x,16).to_bytes(4,'big') for x in m.group(1).split()) if m else b''
    after=disk.read_bytes()
    print('POST-LBA120', after[120*4096:120*4096+12].hex(), hashlib.sha256(after).hexdigest()[:16])
    r=decode(raw,after[8*4096:136*4096]) if raw else {}
    text=r.get('m1a_tail',{}).get('log_text','')
    checks={
        'linux_poweroff': rc==0 and 'reboot: Power down' in serial,
        'no_panic': 'Kernel panic' not in serial and 'Internal error' not in serial and 'panic(cpu' not in text and 'Debugger message: panic' not in text,
        'protocol_ok': r.get('passed') is True,
        'xnu_requested_return': f'xnu-return reason=0x{2 if args.checkpoint else 0:016x} code=0x{args.checkpoint:016x}' in text,
        'outside_tail_unchanged': after[:120*4096]==img[:120*4096] and after[136*4096:]==img[136*4096:],
    }
    if args.checkpoint==50:
        dist=re.search(r'gic-preflight: pidr2=0x([0-9a-f]+) arch=(\d+) ctlr=0x[0-9a-f]+ typer=0x[0-9a-f]+ readonly=1',text)
        rd=re.search(r'gic-preflight: mpidr=0x([0-9a-f]+) rd-offset=0x([0-9a-f]+) rd-typer=0x([0-9a-f]+) waker=0x[0-9a-f]+',text)
        affinity=(((int(rd[1],16)>>32)&0xff)<<24 | (int(rd[1],16)&0xffffff)) if rd else None
        checks.update({
            'gic_v3_or_v4_identified': bool(dist) and int(dist[2]) in (3,4) and ((int(dist[1],16)>>4)&15)==int(dist[2]),
            'boot_redistributor_matches': bool(rd) and int(rd[3],16)>>32==affinity and int(rd[2],16)==0,
            'read_only_preflight_logged': bool(re.search(r'gic-preflight: sre=0x[0-9a-f]+ pmr=0x[0-9a-f]+ igrpen1=0x[0-9a-f]+ cntv-ctl=0x[0-9a-f]+ writes=0',text)),
        })
    if args.checkpoint==51:
        checks.update({
            'bounded_gic_init': 'gic-return-probe: initialized ppi27=1 irq-masked=1 dist-writes=0' in text,
            'gic_entry_state_restored': 'gic-return: verified=1 scope=ppi27-icc irq-masked=1' in text,
        })
    if args.checkpoint==21:
        checks.update({
            'combined_eoi_configured': bool(re.search(r'gic-eoi: entry=0x[0-9a-f]+ configured=0x[0-9a-f]+ combined=1',text)),
            'timer_irq_delivered_twice': 'gic-irq-probe: passed delivered=2 normal-vector=1 checkpoint-next=21' in text,
            'gic_entry_state_restored': 'gic-return: verified=1 scope=ppi27-icc-eoi timer-quiesced=1' in text,
        })
    if args.checkpoint==0:
        checks.update({
            'timed_return_banner': '--- loader_return_after expired ---' in text,
            'darwin_banner': 'Darwin Kernel Version 22.5.0' in text,
            'userspace_hello': 'Hello from user space on Darwin!' in text,
            'pid1_uid0': 'I am process 1, uid 0, console fd 0.' in text,
            'pid1_did_not_exit': 'pid 1 exited' not in text,
        })
    if args.rtclock:
        ticks=re.search(r'gic-rtclock: entered=(\d+) completed=(\d+) unhandled=(\d+)',text)
        checks.update({
            'ordinary_rtclock_not_probe': 'gic-rtclock: normal-handler=1 probe=0 single-cpu=1 return-after=8' in text and 'gic-irq-probe: start' not in text,
            'ordinary_rtclock_repeated': bool(ticks) and int(ticks[1]) >= 2 and int(ticks[1]) == int(ticks[2]) and int(ticks[3]) == 0,
            'gic_entry_state_restored': 'gic-return: verified=1 scope=ppi27-icc-eoi timer-quiesced=1' in text,
        })
    if args.xnu_ufs_ro:
        head_crc=zlib.crc32(img[8*4096:9*4096])
        checks.update({
            'xnu_bsd_block_published': 'published /dev/tbufs0 /dev/rtbufs0 readonly=1 lun=2 lba=8 blocks=1' in text,
            'xnu_live_read_restored': f'live-read bytes=4096 crc=0x{head_crc:08x} expected=0x{head_crc:08x} restored=1' in text,
            'userland_raw_read_crc': f'M2a: raw-read bytes=4096 crc={head_crc}' in text,
            'userland_block_read_crc': f'M2a: block-read bytes=4096 crc={head_crc}' in text,
            'userland_errors_rejected': 'M2a: negatives=passed readonly-ioctl write-open write-syscall bounds usercopy-recovery' in text,
            'usercopy_fault_returned_and_recovered': 'restored=1 copy-error=14' in text and f'M2a: raw-read bytes=4096 crc={head_crc}' in text,
            'descriptor_policy_negatives': 'policy rejected=7 lba-cdb-direction-dma-length-lun no-doorbell=1' in text,
            'no_read_or_restore_errors': 'read-error=' not in text and 'RESTORE MISMATCH' not in text and 'M2a: FAIL' not in text,
        })
    if args.rootfs_readonly:
        rootdev=re.search(r'BSD root: md0, major (\d+), minor (\d+)',text)
        rootfs=re.search(r'M2c: root=apfs source=root_device mount=/ readonly=1 fsid=(\d+)',text)
        checks.update({
            'apfs_volume_mounted': 'apfs: volume 0 "TB375FC-M2c" of container 0' in text,
            'readonly_apfs_is_root': bool(rootdev and rootfs) and int(rootfs[1]) == (int(rootdev[1]) << 24 | int(rootdev[2])),
            'file_read_boundaries': 'M2c: file-read bytes=65537 unaligned=8195 tail=1 eof=0 pattern=passed' in text,
            'symlink_read_and_follow': 'M2c: symlink-readlink-and-follow=passed' in text,
            'filesystem_write_rejections': 'M2c: negatives=passed write-open truncate create unlink write-fd reread' in text,
            'root_acceptance': 'M2c: readonly-root acceptance=passed apple-userland=0 storage=ramdisk' in text,
            'no_root_test_failure': 'M2c: FAIL' not in text,
            'no_new_physical_drivers': 'tb375fc-ufs-ro:' not in text and 'tb375fc-key:' not in text,
        })
    if args.display_snapshot or args.display_readprobe:
        checks['display_integration_explicit_no_mmio'] = ('display-snapshot: skipped platform-no-physical-mmio' in text and 'display-engine:' not in text)
    if args.display_readprobe:
        checks['readprobe_integration_explicit_no_mmio'] = ('display-readprobe: skipped platform-no-physical-mmio reads=0' in text and 'display-readprobe-round:' not in text)
        checks['readprobe_write_and_address_boundary_logged'] = 'display-readprobe-v2: phase=consumed-request-pre-xnu writes=0 dma-addresses=opaque' in text
    if args.xnu_key:
        checks['key_integration_no_mmio'] = 'key-return: skipped platform-no-physical-mmio reads=0 writes=0' in text
        checks['no_fabricated_physical_events'] = 'tb375fc-key: event' not in text and 'M2b: physical down-up received' not in text
        checks['no_physical_node'] = 'M2b: no physical event device; no input acceptance' in text and 'tb375fc-key: published' not in text
    result={'rootfs_readonly':args.rootfs_readonly,'xnu_key':args.xnu_key,'xnu_ufs_ro':args.xnu_ufs_ro,'display_snapshot_readonly':args.display_snapshot or args.display_readprobe,'display_readprobe_readonly':args.display_readprobe,'rtclock_return':args.rtclock,'requested_checkpoint':args.checkpoint,'probe':r,'qemu_exit':rc,'checks':checks,'passed':all(checks.values())}
    (out/'result.json').write_text(json.dumps(result,indent=2)+'\n')
    print(json.dumps({'checks':checks,'passed':result['passed']},indent=2))
    return 0 if result['passed'] else 1
if __name__=='__main__':
    os.umask(0o077); sys.exit(main())
