#!/usr/bin/env python3
"""Verify reset ABI against paired firmware, offline; never access the device."""
import argparse,hashlib,json,struct
from pathlib import Path
from capstone import Cs,CS_ARCH_ARM64,CS_MODE_LITTLE_ENDIAN
ROOT=Path(__file__).resolve().parent.parent
LK_SHA='c944247d201586107f447e3a2fbbca6f3ccbfee682019e335eff74a9aa8e33a8'
TEE_SHA='8b3a340bba0827d3a4a4b9e6e6648d4c62e37dbf9207bdec173091fac4dc2c60'
def main():
    ap=argparse.ArgumentParser(description=__doc__);ap.add_argument('--out',required=True,type=Path)
    out=ap.parse_args().out
    lk=(ROOT.parent/'.local/postinstall/root-gapps/post-root-backup/lk_a.img').read_bytes()
    tee=(ROOT/'work/evidence/lk-reset-path-20261105/tee_a.img').read_bytes()
    assert hashlib.sha256(lk).hexdigest()==LK_SHA and hashlib.sha256(tee).hexdigest()==TEE_SHA
    def payload(raw,name):
        assert struct.unpack_from('<I',raw)[0]==0x58881688
        assert struct.unpack_from('<I',raw,52)[0]==512
        assert raw[8:40].split(b'\0')[0]==name
        n=struct.unpack_from('<I',raw,4)[0];assert n+512<=len(raw)
        return raw[512:512+n]
    lk=payload(lk,b'lk');atf=payload(tee,b'atf')
    md=Cs(CS_ARCH_ARM64,CS_MODE_LITTLE_ENDIAN);checked=[]
    def ins(blob,address,mnemonic,operands):
        i=next(md.disasm(blob[address:address+4],address))
        assert (i.mnemonic,i.op_str)==(mnemonic,operands),(hex(address),i.mnemonic,i.op_str)
        checked.append({'image':'lk' if blob is lk else 'atf','offset':hex(address),'instruction':mnemonic+' '+operands})
    # Fixed board selector takes the secure path. Both low and high requests
    # call the SMC wrapper; never infer the dormant direct-MMIO path is usable.
    for a,m,o in [(0x18de4,'mov','w0, #2'),(0x18de8,'ret',''),
        (0x84434,'bl','#0x828a8'),(0x8443c,'bl','#0x7fe04'),
        (0x828d4,'b.eq','#0x828ec'),(0x828f8,'mov','w1, #2'),
        (0x828fc,'mov','x2, xzr'),(0x82920,'bl','#0x1af7c'),
        (0x827d4,'mov','w1, #2'),(0x827d8,'mov','w2, #1'),
        (0x827fc,'bl','#0x1af7c'),(0x82800,'mov','w0, #0x2710'),
        (0x82804,'bl','#0x64864'),(0x82814,'str','w9, [x8, #0x34]'),
        (0x1af7c,'smc','#0')]:ins(lk,a,m,o)
    services={}
    for a,name,handler,fid in [(0x676c0,'lk',0x46658,0xc200040d),
                                (0x676a0,'kernel',0x467fc,0xc2000276)]:
        fn,id32,id64,string,index=struct.unpack_from('<QIIQQ',atf,a)
        assert fn==0x48800000+handler and id64==fid and id32==fid^0x40000000
        n=string-0x48800000;assert 0<=n<len(atf)
        services[name]={'table_offset':hex(a),'smc64':hex(id64),'handler':hex(handler),
                        'name':atf[n:atf.index(0,n)].decode()}
    for a,m,o in [(0x4666c,'cmp','x0, #2'),(0x46674,'mov','w0, w1'),
        (0x46678,'bl','#0x46778'),(0x4667c,'b','#0x4673c'),
        (0x4673c,'mov','x0, xzr'),(0x467b0,'mov','w8, #0x8090'),
        (0x467b8,'movk','w8, #0x112b, lsl #16'),
        (0x467c4,'and','w9, w9, #0xfffffffe'),(0x467c8,'orr','w9, w9, w10'),
        (0x467d4,'str','w9, [x8]')]:ins(atf,a,m,o)
    reset_branch=0x46844+struct.unpack_from('<H',atf,0x543ac)[0]*4
    assert reset_branch==0x468ec
    for a,m,o in [(0x46804,'mov','x19, x1'),(0x46808,'mov','x8, x0'),
        (0x46820,'sub','x9, x8, #1'),(0x46838,'ldrh','w11, [x8, x9, lsl #1]'),
        (0x468ec,'mov','w0, w19'),(0x468f0,'bl','#0x46778'),
        (0x468f4,'b','#0x46d18'),(0x46d18,'mov','x0, xzr')]:ins(atf,a,m,o)
    result={'passed':True,'lk_sha256':LK_SHA,'tee_sha256':TEE_SHA,'services':services,
        'chosen_smc':'0xc2000276','kernel_subcommand_2_branch':hex(reset_branch),
        'checked_instructions':checked,'scope':'Exact static ABI and shutdown/init paths only',
        'limitations':'ATF reset helper has resource/security gates; return 0 alone does not prove the physical reset pin changed. EL1/GeniZone runtime service availability remains untested.'}
    out.write_text(json.dumps(result,indent=2)+'\n');print(json.dumps(result,indent=2))
if __name__=='__main__':main()
