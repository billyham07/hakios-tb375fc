#!/usr/bin/env python3
"""Host-only decoder for HCE v1/v2 and no-DMA link v3 through v6."""
import argparse
import json
from pathlib import Path
import struct
import sys

REGS=['CAP','VER','HCE','HCS','UTRLBA','UTRLBAU','UTRLRSR','UTRLDBR',
      'UTMRLDBR','IE','IS','UTRLCNR','AHIT','UTRIACR','UTMRLRSR',
      'MTK_XOUFS_CTRL','MTK_REFCLK_CTRL','MTK_IP_VER','MEM_CFG']
STATES=['ok','unsupported-entry','platform-prerequisites-not-matched','not-cold-idle',
        'enable-timeout','uic-not-ready','disable-timeout','state-not-restored','bypass-readback-failed',
        'uic-command-error','uic-command-timeout','link-not-ready','attribute-restore-failed',
        'hibern8-entry-failed','uic-policy-refused',
        'device-reset-release-failed','device-reset-assert-failed']
FAILURE_REGS=['HCE','HCS','IS','UICCMD','ARG1','ARG2','ARG3',
              'UECPA','UECDL','UECN','UECT','UECDME']
FAILURE_REASONS=['none','policy-refused','uic-ready-timeout','fatal-before-command',
                 'command-timeout','command-error','attribute-value-refused',
                 'attribute-readback-mismatch','link-ready-timeout','hibern8-status']

