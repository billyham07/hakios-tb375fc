#!/usr/bin/env python3
"""Actual QEMU UFS link startup/error/quiesce + real LOS, no MTK attribute model."""
import argparse,importlib.util,json,os,re,subprocess,sys
from pathlib import Path
ROOT=Path(__file__).resolve().parent.parent
def module(name,path):
    s=importlib.util.spec_from_file_location(name,path);m=importlib.util.module_from_spec(s);s.loader.exec_module(m);return m
def main():
    p=argparse.ArgumentParser(description=__doc__);p.add_argument('--out',required=True,type=Path)
    p.add_argument('--reset',action='store_true',help='v6 single-startup protocol; actual MTK SMC is omitted, never simulated')
    args=p.parse_args();out=args.out.resolve();out.mkdir(parents=True,exist_ok=False)
    ent=module('cpio',ROOT/'bin/ipados-ufs-qemu-check.py').ent
    decoder=module('decode',ROOT/'bin/ipados-ufs-hce-result.py')
    def run(a,**kw):return subprocess.run([str(x) for x in a],check=True,**kw)
    init=out/'init'
    run(['clang','--target=aarch64-linux-gnu','-ffreestanding','-fno-builtin','-nostdlib','-static',
         '-O2','-fno-pic','-fno-stack-protector','-Wall','-Werror','-fuse-ld=lld',ROOT/'stage0/qemu_init.c','-o',init])
    cpio=out/'initramfs.cpio';cpio.write_bytes(ent('dev',0o40755)+ent('dev/console',0o20600,rdev=(5,1))+
        ent('proc',0o40755)+ent('sys',0o40755)+ent('init',0o100755,init.read_bytes())+ent('TRAILER!!!',0))
    results={}
    for case,variant,status in [('link','ufs-link-qemu',0),('live','ufs-link-qemu-live',3),
                                ('unsupported-get','ufs-link-qemu-bad-get',9)]:
        if args.reset:variant=variant.replace('ufs-link-','ufs-link-reset-')
        build=out/variant
        with (out/(case+'-build.log')).open('w') as log:
            run([sys.executable,ROOT/'bin/ipados-stage0-build.py','--variant',variant,'--out',build],stdout=log,stderr=subprocess.STDOUT)
        command=['qemu-system-aarch64','-M','virt,virtualization=off,gic-version=3','-cpu','max',
            '-smp','1','-m','4096','-nographic','-no-reboot','-nic','none',
            '-kernel',build/'stage0-payload.Image.gz','-initrd',cpio,
            '-append','console=ttyAMA0 earlycon=pl011,0x09000000 rdinit=/init panic=-1',
            '-device','ufs,id=ufs0,addr=01.0,mcq=off']
        logpath=out/(case+'-serial.log')
        with logpath.open('w') as log:
            try:rc=subprocess.run([str(x) for x in command],stdout=log,stderr=subprocess.STDOUT,timeout=180).returncode
            except subprocess.TimeoutExpired:rc=124
        s=logpath.read_text(errors='replace')
        m=re.search(r'/proc/device-tree/chosen/tb375fc,ufs-link: ((?:[0-9a-f]{8} )+)',s)
        raw=b''.join(int(x,16).to_bytes(4,'big') for x in m.group(1).split()) if m else b''
        (out/(case+'-property.bin')).write_bytes(raw)
        r=decoder.decode(raw) if raw else {}
        checks={'linux_poweroff':rc==0 and 'reboot: Power down' in s,
            'el1':'CPU: All CPU(s) started at EL1' in s,
            'kernel_at_base':bool(re.search(r'\n\s*40210000-[0-9a-f]+ : Kernel code',s)),
            'no_panic':'Kernel panic' not in s and 'Internal error' not in s,
            'expected_property_version':r.get('wire_version')==(6 if args.reset else 4),'status':r.get('status_code')==status,
            'host_state_restored':r.get('restored') is True,
            'no_simulated_vendor_writes':r.get('xoufs_writes')==0}
        trace=r.get('link',{}).get('trace',[])
        failure=r.get('link',{}).get('failure_snapshot')
        if args.reset:
            checks['no_simulated_secure_calls']=r.get('link',{}).get('device_reset',{}).get('flags')=='0x0'
        if case=='link':
            checks['expected_startups_hibern8_and_rollback']=r.get('passed') is True
            checks['startup_count']=r['link']['startup_attempts']==(1 if args.reset else 2)
            checks['no_failure_snapshot']=failure is None
        elif case=='live':
            checks['nothing_issued']=not trace and r.get('hce_writes')==0
            checks['no_failure_snapshot']=failure is None
        else:
            checks['real_uic_rejection_before_startup']=len(trace)==1 and trace[0]['opcode']=='0x1' and trace[0]['result']!=0
            regs=failure.get('registers',{}) if failure else {}
            checks['failure_captured_before_ack_and_disable']=(bool(failure) and
                failure['command_issued'] and failure['requested_opcode']=='0x1' and
                failure['reason']=='command-error' and failure['status_code']==9 and
                regs.get('HCE')=='0x1' and regs.get('HCS')=='0x8' and
                int(regs.get('IS','0'),16)&0x400!=0 and regs.get('ARG1')=='0xd0a80000' and
                regs.get('ARG2')=='0x1' and regs.get('ARG3')=='0x0' and
                all(regs.get(name)=='0x0' for name in ['UECPA','UECDL','UECN','UECT','UECDME']))
        r.update({'qemu_exit':rc,'checks':checks,'passed':all(checks.values())});results[case]=r
        (out/(case+'-result.json')).write_text(json.dumps(r,indent=2)+'\n')
        print(json.dumps({'case':case,'checks':checks,'passed':r['passed']}),flush=True)
        if not r['passed']:break
    r={'scope':'QEMU standard UIC/link only; actual MTK attributes, XOUFS and physical peer behavior not modeled',
       'cases':results,'passed':len(results)==3 and all(x['passed'] for x in results.values())}
    (out/'result.json').write_text(json.dumps(r,indent=2)+'\n');return 0 if r['passed'] else 1
if __name__=='__main__':
    os.umask(0o077);sys.exit(main())
