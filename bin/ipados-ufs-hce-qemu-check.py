#!/usr/bin/env python3
"""Host-only HCE probe integration using actual QEMU UFS and the LOS kernel."""
import argparse
import importlib.util
import json
import os
from pathlib import Path
import re
import subprocess
import sys
ROOT=Path(__file__).resolve().parent.parent

def module(name,path):
    spec=importlib.util.spec_from_file_location(name,path)
    m=importlib.util.module_from_spec(spec); spec.loader.exec_module(m); return m

def main():
    ap=argparse.ArgumentParser(description=__doc__);ap.add_argument('--out',required=True,type=Path)
    ap.add_argument('--bypass',action='store_true',help='v2 protocol and shared HCE flow only; QEMU lacks MTK XOUFS')
    args=ap.parse_args()
    out=args.out.resolve();out.mkdir(parents=True,exist_ok=False)
    read_test=module('ufs_read_test',ROOT/'bin/ipados-ufs-qemu-check.py')
    decoder=module('hce_decoder',ROOT/'bin/ipados-ufs-hce-result.py')
    def run(args,**kw):return subprocess.run([str(x) for x in args],check=True,**kw)
    init=out/'init'
    run(['clang','--target=aarch64-linux-gnu','-ffreestanding','-fno-builtin','-nostdlib',
         '-static','-O2','-fno-pic','-fno-stack-protector','-Wall','-Werror','-fuse-ld=lld',
         ROOT/'stage0/qemu_init.c','-o',init])
    ent=read_test.ent;cpio=out/'initramfs.cpio'
    cpio.write_bytes(ent('dev',0o40755)+ent('dev/console',0o20600,rdev=(5,1))+
        ent('proc',0o40755)+ent('sys',0o40755)+ent('init',0o100755,init.read_bytes())+ent('TRAILER!!!',0))
    cases={}
    base='ufs-hce-bypass' if args.bypass else 'ufs-hce'
    for case,variant,expected,writes in [('cold',base+'-qemu',0,2),
            ('live',base+'-qemu-live',3,0),('profile',base+'-qemu-profile',2,0)]:
        build=out/variant
        with (out/(case+'-build.log')).open('w') as log:
            run([sys.executable,ROOT/'bin/ipados-stage0-build.py','--variant',variant,'--out',build],
                stdout=log,stderr=subprocess.STDOUT)
        # No logical units or backing images: the probe never issues storage commands.
        qemu_args=['qemu-system-aarch64','-M','virt,virtualization=off,gic-version=3','-cpu','max',
              '-smp','1','-m','4096','-nographic','-no-reboot','-nic','none',
              '-kernel',build/'stage0-payload.Image.gz','-initrd',cpio,
              '-append','console=ttyAMA0 earlycon=pl011,0x09000000 rdinit=/init panic=-1',
              '-device','ufs,id=ufs0,addr=01.0,mcq=off']
        logpath=out/(case+'-serial.log')
        with logpath.open('w') as log:
            try:rc=subprocess.run([str(x) for x in qemu_args],stdout=log,stderr=subprocess.STDOUT,timeout=180).returncode
            except subprocess.TimeoutExpired:rc=124
        s=logpath.read_text(errors='replace')
        m=re.search(r'/proc/device-tree/chosen/tb375fc,ufs-hce: ((?:[0-9a-f]{8} )+)',s)
        raw=b''.join(int(x,16).to_bytes(4,'big') for x in m.group(1).split()) if m else b''
        (out/(case+'-property.bin')).write_bytes(raw)
        result=decoder.decode(raw) if raw else {}
        checks={'poweroff':rc==0 and 'reboot: Power down' in s,
            'el1':'CPU: All CPU(s) started at EL1' in s,
            'kernel_at_load_base':bool(re.search(r'\n\s*40210000-[0-9a-f]+ : Kernel code',s)),
            'no_panic':'Kernel panic' not in s and 'Internal error' not in s,
            'expected_status':result.get('status_code')==expected,
            'expected_hce_writes':result.get('hce_writes')==writes,
            'state_restored':result.get('restored') is True and
                result.get('snapshots',{}).get('before')==result.get('snapshots',{}).get('after')}
        if case=='cold':checks['hce_enabled_uic_ready']=result.get('passed') is True
        if args.bypass:
            checks['v2_protocol']=result.get('wire_version')==2
            checks['no_simulated_mtk_writes']=result.get('xoufs_writes')==0
        result.update({'qemu_exit':rc,'checks':checks,'passed':all(checks.values())})
        (out/(case+'-result.json')).write_text(json.dumps(result,indent=2)+'\n');cases[case]=result
        print(json.dumps({'case':case,'checks':checks,'passed':result['passed']}),flush=True)
        if not result['passed']:break
    summary={'scope':'QEMU UFS legacy HCE transitions only; MTK XOUFS/clock/PHY/SMC behavior not modeled',
             'bypass_mode':args.bypass,
             'cases':cases,'passed':len(cases)==3 and all(r['passed'] for r in cases.values())}
    (out/'result.json').write_text(json.dumps(summary,indent=2)+'\n')
    return 0 if summary['passed'] else 1

if __name__=='__main__':
    os.umask(0o077);sys.exit(main())
