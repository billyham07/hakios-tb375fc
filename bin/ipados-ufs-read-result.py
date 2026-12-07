#!/usr/bin/env python3
"""Decode the compact cold-start UFS read result; optional real misc comparison."""
import argparse,importlib.util,json,struct,sys,zlib
from pathlib import Path
s=importlib.util.spec_from_file_location('hce',Path(__file__).with_name('ipados-ufs-hce-result.py'))
hce=importlib.util.module_from_spec(s);s.loader.exec_module(hce)
READ_STATES=['ok','not-run','precheck-refused','stop-failed','list-switch-failed',
             'policy-refused','command-timeout','command-response-error','dma-not-restored',
             'dma-address-unsupported','initialization-failed','device-init-busy','write-verify-failed']
M1A_STATES=['not-run','idle','invalid-request-crc','consumed-logged-verified']
FIELDS=['status_code','restored','initialization_stage','initialization_sent','initialization_completed',
        'flag_reads','flag_value','initialization_ocs','initialization_response','scsi_sent','scsi_completed',
        'scsi_stage','scsi_ocs','scsi_response','head_bytes','head_crc32','tail_bytes','tail_crc32',
        'transport_is','transport_doorbell','list_address_low','list_address_high','command_address_low','data_address_low']
def decode_m1a_tail(tail):
    req_magic,req_ver,req_state,req_seq,req_token,req_crc=struct.unpack_from('>6I',tail,0)
    req_tag=tail[64:128].split(b'\0',1)[0].decode('utf-8',errors='replace')
    req_crc_ok=zlib.crc32(tail[64:4096])==req_crc
    log_block=tail[4096:]
    log_magic,log_ver,log_seq,log_token,log_len,log_crc,log_el,log_frq,log_pct=struct.unpack_from('>8IQ',log_block,0)
    log_fits=log_len<=len(log_block)-64
    log_text=log_block[64:64+log_len].decode('utf-8',errors='replace') if log_magic==0x4d31414c and log_fits else ''
    log_crc_ok=log_magic==0x4d31414c and log_fits and zlib.crc32(log_block[64:64+log_len])==log_crc
    return {
        'header_magic':hex(req_magic),'header_version':req_ver,'header_state':req_state,
        'sequence':req_seq,'token':hex(req_token),'tag':req_tag,'header_crc32_ok':req_crc_ok,
        'log_magic':hex(log_magic),'log_version':log_ver,'log_sequence':log_seq,'log_token':hex(log_token),
        'log_bytes':log_len,'log_body_crc32_ok':log_crc_ok,'log_block_crc32':zlib.crc32(log_block),
        'log_el':log_el,'log_cntfrq':log_frq,'log_cntpct':hex(log_pct),'log_text':log_text
    }