def decode(raw):
    n=len(REGS); size=32+3*n*4
    if len(raw)<size: raise ValueError(f'expected at least {size} bytes, got {len(raw)}')
    w=struct.unpack('>'+str(size//4)+'I',raw[:size])
    if w[0]!=0x55484345 or w[1] not in (1,2,3,4,5,6) or w[7]!=n: raise ValueError('unknown probe profile')
    expected=size+304 if w[1]>=5 else size+320 if w[1]==4 else size+264 if w[1]==3 else size
    if len(raw)!=expected: raise ValueError(f'expected {expected} bytes, got {len(raw)}')
    hce_writes=w[3]&0xffff if w[1]>=2 else w[3]
    bypass_writes=w[3]>>16 if w[1]>=2 else 0
    groups=[w[8+i*n:8+(i+1)*n] for i in range(3)]
    r={'status':STATES[w[2]] if w[2]<len(STATES) else str(w[2]),
       'status_code':w[2],'wire_version':w[1],'hce_writes':hce_writes,
       'xoufs_writes':bypass_writes,'restored':bool(w[4]),
       'entry_el':w[5]>>2,'phases':w[6],
       'snapshots':{n:dict(zip(REGS,(hex(x) for x in g))) for n,g in zip(['before','enabled','after'],groups)},
       'scope':('HCE with optional temporary XOUFS bit 7; no UIC, DMA, SCSI or storage commands'
                if w[1]>=2 else 'HCE transition only; no UIC, DMA, SCSI or storage commands')}
    r['passed']=w[2]==0 and hce_writes==2 and w[4]==1 and w[6]==2 and groups[0]==groups[2] and groups[1][2]&1==1 and groups[1][3]&8==8
    if w[1]>=2:
        r['mtk_registers_present']=groups[0][17]==0x01440000
        if r['mtk_registers_present']:
            before=groups[0][15]; during=groups[1][15]
            r['bypass_verified']=during==(before|0x80) and bypass_writes==(0 if before&0x80 else 2)
            r['passed']=r['passed'] and r['bypass_verified']
        else:
            r['bypass_verified']=False
            r['platform_coverage']='MTK register operations not validated by this record'
            r['passed']=r['passed'] and bypass_writes==0
    if w[1]>=3:
        count,hcs,changed,restored,verified,uecpa=struct.unpack('>6I',raw[size:size+24])
        trace_slots=17 if w[1]>=5 else 20
        if count>trace_slots or changed&~7 or restored&~7 or verified&~7:
            raise ValueError('invalid link metadata')
        trace=[]
        for i in range(count):
            command,result,value=struct.unpack_from('>3I',raw,size+24+12*i)
            trace.append({'opcode':hex(command>>16),'attribute':hex(command&65535),
                          'result':result&255,'is_low24':hex(result>>8),'value':hex(value)})
        attributes_restored=changed&restored==changed
        readbacks_verified=(changed&6)&verified==changed&6
        startup_trace=[t for t in trace if t['opcode']=='0x16']
        starts=sum(t['result']==0 for t in startup_trace)
        expected_starts=1 if w[1]>=6 else 2
        h8=any(t['opcode']=='0x17' and t['result']==0 for t in trace)
        r['link']={'hcs_after_startup':hex(hcs),'startup_commands_completed':starts,
            'startup_attempts':len(startup_trace),'expected_startups':expected_starts,
            'hibern8_completed':h8,'changed_attribute_mask':hex(changed),
            'restored_ack_mask':hex(restored),'readback_verified_mask':hex(verified),
            'attributes_restored_acknowledged':attributes_restored,
            'uecpa_after_link':hex(uecpa),'trace':trace}
        r['scope']='Local UniPro preparation, link startup and quiesce only; no DMA, UPIU or SCSI'
        r['passed']=r['passed'] and hcs&0xb==0xb and len(startup_trace)==expected_starts and starts==expected_starts and h8 and attributes_restored and readbacks_verified
        r['link']['failure_snapshot_supported']=w[1]>=4
        if w[1]>=4:
            diag_offset=size+24+trace_slots*12
            flags,context,*values=struct.unpack_from('>14I',raw,diag_offset)
            if flags not in (0,1,3) or (not flags and (context or any(values))):
                raise ValueError('invalid failure snapshot flags or absent snapshot data')
            failure=None
            if flags:
                reason=(context>>8)&255; status=context&255
                if not 0<reason<len(FAILURE_REASONS) or not 9<=status<=14:
                    raise ValueError('invalid failure snapshot context')
                regs=dict(zip(FAILURE_REGS,values))
                failure={'requested_opcode':hex(context>>16),
                    'command_issued':bool(flags&2),'reason':FAILURE_REASONS[reason],
                    'status_code':status,'registers':{k:hex(v) for k,v in regs.items()},
                    'layers':{name:{'error_flag':bool(regs[name]&0x80000000),
                                      'code':hex(regs[name]&mask)}
                              for name,mask in zip(FAILURE_REGS[-5:],[0x1f,0xffff,7,0x7f,1])},
                    'capture_scope':'First detected failure; raw sequential reads before cleanup; UEC reads may clear latches'}
            r['link']['failure_snapshot']=failure
            r['passed']=r['passed'] and failure is None
        if w[1]>=5:
            reset_flags,release,assert_low=struct.unpack_from('>IQQ',raw,diag_offset+56)
            if reset_flags&~15 or (reset_flags&2 and not reset_flags&1) or (reset_flags&8 and not reset_flags&4):
                raise ValueError('invalid reset flags')
            acknowledged=reset_flags==15 and release==0 and assert_low==0
            r['link']['device_reset']={'smc_function':'0xc2000276','subcommand':2,
                'flags':hex(reset_flags),'release_return':hex(release) if reset_flags&2 else None,
                'assert_return':hex(assert_low) if reset_flags&8 else None,
                'both_requests_acknowledged':acknowledged,'physical_pin_readback':False}
            if r['mtk_registers_present']:
                r['passed']=r['passed'] and acknowledged
            else:
                r['passed']=r['passed'] and reset_flags==0
                r['link']['device_reset']['coverage']='MTK SMC omitted on QEMU; not emulated or verified'
            r['scope']='Temporary device reset release/assert, local UniPro and link; no DMA, UPIU or SCSI'
    return r

if __name__=='__main__':
    ap=argparse.ArgumentParser(description=__doc__); ap.add_argument('property',type=Path)
    r=decode(ap.parse_args().property.read_bytes()); print(json.dumps(r,indent=2))
    sys.exit(0 if r['passed'] else 1)
