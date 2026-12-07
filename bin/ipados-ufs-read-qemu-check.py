#!/usr/bin/env python3
"""Cold-start real QEMU UFS, actual initialization and fixed reads, then LOS."""
import argparse,hashlib,importlib.util,json,os,re,subprocess,sys
from pathlib import Path
ROOT=Path(__file__).resolve().parent.parent
def module(name,path):
    s=importlib.util.spec_from_file_location(name,path);m=importlib.util.module_from_spec(s);s.loader.exec_module(m);return m
def main():
    p=argparse.ArgumentParser(description=__doc__);p.add_argument('--out',required=True,type=Path)
    out=p.parse_args().out.resolve();out.mkdir(parents=True,exist_ok=False)
    def run(a,**kw):return subprocess.run([str(x) for x in a],check=True,**kw)
    fixture=bytes((i*37+(i//4096)*19+(i>>8))%256 for i in range(1<<20))
    disk=out/'lun.raw';disk.write_bytes(fixture);disk_sha=hashlib.sha256(fixture).hexdigest()
    ent=module('cpio',ROOT/'bin/ipados-ufs-qemu-check.py').ent
    decode=module('decode',ROOT/'bin/ipados-ufs-read-result.py').decode
    init=out/'init';run(['clang','--target=aarch64-linux-gnu','-ffreestanding','-fno-builtin','-nostdlib','-static',
        '-O2','-fno-pic','-fno-stack-protector','-Wall','-Werror','-fuse-ld=lld',ROOT/'stage0/qemu_init.c','-o',init])
    cpio=out/'initramfs.cpio';cpio.write_bytes(ent('dev',0o40755)+ent('dev/console',0o20600,rdev=(5,1))+
        ent('proc',0o40755)+ent('sys',0o40755)+ent('init',0o100755,init.read_bytes())+ent('TRAILER!!!',0))
    results={}
    for case,variant,lun,status in [('read','ufs-link-reset-read-qemu',2,0),
        ('missing-lun','ufs-link-reset-read-qemu',1,27),('live','ufs-link-reset-read-qemu-live',2,3)]:
        build=out/variant
        if not build.exists():
            with (out/(variant+'-build.log')).open('w') as log:
                run([sys.executable,ROOT/'bin/ipados-stage0-build.py','--variant',variant,'--out',build],stdout=log,stderr=subprocess.STDOUT)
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
        r=decode(raw,fixture[8*4096:136*4096]) if raw else {}
        checks={'linux_poweroff':rc==0 and 'reboot: Power down' in serial,
            'el1':'CPU: All CPU(s) started at EL1' in serial,
            'kernel_at_base':bool(re.search(r'\n\s*40210000-[0-9a-f]+ : Kernel code',serial)),
            'no_panic':'Kernel panic' not in serial and 'Internal error' not in serial,
            'expected_status':r.get('status_code')==status,'host_restored':r.get('host_restored') is True,
            'backing_unchanged':hashlib.sha256(disk.read_bytes()).hexdigest()==disk_sha,
            'no_simulated_smc':r.get('reset',{}).get('flags')=='0x0'}
        read=r.get('read',{})
        if case=='read':
            checks.update({'actual_content_comparison':r.get('passed') is True,
                'nop_set_read_complete':read.get('initialization_sent')==3 and read.get('initialization_completed')==3,
                'scsi_commands_complete':read.get('scsi_sent') in (3,4) and read.get('scsi_completed')==read.get('scsi_sent')})
        elif case=='missing-lun':
            checks.update({'initialized_before_rejection':read.get('initialization_stage')==4,
                'no_read_after_tur_error':read.get('scsi_sent')==1 and read.get('head_bytes')==read.get('tail_bytes')==0,
                'own_list_stopped':read.get('restored')==1})
        else:checks['no_commands']=not read.get('initialization_sent') and not read.get('scsi_sent') and r.get('hce_writes')==0
        result={'probe':r,'qemu_exit':rc,'checks':checks,'passed':all(checks.values())};results[case]=result
        (out/(case+'-result.json')).write_text(json.dumps(result,indent=2)+'\n');print(json.dumps({'case':case,'checks':checks,'passed':result['passed']}),flush=True)
        if not result['passed']:break
    summary={'scope':'Actual QEMU UFS initialization/read and LOS; physical MTK DMA, SMC, busy flags and Unit Attention timing not modeled',
        'fixture_sha256':disk_sha,'cases':results,'passed':len(results)==3 and all(r['passed'] for r in results.values())}
    (out/'result.json').write_text(json.dumps(summary,indent=2)+'\n');return 0 if summary['passed'] else 1
if __name__=='__main__':os.umask(0o077);sys.exit(main())
