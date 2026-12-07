#!/usr/bin/env python3
"""Rebase Ken-u/MaliMetal Metal-only patches on Mesa 26.3.0 (G4 src)."""
from pathlib import Path
import subprocess, sys, re
root=Path(sys.argv[1]); patches=Path(sys.argv[2])
def change(file, old, new):
 p=root/file; s=p.read_text(); assert s.count(old)==1, (file,old,s.count(old)); p.write_text(s.replace(old,new))
def apply(n, exclude):
 p=next(patches.glob(n+'-*.patch')); s=p.read_text()
 sections=re.split(r'(?=^--- a/)',s,flags=re.M)
 for section in sections:
  if not section.startswith('--- a/'): continue
  file=section.splitlines()[0][6:].split('\t')[0]
  if file in exclude: continue
  subprocess.run(['patch','--batch','--fuzz=0','-p1','-d',str(root)],input=section,text=True,check=True)
# 0004: host-import plumbing applies except the moved physical-device property.
apply('0004',{'src/panfrost/vulkan/panvk_vX_physical_device.c','src/panfrost/lib/kmod/pan_kmod.c'})
# pan_kmod.c's post-import context changed; insert the exact added function.
s=next(patches.glob('0004-*.patch')).read_text()
block=s.split('--- a/src/panfrost/lib/kmod/pan_kmod.c')[1].split('--- a/')[0]
added='\n'.join(l[1:] for l in block.splitlines() if l.startswith('+') and not l.startswith('+++'))+'\n'
# Mesa 26.3 moved fd import into the backend; keep host-handle import there too.
added=added.replace('dev->ops->bo_import(dev, handle, size)', 'panthor_kmod_bo_import_handle(dev, handle, size)')
change('src/panfrost/lib/kmod/panthor_kmod.c','static struct pan_kmod_bo *\npanthor_kmod_bo_import(struct pan_kmod_dev *dev, int fd)',added+'\nstatic struct pan_kmod_bo *\npanthor_kmod_bo_import(struct pan_kmod_dev *dev, int fd)')
change('src/panfrost/vulkan/panvk_vX_physical_device.c', '      .EXT_external_memory_dma_buf = true,', '      .EXT_external_memory_dma_buf = true,\n#ifdef __APPLE__\n      .EXT_external_memory_host = true,\n#endif')
change('src/panfrost/vulkan/panvk_vX_physical_device.c','      .minMemoryMapAlignment = os_page_size,','      .minMemoryMapAlignment = os_page_size,\n#ifdef __APPLE__\n      .minImportedHostPointerAlignment = 4096,\n#endif')
# 0006 is upstream for arch >= 10 in 26.3.0, including color/depth/stencil ordering.
s=(root/'src/panfrost/vulkan/panvk_vX_physical_device.c').read_text()
assert '.EXT_rasterization_order_attachment_access = PAN_ARCH >= 10' in s
assert '.rasterizationOrderColorAttachmentAccess = PAN_ARCH >= 10' in s
apply('0008',{'src/panfrost/vulkan/csf/panvk_vX_cmd_draw.c'})
f='src/panfrost/vulkan/csf/panvk_vX_cmd_draw.c'
change(f,'out->rt_written = color_attachment_written_mask(fs, &dyns->cal);','out->rt_written = color_attachment_effective_written_mask(fs, dyns);')
change(f,'                     dyn_gfx_state_dirty(cmdbuf, COLOR_ATTACHMENT_MAP);','                     dyn_gfx_state_dirty(cmdbuf, COLOR_ATTACHMENT_MAP) ||\n                     dyn_gfx_state_dirty(cmdbuf, CB_WRITE_MASKS) ||\n                     dyn_gfx_state_dirty(cmdbuf, CB_COLOR_WRITE_ENABLES);')
change(f,'   bool dcd1_dirty = dyn_gfx_state_dirty(cmdbuf, MS_RASTERIZATION_SAMPLES) ||','   bool dcd1_dirty = dyn_gfx_state_dirty(cmdbuf, MS_RASTERIZATION_SAMPLES) ||\n                     dyn_gfx_state_dirty(cmdbuf, CB_WRITE_MASKS) ||\n                     dyn_gfx_state_dirty(cmdbuf, CB_COLOR_WRITE_ENABLES) ||')
apply('0011',{'src/panfrost/vulkan/csf/panvk_vX_cmd_draw.c'})
change(f,'fs->info.fs.can_fpk && !(rt_mask & ~out->rt_written) &&','fs->info.fs.can_fpk &&\n             (!cmdbuf->state.gfx.render.fpk_needs_all_rts ||\n              !(rt_mask & ~out->rt_written)) &&')
change(f,'   cmdbuf->state.gfx.render.bound_attachments = 0;','   cmdbuf->state.gfx.render.bound_attachments = 0;\n   render->fpk_needs_all_rts = panvk_fpk_needs_all_rts_from_env();')
print('Metal-only patches rebased: 0004, 0008, 0011; 0006 already upstream')
