#!/usr/bin/env python3
# Read one file through HTTP Range -> stored IPSW member -> UDIF -> APFS.
# Uses UniXNU's RangeFile and HakiOS's existing read-only filesystem parsers.
import sys,io,zipfile,struct,plistlib,tomllib,json,hashlib,os
from pathlib import Path
ROOT=Path(__file__).resolve().parents[4];sys.path.insert(0,str(ROOT/'work/references/unixnu/scripts'))
from unixnu.ipsw import RangeFile
sys.path.insert(0,str(ROOT/'work/variants/ipad-pro-105-16.5-20F66/tools/apfs'))
import apfs,dmg
W=Path(os.environ.get('TB375FC_METAL_WORK',ROOT/'work/metal-ios'))/'qc17';W.mkdir(parents=True,exist_ok=True)
cfg=tomllib.loads((ROOT/'work/references/unixnu/profiles/os/ipados-17.7.11-21H461/profile.toml').read_text())['ipsw']
print('open remote IPSW',flush=True)
remote=RangeFile(cfg['url'],block=1<<20)
archive=zipfile.ZipFile(remote)
manifest=plistlib.loads(archive.read('BuildManifest.plist'))
identity=next(i for i in manifest['BuildIdentities'] if i['Info']['DeviceClass']==cfg['device_class'] and i['Info']['RestoreBehavior']=='Erase')
print('manifest',manifest['ProductVersion'],manifest['ProductBuildVersion'],flush=True)
assert manifest['ProductVersion']==cfg['version'] and manifest['ProductBuildVersion']==cfg['build']
name=identity['Manifest']['OS']['Info']['Path'];info=archive.getinfo(name)
print('OS member',name,'size',info.file_size,'compression',info.compress_type,flush=True)
assert info.compress_type==zipfile.ZIP_STORED
remote.seek(info.header_offset);hdr=remote.read(30);assert hdr[:4]==b'PK\x03\x04'
filename,extra=struct.unpack_from('<HH',hdr,26);base=info.header_offset+30+filename+extra
class Member:
 def __init__(self):self.position=0
 def seek(self,offset,whence=0):
  self.position={0:offset,1:self.position+offset,2:info.file_size+offset}[whence];return self.position
 def tell(self):return self.position
 def read(self,length=-1):
  if length<0:length=info.file_size-self.position
  length=min(length,info.file_size-self.position)
  remote.seek(base+self.position);data=remote.read(length);self.position+=len(data);return data
image=dmg.Dmg.__new__(dmg.Dmg)
image.path=name;image.f=Member();image.file_size=info.file_size
image._read_trailer();image._read_plist();image._cache_key=None;image._cache_buf=None
parts=[p for p in dmg.read_gpt(image) if p.type_guid==dmg.APFS_PART_TYPE]
print('APFS parts',parts,flush=True)
view=apfs.DmgImage.__new__(apfs.DmgImage);view.path=name;view.dmg=image;view.base=parts[0].offset;view.size=parts[0].length
apfs.open_image=lambda path:view
container=apfs.Container('remote-iPadOS17')
for volume in container.volumes():
 print('volume',volume.volname,flush=True)
 entry=volume.lookup('/System/Library/Frameworks/QuartzCore.framework/default.metallib')
 if entry:
  inode=volume.inode(entry[0]);print('found inode',entry[0],'size',inode.size,flush=True)
  data=inode.contents()
  assert hashlib.sha256(data).hexdigest()=='606f913adf520420f9b4bb666efb782a68c830f082f1e559e17b20d0d13adbc9', 'unexpected QuartzCore library'
  (W/'default.metallib').write_bytes(data)
  record=dict(source_url=cfg['url'],member=name,version=cfg['version'],build=cfg['build'],path='/System/Library/Frameworks/QuartzCore.framework/default.metallib',size=len(data),sha256=hashlib.sha256(data).hexdigest())
  (W/'source.json').write_text(json.dumps(record,indent=2)+'\n');print(record,flush=True);break
else:raise RuntimeError('QuartzCore metallib not found')