def decode(raw,misc=None):
    if len(raw)!=592:raise ValueError('expected 592-byte compact read property')
    w=struct.unpack('>148I',raw)
    if w[0]!=0x55535244 or w[1] not in (1,2) or w[7]!=19:raise ValueError('unknown read profile')
    ver=w[1]
    snapshots=[w[8+i*19:8+(i+1)*19] for i in range(3)]
    count,ready,changed,restored,verified,uecpa=w[65:71]
    if count>17 or (changed|restored|verified)&~7:raise ValueError('invalid link metadata')
    flags,context,*values=w[71:85]
    if flags not in (0,1,3) or (not flags and (context or any(values))):raise ValueError('invalid link failure snapshot')
    failure=None if not flags else {'requested_opcode':hex(context>>16),'reason_code':context>>8&255,
        'status_code':context&255,'command_issued':bool(flags&2),
        'registers':dict(zip(hce.FAILURE_REGS,map(hex,values)))}
    reset_flags,release,assert_low=struct.unpack_from('>IQQ',raw,340)
    if reset_flags&~15:raise ValueError('invalid reset flags')
    read=dict(zip(FIELDS,w[90:114]));read['status']=READ_STATES[read['status_code']] if read['status_code']<len(READ_STATES) else 'unknown'
    read.update({'lun':2,'block_bytes':4096,'head_lba':8,'tail_lba':120,'head_prefix_hex':raw[456:520].hex()})
    if ver==2:
        m1a_code=read.pop('list_address_low')
        writes_packed=read.pop('list_address_high')
        log_crc=read.pop('command_address_low')
        list_lo=read.pop('data_address_low')
        read['list_address_low']=list_lo
        read['m1a']={
            'state_code':m1a_code,
            'state':M1A_STATES[m1a_code] if m1a_code<len(M1A_STATES) else 'unknown',
            'write_sent':writes_packed>>16,
            'write_completed':writes_packed&65535,
            'log_crc32':log_crc
        }
    trace=[]
    for i in range(min(count,6)):
        op,result,value=struct.unpack_from('>3I',raw,520+12*i)
        trace.append({'opcode':hex(op>>16),'attribute':hex(op&65535),'result':result&255,'is_low24':hex(result>>8),'value':hex(value)})
    physical=snapshots[0][17]==0x01440000
    platform_ok=(snapshots[1][15]==(snapshots[0][15]|128) and w[3]>>16==2 and reset_flags==15 and release==assert_low==0) if physical else w[3]>>16==0 and reset_flags==0
    if ver==1:
        scsi_ok=read['scsi_sent'] in (3,4) and read['scsi_completed']==read['scsi_sent']
    else:
        m1a=read['m1a']
        if m1a['state_code'] in (1,2):
            scsi_ok=(read['scsi_sent'] in (3,4) and read['scsi_completed']==read['scsi_sent']
                and m1a['write_sent']==0 and m1a['write_completed']==0 and read['scsi_stage']==3)
        elif m1a['state_code']==3:
            scsi_ok=(read['scsi_sent'] in (6,7) and read['scsi_completed']==read['scsi_sent']
                and m1a['write_sent']==2 and m1a['write_completed']==2 and read['scsi_stage']==6)
        else:
            scsi_ok=False
    protocol=(w[2]==0 and w[3]&65535==2 and w[4]==1 and w[6]==2 and snapshots[0]==snapshots[2]
        and ready&0xb==0xb and changed&restored==changed and (changed&6)&verified==changed&6 and failure is None
        and platform_ok and read['status_code']==0 and read['restored']==1 and read['initialization_stage']==4
        and read['initialization_sent']>=3 and read['initialization_completed']==read['initialization_sent']
        and read['flag_reads']>=1 and read['flag_value']==0 and read['initialization_ocs']==0
        and scsi_ok and read['scsi_ocs']==0 and read['head_bytes']==4096 and read['tail_bytes']==65536)
    status=(hce.STATES[w[2]] if w[2]<len(hce.STATES) else
        'read-'+READ_STATES[w[2]-20] if 20<=w[2]<20+len(READ_STATES) else 'unknown')
    r={'status':status,'status_code':w[2],'protocol_version':ver,'entry_el':w[5]>>2,
       'host_restored':bool(w[4]),'hce_writes':w[3]&65535,'xoufs_writes':w[3]>>16,
       'snapshots':{n:dict(zip(hce.REGS,map(hex,v))) for n,v in zip(['before','enabled','after'],snapshots)},
       'link':{'hcs_after_startup':hex(ready),'uic_commands':count,'trace':trace,'trace_truncated':count>6,
               'failure_snapshot':failure,'uecpa_after_link':hex(uecpa),'changed_attribute_mask':hex(changed)},
       'reset':{'flags':hex(reset_flags),'release_return':hex(release),'assert_return':hex(assert_low),'physical_pin_readback':False},
       'read':read,'protocol_passed':bool(protocol),'content_verified':False,'passed':bool(protocol),
       'scope':'Own DMA list, NOP, fDeviceInit SET/READ, TUR, LUN2 READ(10)' + ('; M1a bounded LBA 120..135 consume+log WRITE(10)' if ver==2 else '; no storage-write commands')}
    if not physical:r['platform_coverage']='MTK attributes, XOUFS and SMC omitted on QEMU; not emulated or verified'
    if misc is not None:
        if len(misc)!=524288:raise ValueError('expected full 512 KiB misc snapshot')
        tail=misc[448*1024:]
        comparison={'head_crc32_matches':read['head_bytes']==4096 and read['head_crc32']==zlib.crc32(misc[:4096]),
            'head_prefix_matches':read['head_bytes']==4096 and raw[456:520]==misc[:64],
            'tail_crc32_matches':read['tail_bytes']==65536 and read['tail_crc32']==zlib.crc32(tail)}
        if ver==2 and read['m1a']['state_code']==3:
            m1a_tail=decode_m1a_tail(tail)
            r['m1a_tail']=m1a_tail
            comparison['m1a_disarmed']=m1a_tail['header_magic']=='0x4d314144' and m1a_tail['header_state']==2 and m1a_tail['header_crc32_ok']
            comparison['m1a_log_valid']=(m1a_tail['log_magic']=='0x4d31414c' and m1a_tail['log_body_crc32_ok']
                and m1a_tail['log_block_crc32']==read['m1a']['log_crc32']
                and 'TB375FC stage0 M1a partition channel OK' in m1a_tail['log_text'])
        r['comparison']=comparison;r['content_verified']=all(comparison.values());r['passed']=r['passed'] and r['content_verified']
    return r
if __name__=='__main__':
    p=argparse.ArgumentParser(description=__doc__);p.add_argument('property',type=Path);p.add_argument('--misc',type=Path)
    a=p.parse_args();r=decode(a.property.read_bytes(),a.misc.read_bytes() if a.misc else None)
    print(json.dumps(r,indent=2));sys.exit(0 if r['passed'] else 1)
