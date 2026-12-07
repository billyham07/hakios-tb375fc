#!/usr/bin/env python3
"""Cold-start real QEMU UFS M1a partition channel check: idle, bad-crc, armed->consumed+logged, and live refusal."""
import argparse,hashlib,importlib.util,json,os,re,struct,subprocess,sys,zlib
from pathlib import Path
ROOT=Path(__file__).resolve().parent.parent
def module(name,path):
    s=importlib.util.spec_from_file_location(name,path);m=importlib.util.module_from_spec(s);s.loader.exec_module(m);return m
def make_request_block(seq,token,tag,corrupt_crc=False):
    blk=bytearray(4096)
    tag_bytes=tag.encode('utf-8')[:63]
    blk[64:64+len(tag_bytes)]=tag_bytes
    crc=zlib.crc32(blk[64:4096])
    if corrupt_crc:crc^=0xffffffff
    struct.pack_into('>6I',blk,0,0x4d314152,1,1,seq,token,crc)
    return bytes(blk)
def main():
    p=argparse.ArgumentParser(description=__doc__);p.add_argument('--out',required=True,type=Path)
    out=p.parse_args().out.resolve();out.mkdir(parents=True,exist_ok=False)
    def run(a,**kw):return subprocess.run([str(x) for x in a],check=True,**kw)
    base_fixture=bytes((i*37+(i//4096)*19+(i>>8))%256 for i in range(1<<20))
    ent=module('cpio',ROOT/'bin/ipados-ufs-qemu-check.py').ent
    decode=module('decode',ROOT/'bin/ipados-ufs-read-result.py').decode
    init=out/'init';run(['clang','--target=aarch64-linux-gnu','-ffreestanding','-fno-builtin','-nostdlib','-static',
        '-O2','-fno-pic','-fno-stack-protector','-Wall','-Werror','-fuse-ld=lld',ROOT/'stage0/qemu_init.c','-o',init])
    cpio=out/'initramfs.cpio';cpio.write_bytes(ent('dev',0o40755)+ent('dev/console',0o20600,rdev=(5,1))+
        ent('proc',0o40755)+ent('sys',0o40755)+ent('init',0o100755,init.read_bytes())+ent('TRAILER!!!',0))
    cases=[
        ('idle','ufs-link-reset-read-m1a-qemu',2,0),
        ('bad-crc','ufs-link-reset-read-m1a-qemu',2,0),
        ('armed','ufs-link-reset-read-m1a-qemu',2,0),
        ('reboot-after-consume','ufs-link-reset-read-m1a-qemu',2,0),
        ('live','ufs-link-reset-read-m1a-qemu-live',2,3)
    ]
    results={}
    armed_disk_bytes=None
    for case,variant,lun,status in cases:
        build=out/variant
        if not build.exists():
            with (out/(variant+'-build.log')).open('w') as log:
                run([sys.executable,ROOT/'bin/ipados-stage0-build.py','--variant',variant,'--out',build],stdout=log,stderr=subprocess.STDOUT)
        disk=out/(case+'-lun.raw')
        if case=='reboot-after-consume':
            disk.write_bytes(armed_disk_bytes)
        else:
            img=bytearray(base_fixture)
            if case=='bad-crc':
                img[120*4096:121*4096]=make_request_block(7,0x13572468,'qemu-bad-crc',corrupt_crc=True)
            elif case=='armed':
                img[120*4096:121*4096]=make_request_block(42,0xcafef00d,'qemu-m1a-test')
            disk.write_bytes(img)
        before_bytes=disk.read_bytes()
        before_sha=hashlib.sha256(before_bytes).hexdigest()
        cmd=['qemu-system-aarch64','-M','virt,virtualization=off,gic-version=3','-cpu','max','-smp','1','-m','4096',
            '-nographic','-no-reboot','-nic','none','-kernel',build/'stage0-payload.Image.gz','-initrd',cpio,
            '-append','console=ttyAMA0 earlycon=pl011,0x09000000 rdinit=/init panic=-1',
            '-drive',f'file={disk},if=none,id=lu,format=raw','-device','ufs,id=ufs0,addr=01.0,mcq=off',
            '-device',f'ufs-lu,drive=lu,bus=ufs0,lun={lun}']
        logpath=out/(case+'-serial.log')
        with logpath.open('w') as log:
            try:rc=subprocess.run([str(x) for x in cmd],stdout=log,stderr=subprocess.STDOUT,timeout=180).returncode
            except subprocess.TimeoutExpired:rc=124
        serial=logpath.read_text(errors='replace')
        m=re.search(r'/proc/device-tree/chosen/tb375fc,ufs-read: ((?:[0-9a-f]{8} )+)',serial)
        raw=b''.join(int(x,16).to_bytes(4,'big') for x in m.group(1).split()) if m else b''
        (out/(case+'-property.bin')).write_bytes(raw)
        after_bytes=disk.read_bytes()
        if case=='armed':armed_disk_bytes=after_bytes
        r=decode(raw,after_bytes[8*4096:136*4096]) if raw else {}
        checks={'linux_poweroff':rc==0 and 'reboot: Power down' in serial,
            'el1':'CPU: All CPU(s) started at EL1' in serial,
            'kernel_at_base':bool(re.search(r'\n\s*40210000-[0-9a-f]+ : Kernel code',serial)),
            'no_panic':'Kernel panic' not in serial and 'Internal error' not in serial,
            'expected_status':r.get('status_code')==status,'host_restored':r.get('host_restored') is True,
            'no_simulated_smc':r.get('reset',{}).get('flags')=='0x0'}
        read=r.get('read',{});m1a=read.get('m1a',{})
        if case in ('idle','bad-crc','reboot-after-consume'):
            expected_m1a=2 if case=='bad-crc' else 1
            checks.update({
                'passed_decode':r.get('passed') is True,
                'm1a_state_expected':m1a.get('state_code')==expected_m1a,
                'zero_writes':m1a.get('write_sent')==0 and m1a.get('write_completed')==0,
                'disk_unchanged':hashlib.sha256(after_bytes).hexdigest()==before_sha
            })
        elif case=='armed':
            tail_info=r.get('m1a_tail',{})
            checks.update({
                'passed_decode':r.get('passed') is True,
                'm1a_consumed_and_logged':m1a.get('state_code')==3 and m1a.get('write_sent')==2 and m1a.get('write_completed')==2,
                'outside_lba120_135_unchanged':(after_bytes[:120*4096]==before_bytes[:120*4096]
                    and after_bytes[136*4096:]==before_bytes[136*4096:]),
                'lba8_bootctrl_unchanged':after_bytes[8*4096:9*4096]==before_bytes[8*4096:9*4096],
                'log_matches_request':(tail_info.get('sequence')==42 and tail_info.get('token')=='0xcafef00d'
                    and tail_info.get('tag')=='qemu-m1a-test' and 'tag=qemu-m1a-test' in tail_info.get('log_text',''))
            })
        else:
            checks.update({
                'no_commands':not read.get('initialization_sent') and not read.get('scsi_sent') and r.get('hce_writes')==0,
                'disk_unchanged':hashlib.sha256(after_bytes).hexdigest()==before_sha
            })
        result={'probe':r,'qemu_exit':rc,'checks':checks,'passed':all(checks.values())};results[case]=result
        (out/(case+'-result.json')).write_text(json.dumps(result,indent=2)+'\n')
        print(json.dumps({'case':case,'checks':checks,'passed':result['passed']}),flush=True)
        if not result['passed']:break
    summary={'scope':'Actual QEMU UFS M1a partition request/consume/log/verify and LOS',
        'cases':results,'passed':len(results)==len(cases) and all(r['passed'] for r in results.values())}
    (out/'result.json').write_text(json.dumps(summary,indent=2)+'\n')
    return 0 if summary['passed'] else 1
if __name__=='__main__':os.umask(0o077);sys.exit(main())
