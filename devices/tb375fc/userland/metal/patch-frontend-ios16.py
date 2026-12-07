#!/usr/bin/env python3
"""Rebase Scion's iOS 16 hooks and pass packed vector constants to the bridge."""
from pathlib import Path
import sys,re
w=Path(sys.argv[1]); patch=Path(sys.argv[2]).read_text()
p=w/'NativeBridgeMetalFrontend.mm';s=p.read_text()
if 'native_bridge_metal_variant_hook' not in s:
 hunks=re.split(r'(?=^@@ )',patch,flags=re.M)
 def added(prefix):
  h=next(h for h in hunks if h.startswith(prefix))
  return '\n'.join(l[1:] for l in h.splitlines() if l.startswith('+') and not l.startswith('+++'))+'\n'
 block=added('@@ -1442')
 split=block.index("// (hakios) iOS 16's pipeline")
 helper,method=block[:split],block[split:]
 a='@implementation NBLibrary\n';assert s.count(a)==1
 s=s.replace(a,helper+'\n'+a+method)
 render=added('@@ -4367')
 a=' if(reflection)*reflection=nil;\n auto *p=new NBRenderDescriptor();';assert s.count(a)==1
 s=s.replace(a,' if(reflection)*reflection=nil;\n'+render+' auto *p=new NBRenderDescriptor();')
 print('iOS 16 functionCache and CA variant hooks applied')
# QuartzCore's pipeline library specializes uchar3 (MTLDataType 51). Ken-u's
# frontend refused every 3-lane vector before reaching the runtime. The bridge's
# constant_bytes() already uses packed lane counts, including 3 (not SIMD ABI
# padding); use the same mapping for every scalar family at the frontend.
a=s.index('static uint64_t constantBytes(uint64_t type) {')
b=s.index('static std::string quartzCoreCallers();',a)
s=s[:a]+'''static uint64_t constantBytes(uint64_t type) {
 static const struct { uint64_t first, scalar; } families[] = {
  {3,4}, {16,2}, {29,4}, {33,4}, {37,2}, {41,2},
  {45,1}, {49,1}, {53,1}, {81,8}, {85,8}, {121,2}
 };
 for (const auto &family : families)
  if(type >= family.first && type < family.first + 4)
   return (type - family.first + 1) * family.scalar;
 return 0;
}
'''+s[b:]
s=s.replace('// Bytes of a function constant of MTLDataType `type` (scalars and 2/4-wide vectors; 3-wide vectors are not qualified).',
            '// Packed bytes of a function constant, matching the bridge constant_bytes() mapping.')
# iOS 16.5 MTLCompiler maxes out at -std=metal3.0 (rejects iOS 17's -std=metal3.1).
old_ver = 'const NSUInteger version=options && options.languageVersion?(NSUInteger)options.languageVersion:(NSUInteger)MTLLanguageVersion3_1;'
new_ver = 'NSUInteger version=options && options.languageVersion?(NSUInteger)options.languageVersion:(NSUInteger)MTLLanguageVersion3_0;\n if(version>(NSUInteger)MTLLanguageVersion3_0)version=(NSUInteger)MTLLanguageVersion3_0;'
if old_ver in s:
 s = s.replace(old_ver, new_ver, 1)
 print('iOS 16.5 MSL language version clamped to metal3.0')
# Port AdrenoMetal a38e12a: fill _MTLDevice base limits struct from measured
# device answers so CoreImage (CIMetalDeviceGetLimits) & IconRendering see real
# texture bounds instead of 0x0 (which forced MapKit/CoreImage into broken GLES).
old_init_limits = '- (void)initLimits {}'
new_init_limits = '- (void)initLimits {fillBaseLimits(self);}'
old_install_ans = 'static void installAnswers(Class cls) {'
fill_base_limits_fn = '''static void fillBaseLimits(id device) {
 Class base=objc_getClass("_MTLDevice");
 SEL limitsSel=sel_registerName("limits");
 if(!base || !device || ![device isKindOfClass:base] || !class_getInstanceMethod(base,limitsSel))return;
 uint8_t *limits=((uint8_t *(*)(id,SEL))objc_msgSend)(device,limitsSel);
 const ptrdiff_t at=limits-(uint8_t *)(__bridge void *)device;
 const ptrdiff_t instance=(ptrdiff_t)class_getInstanceSize(base);
 if(!limits || at<=0 || at>=instance)return;
 ptrdiff_t end=instance;bool found=false;
 unsigned count=0;Ivar *ivars=class_copyIvarList(base,&count);
 for(unsigned i=0;i<count;i++) {
  const ptrdiff_t offset=ivar_getOffset(ivars[i]);
  if(offset==at)found=true;
  else if(offset>at && offset<end)end=offset;
 }
 free(ivars);
 if(!found || end-at<8)return;
 const size_t size=(size_t)(end-at);
 unsigned filled=0;
 for(const auto &answer:gAnswers) {
  const char *name=sel_getName(answer.first);
  if(strncmp(name,"max",3) && strncmp(name,"min",3))continue;
  Method own=class_getInstanceMethod(object_getClass(device),answer.first),original=class_getInstanceMethod(base,answer.first);
  if(!own || !original || method_getTypeEncoding(own)[0]!='Q' || method_getNumberOfArguments(original)!=2)continue;
  NSUInteger (*getter)(id,SEL)=(NSUInteger (*)(id,SEL))method_getImplementation(original);
  for(size_t offset=0;offset+4<=size;offset+=4) {
   uint32_t saved;memcpy(&saved,limits+offset,4);
   const uint32_t marker=0x5a17c000u|(uint32_t)(offset&0xfff);
   memcpy(limits+offset,&marker,4);
   const NSUInteger seen=getter(device,answer.first);
   memcpy(limits+offset,&saved,4);
   if((uint32_t)seen!=marker || (seen>>32)!=0)continue;
   bool wide=false;
   if(offset+8<=size) {
    uint32_t next,one=1;memcpy(&next,limits+offset+4,4);
    memcpy(limits+offset,&marker,4);memcpy(limits+offset+4,&one,4);
    wide=(getter(device,answer.first)>>32)==1;
    memcpy(limits+offset,&saved,4);memcpy(limits+offset+4,&next,4);
   }
   const uint64_t value=answer.second;
   if(wide)memcpy(limits+offset,&value,8);
   else {const uint32_t narrow=value>UINT32_MAX?UINT32_MAX:(uint32_t)value;memcpy(limits+offset,&narrow,4);}
   ++filled;
   break;
  }
 }
 NBLOG(@"native-metal: base limits: %u fields of %zu bytes filled from the device's answers",filled,size);
}
static void installAnswers(Class cls) {'''
if old_init_limits in s and old_install_ans in s:
 s = s.replace('@implementation NBDeviceMethods\n', 'static void fillBaseLimits(id device);\n@implementation NBDeviceMethods\n', 1)
 s = s.replace(old_init_limits, new_init_limits, 1)
 s = s.replace(old_install_ans, fill_base_limits_fn, 1)
 print('AdrenoMetal a38e12a fillBaseLimits enabled')
# Do not pin large (>=4 MiB) IOSurfaces (2K/4K YCbCr video frames & 2944x1634
# WebGL canvases) in gHeldImports: without a memorypressure daemon they stay
# pinned across frames, starving CVPixelBufferPool recycling and exhausting VA.
old_hold = 'static void holdImport(uint64_t identity,uint64_t address,uint64_t bytes,NBBuffer *buffer,IOSurfaceRef surface,std::vector<NBBuffer *> &gone,SurfaceReleases &released) {\n pruneHeldImports(false,gone,released);'
new_hold = old_hold + '\n if(bytes>=(4u<<20) && surface)return;'
if old_hold in s and 'if(bytes>=(4u<<20) && surface)return;' not in s:
 s = s.replace(old_hold, new_hold, 1)
 print('Large (>=4 MiB) IOSurface gHeldImports bypass enabled')
# Port AdrenoMetal 397283c: track render-server IOSurface use-count on
# NBCommandBuffer lifetime (commit -> finish/dealloc) rather than NBTexture
# lifetime, so CAImageQueue and CVPixelBufferPool see IOSurfaceIsInUse == 0
# as soon as GPU compositing finishes (instead of leaking 24+ 4K surfaces
# until QuartzCore evicts its texture cache).
# Also port AdrenoMetal PR #79 (545f65b): replace @synchronized(self) in
# NBCommandBuffer with a dedicated std::mutex _callbackLock so caller-held
# command buffer monitors across waitUntilCompleted cannot deadlock completion.
old_gcounts = 'static const bool gCountsSurfaceUse=!strcmp(getprogname(),"backboardd");'
new_gcounts = old_gcounts + '''
static bool surfaceUseCmdbufEnabled() {
 static const bool enabled=[] {
  const char *env=getenv("METAL2VULKAN_SURFACE_USE_CMDBUF");
  return !(env && strcmp(env,"0")==0);
 }();
 return enabled;
}'''
if old_gcounts in s and 'surfaceUseCmdbufEnabled' not in s:
 s = s.replace(old_gcounts, new_gcounts, 1)
old_countuse = '- (void)countUse {if(_surface && !_counted && gCountsSurfaceUse){IOSurfaceIncrementUseCount(_surface);_counted=YES;}}'
new_countuse = '- (void)countUse {if(surfaceUseCmdbufEnabled())return;if(_surface && !_counted && gCountsSurfaceUse){IOSurfaceIncrementUseCount(_surface);_counted=YES;}}'
if old_countuse in s:
 s = s.replace(old_countuse, new_countuse, 1)
old_cb_impl = '@implementation NBCommandBuffer\n'
new_cb_impl = '''struct CountedSurfaceGuard {
 std::mutex lock;
 std::vector<IOSurfaceRef> surfaces;
 void add(IOSurfaceRef s) { if(!s)return; IOSurfaceIncrementUseCount(s); CFRetain(s); std::lock_guard<std::mutex> g(lock); surfaces.push_back(s); }
 void release() { std::vector<IOSurfaceRef> rel; { std::lock_guard<std::mutex> g(lock); rel.swap(surfaces); } for(IOSurfaceRef s:rel){ IOSurfaceDecrementUseCount(s); CFRelease(s); } }
 ~CountedSurfaceGuard() { release(); }
};
@implementation NBCommandBuffer {
 CountedSurfaceGuard _countedSurfaces;
 std::mutex _callbackLock;
}
'''
if old_cb_impl in s and 'struct CountedSurfaceGuard' not in s:
 s = s.replace(old_cb_impl, new_cb_impl, 1)
old_cb_finish = ' [_surfaces removeAllObjects];[_resourceOwners removeAllObjects];'
new_cb_finish = ' [_surfaces removeAllObjects];[_resourceOwners removeAllObjects];\n _countedSurfaces.release();'
if old_cb_finish in s and '_countedSurfaces.release();' not in s:
 s = s.replace(old_cb_finish, new_cb_finish, 1)
old_cb_commit = ' if(asyncFlushWanted() && _surfaces.count)flushJob=startSurfaceFlush(_surfaces);'
new_cb_commit = ''' if(gCountsSurfaceUse && surfaceUseCmdbufEnabled() && _surfaces.count) {
  for(NBTexture *t in _surfaces)_countedSurfaces.add(t.surface);
 }
 if(asyncFlushWanted() && _surfaces.count)flushJob=startSurfaceFlush(_surfaces);'''
if old_cb_commit in s and '_countedSurfaces.add(' not in s:
 s = s.replace(old_cb_commit, new_cb_commit, 1)
 print('AdrenoMetal 397283c command-buffer IOSurface use-count enabled')
cb_monitor_replacements = [
 ('''- (id)userDictionary {
 @synchronized(self) {
  NSMutableDictionary *dictionary=objc_getAssociatedObject(self,&kUserDictionaryKey);
  if(!dictionary){dictionary=[NSMutableDictionary dictionary];objc_setAssociatedObject(self,&kUserDictionaryKey,dictionary,OBJC_ASSOCIATION_RETAIN_NONATOMIC);}
  return dictionary;
 }
}''',
  '''- (id)userDictionary {
 std::lock_guard<std::mutex> lock(_callbackLock);
 NSMutableDictionary *dictionary=objc_getAssociatedObject(self,&kUserDictionaryKey);
 if(!dictionary){dictionary=[NSMutableDictionary dictionary];objc_setAssociatedObject(self,&kUserDictionaryKey,dictionary,OBJC_ASSOCIATION_RETAIN_NONATOMIC);}
 return dictionary;
}'''),
 ('- (void)addScheduledHandler:(MTLCommandBufferHandler)block {if(block)@synchronized(self){[_scheduledHandlers addObject:[block copy]];}}',
  '- (void)addScheduledHandler:(MTLCommandBufferHandler)block {if(block){std::lock_guard<std::mutex> lock(_callbackLock);[_scheduledHandlers addObject:[block copy]];}}'),
 ('- (void)addCompletedHandler:(MTLCommandBufferHandler)block {if(block)@synchronized(self){[_completedHandlers addObject:[block copy]];}}',
  '- (void)addCompletedHandler:(MTLCommandBufferHandler)block {if(block){std::lock_guard<std::mutex> lock(_callbackLock);[_completedHandlers addObject:[block copy]];}}'),
 ('  @synchronized(self){self.schedulingDeferred=YES;}',
  '  {std::lock_guard<std::mutex> lock(_callbackLock);self.schedulingDeferred=YES;}'),
 (''' @synchronized(self){
  _schedulingDelivered=YES;handlers=[_scheduledHandlers copy];[_scheduledHandlers removeAllObjects];
 }''',
  ''' {std::lock_guard<std::mutex> lock(_callbackLock);
  _schedulingDelivered=YES;handlers=[_scheduledHandlers copy];[_scheduledHandlers removeAllObjects];
 }'''),
 ('  @synchronized(self){self.schedulingDeferred=NO;_schedulingDelivered=YES;scheduledHandlers=[_scheduledHandlers copy];[_scheduledHandlers removeAllObjects];}',
  '  {std::lock_guard<std::mutex> lock(_callbackLock);self.schedulingDeferred=NO;_schedulingDelivered=YES;scheduledHandlers=[_scheduledHandlers copy];[_scheduledHandlers removeAllObjects];}'),
 (''' NSArray *completedHandlers;
 @synchronized(self){
  // A frontend refusal or a failed submission never scheduled. Unblock its waiter without inventing a scheduled event.
  if(!_schedulingDelivered){_schedulingDelivered=YES;[_scheduledHandlers removeAllObjects];dispatch_group_leave(_schedulingHandlers);}
  completedHandlers=[_completedHandlers copy];[_completedHandlers removeAllObjects];
 }''',
  ''' NSArray *failedScheduledHandlers=nil;
 NSArray *completedHandlers;
 {std::lock_guard<std::mutex> lock(_callbackLock);
  // Port AdrenoMetal PR #78 (e14b5d0): deliver scheduled handlers on failed CBs so ANGLE/Metal callers waiting on scheduled never deadlock.
  if(!_schedulingDelivered){_schedulingDelivered=YES;failedScheduledHandlers=[_scheduledHandlers copy];[_scheduledHandlers removeAllObjects];dispatch_group_leave(_schedulingHandlers);}
  completedHandlers=[_completedHandlers copy];[_completedHandlers removeAllObjects];
 }'''),
 (' void (^run)(void)=^{\n  for(MTLCommandBufferHandler block in completedHandlers)block((id<MTLCommandBuffer>)self);',
  ' void (^run)(void)=^{\n  for(MTLCommandBufferHandler block in failedScheduledHandlers)block((id<MTLCommandBuffer>)self);\n  for(MTLCommandBufferHandler block in completedHandlers)block((id<MTLCommandBuffer>)self);'),
 (' @synchronized(self){handlers=[_completedHandlers copy];[_completedHandlers removeAllObjects];}',
  ' {std::lock_guard<std::mutex> lock(_callbackLock);handlers=[_completedHandlers copy];[_completedHandlers removeAllObjects];}'),
]
cb_monitor_hits = 0
for old_m, new_m in cb_monitor_replacements:
 if old_m in s:
  s = s.replace(old_m, new_m, 1)
  cb_monitor_hits += 1
if cb_monitor_hits:
 print(f'AdrenoMetal PR #79 _callbackLock enabled ({cb_monitor_hits} sites)')
# Port AdrenoMetal 76c5eed + 88c2867 singleSample() + deferred store actions &
# depth clip mode to NBRenderEncoder (fixes ANGLE/WebGL2 default antialias:true
# 4x MSAA blank output on PanVK while saving 4x MSAA renderbuffer RAM).
h = w / 'bridge/NativeMetalObjects.h'
if h.exists():
 hs = h.read_text()
 if 'nmb_render_set_color_store_action' not in hs:
  hanchor = 'bool nmb_render_set_visibility_mode(NmbEncoder *, uint64_t mode, uint64_t offset);'
  if hanchor in hs:
   hs = hs.replace(hanchor, hanchor + '\nbool nmb_render_set_depth_clip_mode(NmbEncoder *, uint64_t mode);\nbool nmb_render_set_color_store_action(NmbEncoder *, uint64_t action, uint32_t index);\nbool nmb_render_set_depth_store_action(NmbEncoder *, uint64_t action);\nbool nmb_render_set_stencil_store_action(NmbEncoder *, uint64_t action);', 1)
   h.write_text(hs)
old_tex_desc = '''static bool textureDescriptor(MTLTextureDescriptor *d,NmbTextureDescriptor *out) {
 if(!d)return false;
 *out={(uint64_t)d.textureType,gNarrowXR?narrowXR(d.pixelFormat):(uint64_t)d.pixelFormat,d.width,d.height,d.depth,d.mipmapLevelCount,d.sampleCount,d.arrayLength,(uint64_t)d.usage,(uint64_t)d.resourceOptions,
       textureRotation(d),textureFlag(d,"framebufferOnly"),textureFlag(d,"isDrawable")};'''
new_tex_desc = '''static bool singleSample() {
 static const bool enabled=[] {
  if(const char *value=getenv("NATIVE_METAL_SINGLE_SAMPLE"))return strcmp(value,"0")!=0;
  return true;
 }();
 return enabled;
}
struct SingleSampleCopy {
 NmbTexture *source,*destination;
 uint64_t sourceLevel,sourceSlice,destinationLevel,destinationSlice;
 std::array<uint64_t,3> sourceOrigin,destinationOrigin,size;
 uint8_t slot;
 bool active;
};
''' + old_tex_desc + '''
 if(singleSample() && out->samples>1) {
  out->samples=1;
  if(out->type==MTLTextureType2DMultisample)out->type=MTLTextureType2D;
  if(out->type==MTLTextureType2DMultisampleArray)out->type=MTLTextureType2DArray;
  if((out->options&MTLResourceStorageModeMask)==MTLResourceStorageModeMemoryless)
   out->options=(out->options&~MTLResourceStorageModeMask)|MTLResourceStorageModePrivate;
 }'''
if old_tex_desc in s and 'static bool singleSample()' not in s:
 s = s.replace(old_tex_desc, new_tex_desc, 1)
 print('singleSample() textureDescriptor downgrade enabled')
old_enc_iface = '@interface NBEncoder : NBObject {\n @public'
new_enc_iface = '@interface NBEncoder : NBObject {\n @public\n std::vector<SingleSampleCopy> *_resolveCopies;'
if old_enc_iface in s and '_resolveCopies' not in s:
 s = s.replace(old_enc_iface, new_enc_iface, 1)
old_enc_dealloc = '- (void)dealloc {if(_handle)nmb_encoder_discard(_handle);}'
new_enc_dealloc = '- (void)dealloc {if(_handle)nmb_encoder_discard(_handle);if(_resolveCopies){delete _resolveCopies;_resolveCopies=nullptr;}}'
if old_enc_dealloc in s and 'delete _resolveCopies;' not in s:
 s = s.replace(old_enc_dealloc, new_enc_dealloc, 1)
old_end_enc = ''' ENCODE(NmbEncoder *handle=self->_handle;self->_handle=nullptr;
        if(!handle){[self->_commandBuffer refuse:@"endEncoding twice"];return;}
        [self check:nmb_encoder_end(handle) what:"endEncoding"]);'''
new_end_enc = ''' ENCODE(NmbEncoder *handle=self->_handle;self->_handle=nullptr;
        if(!handle){[self->_commandBuffer refuse:@"endEncoding twice"];return;}
        if(![self check:nmb_encoder_end(handle) what:"endEncoding"])return;
        if(self->_resolveCopies && !self->_resolveCopies->empty()) {
         bool anyActive=false;
         for(const auto &c:*self->_resolveCopies)if(c.active){anyActive=true;break;}
         if(anyActive) {
          NmbEncoder *blit=nmb_blit_encoder_new(self->_commandBuffer.handle);
          if(!blit){[self check:false what:"single-sample resolve"];}
          else {
           for(const auto &c:*self->_resolveCopies)
            if(c.active)
             [self check:nmb_blit_copy_texture(blit,c.source,c.sourceSlice,c.sourceLevel,c.sourceOrigin.data(),c.size.data(),
               c.destination,c.destinationSlice,c.destinationLevel,c.destinationOrigin.data()) what:"single-sample resolve"];
           [self check:nmb_encoder_end(blit) what:"single-sample resolve end"];
          }
         }
         delete self->_resolveCopies;self->_resolveCopies=nullptr;
        });'''
if old_end_enc in s:
 s = s.replace(old_end_enc, new_end_enc, 1)
old_clip = '''- (void)setDepthClipMode:(MTLDepthClipMode)mode {
 static std::atomic<bool> told{false};
 if(mode!=MTLDepthClipModeClip && !told.exchange(true))NBLOG(@"native-metal: depth clamp requested; drawn with depth clipping");
}'''
new_clip = '''static uint64_t updateSingleSampleStoreAction(__unsafe_unretained NBEncoder *enc,uint8_t slot,uint64_t action) {
 if(!singleSample() || !enc->_resolveCopies)return action;
 bool hasSlot=false;
 for(const auto &c:*enc->_resolveCopies)if(c.slot==slot){hasSlot=true;break;}
 if(!hasSlot)return action;
 const bool wantCopy=(action==MTLStoreActionMultisampleResolve || action==MTLStoreActionStoreAndMultisampleResolve || action==MTLStoreActionUnknown);
 for(auto &c:*enc->_resolveCopies)if(c.slot==slot)c.active=wantCopy;
 return wantCopy?(uint64_t)MTLStoreActionStore:action;
}
- (void)setDepthClipMode:(MTLDepthClipMode)mode {
 ENCODE([self check:nmb_render_set_depth_clip_mode(self.handle,(uint64_t)mode) what:"setDepthClipMode"]);
}
- (void)setColorStoreAction:(MTLStoreAction)action atIndex:(NSUInteger)index {
 const uint64_t rawAction=(uint64_t)action;
 const uint32_t slot=(uint32_t)index;
 ENCODE(const uint64_t runtimeAction=slot<8?updateSingleSampleStoreAction(self,(uint8_t)slot,rawAction):rawAction;
        [self check:nmb_render_set_color_store_action(self.handle,runtimeAction,slot) what:"setColorStoreAction"]);
}
- (void)setDepthStoreAction:(MTLStoreAction)action {
 const uint64_t rawAction=(uint64_t)action;
 ENCODE(const uint64_t runtimeAction=updateSingleSampleStoreAction(self,8,rawAction);
        [self check:nmb_render_set_depth_store_action(self.handle,runtimeAction) what:"setDepthStoreAction"]);
}
- (void)setStencilStoreAction:(MTLStoreAction)action {
 const uint64_t rawAction=(uint64_t)action;
 ENCODE(const uint64_t runtimeAction=updateSingleSampleStoreAction(self,9,rawAction);
        [self check:nmb_render_set_stencil_store_action(self.handle,runtimeAction) what:"setStencilStoreAction"]);
}
- (void)setColorStoreActionOptions:(MTLStoreActionOptions)options atIndex:(NSUInteger)index {(void)options;(void)index;}
- (void)setDepthStoreActionOptions:(MTLStoreActionOptions)options {(void)options;}
- (void)setStencilStoreActionOptions:(MTLStoreActionOptions)options {(void)options;}'''
if old_clip in s:
 s = s.replace(old_clip, new_clip, 1)
 print('Deferred store actions & depth clip mode wired in NBRenderEncoder')
old_rp = ''' auto attachment=[&](MTLRenderPassAttachmentDescriptor *a,NmbPassAttachment &out)->bool {
  if(!a.texture)return true;
  if(![(id)a.texture isKindOfClass:[NBTexture class]])return false;
  NBTexture *texture=(NBTexture *)a.texture;if(texture.surface)[_surfaces addObject:texture];
  [_resourceOwners addObject:texture];
  out.texture=texture.handle;out.level=a.level;out.slice=a.slice;out.depth_plane=a.depthPlane;out.load=a.loadAction;out.store=a.storeAction;
  if(a.resolveTexture) {
   if(![(id)a.resolveTexture isKindOfClass:[NBTexture class]])return false;
   NBTexture *resolve=(NBTexture *)a.resolveTexture;
   [_resourceOwners addObject:resolve];if(resolve.surface)[_surfaces addObject:resolve];
   out.resolve_texture=resolve.handle;out.resolve_level=a.resolveLevel;
   out.resolve_slice=a.resolveSlice;out.resolve_depth_plane=a.resolveDepthPlane;
  }
  return true;
 };
 for(unsigned i=0;i<8;i++) {
  MTLRenderPassColorAttachmentDescriptor *c=d.colorAttachments[i];
  if(!attachment(c,pass.colors[i])){[self refuse:@"foreign color attachment"];return nil;}
  pass.colors[i].clear[0]=c.clearColor.red;pass.colors[i].clear[1]=c.clearColor.green;pass.colors[i].clear[2]=c.clearColor.blue;pass.colors[i].clear[3]=c.clearColor.alpha;
 }
 if(!attachment(d.depthAttachment,pass.depth) || !attachment(d.stencilAttachment,pass.stencil)){[self refuse:@"foreign depth/stencil attachment"];return nil;}
 pass.depth.clear[0]=d.depthAttachment.clearDepth;pass.stencil.clear[0]=d.stencilAttachment.clearStencil;
 pass.depth.resolve_filter=d.depthAttachment.depthResolveFilter;pass.stencil.resolve_filter=d.stencilAttachment.stencilResolveFilter;
 pass.width=d.renderTargetWidth;pass.height=d.renderTargetHeight;pass.array_length=d.renderTargetArrayLength;pass.samples=d.defaultRasterSampleCount;
 if(d.visibilityResultBuffer) {
  if(![(id)d.visibilityResultBuffer isKindOfClass:[NBBuffer class]]){[self refuse:@"foreign visibility result buffer"];return nil;}
  [_resourceOwners addObject:d.visibilityResultBuffer];
  pass.visibility=[(NBBuffer *)d.visibilityResultBuffer handle];
 }
 NmbCommandBuffer *handle=_handle;
 return [self encoder:[NBRenderEncoder new] make:^{return nmb_render_encoder_new(handle,&pass);} what:@"renderCommandEncoder"];'''
new_rp = ''' std::vector<SingleSampleCopy> resolveCopies;
 auto attachment=[&](MTLRenderPassAttachmentDescriptor *a,NmbPassAttachment &out,uint8_t attachmentIndex)->bool {
  if(!a.texture)return true;
  if(![(id)a.texture isKindOfClass:[NBTexture class]])return false;
  NBTexture *texture=(NBTexture *)a.texture;if(texture.surface)[_surfaces addObject:texture];
  [_resourceOwners addObject:texture];
  out.texture=texture.handle;out.level=a.level;out.slice=a.slice;out.depth_plane=a.depthPlane;out.load=a.loadAction;out.store=a.storeAction;
  if(a.resolveTexture) {
   if(![(id)a.resolveTexture isKindOfClass:[NBTexture class]])return false;
   NBTexture *resolve=(NBTexture *)a.resolveTexture;
   [_resourceOwners addObject:resolve];if(resolve.surface)[_surfaces addObject:resolve];
   const bool resolves=a.storeAction==MTLStoreActionMultisampleResolve || a.storeAction==MTLStoreActionStoreAndMultisampleResolve;
   const bool unknown=a.storeAction==MTLStoreActionUnknown;
   if(singleSample()) {
    if(resolves || unknown) {
     if(resolves && a.loadAction!=MTLLoadActionLoad && a.storeAction==MTLStoreActionMultisampleResolve) {
      out.texture=resolve.handle;out.level=a.resolveLevel;out.slice=a.resolveSlice;out.depth_plane=a.resolveDepthPlane;
     } else {
      const uint64_t width=std::max<uint64_t>(1,texture.width>>a.level),height=std::max<uint64_t>(1,texture.height>>a.level);
      const uint64_t layers=d.renderTargetArrayLength?d.renderTargetArrayLength:1;
      for(uint64_t layer=0;layer<layers;layer++)
       resolveCopies.push_back({texture.handle,resolve.handle,a.level,a.slice+layer,a.resolveLevel,a.resolveSlice+layer,
          {0,0,a.depthPlane},{0,0,a.resolveDepthPlane},{width,height,1},attachmentIndex,true});
     }
     out.store=MTLStoreActionStore;
    }
   } else {
    out.resolve_texture=resolve.handle;out.resolve_level=a.resolveLevel;
    out.resolve_slice=a.resolveSlice;out.resolve_depth_plane=a.resolveDepthPlane;
   }
  }
  return true;
 };
 for(unsigned i=0;i<8;i++) {
  MTLRenderPassColorAttachmentDescriptor *c=d.colorAttachments[i];
  if(!attachment(c,pass.colors[i],(uint8_t)i)){[self refuse:@"foreign color attachment"];return nil;}
  pass.colors[i].clear[0]=c.clearColor.red;pass.colors[i].clear[1]=c.clearColor.green;pass.colors[i].clear[2]=c.clearColor.blue;pass.colors[i].clear[3]=c.clearColor.alpha;
 }
 if(!attachment(d.depthAttachment,pass.depth,8) || !attachment(d.stencilAttachment,pass.stencil,9)){[self refuse:@"foreign depth/stencil attachment"];return nil;}
 pass.depth.clear[0]=d.depthAttachment.clearDepth;pass.stencil.clear[0]=d.stencilAttachment.clearStencil;
 pass.depth.resolve_filter=d.depthAttachment.depthResolveFilter;pass.stencil.resolve_filter=d.stencilAttachment.stencilResolveFilter;
 pass.width=d.renderTargetWidth;pass.height=d.renderTargetHeight;pass.array_length=d.renderTargetArrayLength;pass.samples=singleSample() && d.defaultRasterSampleCount?1:d.defaultRasterSampleCount;
 if(d.visibilityResultBuffer) {
  if(![(id)d.visibilityResultBuffer isKindOfClass:[NBBuffer class]]){[self refuse:@"foreign visibility result buffer"];return nil;}
  [_resourceOwners addObject:d.visibilityResultBuffer];
  pass.visibility=[(NBBuffer *)d.visibilityResultBuffer handle];
 }
 NmbCommandBuffer *handle=_handle;
 NBRenderEncoder *encoder=[NBRenderEncoder new];
 if(!resolveCopies.empty())encoder->_resolveCopies=new std::vector<SingleSampleCopy>(std::move(resolveCopies));
 return [self encoder:encoder make:^{return nmb_render_encoder_new(handle,&pass);} what:@"renderCommandEncoder"];'''
if old_rp in s:
 s = s.replace(old_rp, new_rp, 1)
 print('singleSample() renderCommandEncoder resolve blit enabled')
old_pipe_s = 'p->depth_format=d.depthAttachmentPixelFormat;p->stencil_format=d.stencilAttachmentPixelFormat;p->samples=d.rasterSampleCount;'
new_pipe_s = 'p->depth_format=d.depthAttachmentPixelFormat;p->stencil_format=d.stencilAttachmentPixelFormat;p->samples=singleSample()?1:d.rasterSampleCount;'
if old_pipe_s in s:
 s = s.replace(old_pipe_s, new_pipe_s, 1)
 print('singleSample() renderPipeline samples clamped to 1')
# Port AdrenoMetal externFunctionNames + iOS 16 MTLLibrarySPI pipelineLibrary
# function loaders (used by VectorKit / Apple Maps and CoreImage DAG kernels).
old_lib_fn = '''- (NSArray<NSString *> *)functionNames {
 NSMutableArray *names=[NSMutableArray array];
 for(uint32_t i=0,n=nmb_library_function_count(_handle);i<n;i++) {
  char name[256];nmb_library_function_name(_handle,i,name,sizeof name);[names addObject:[NSString stringWithUTF8String:name]];
 }
 return names;
}'''
new_lib_fn = old_lib_fn + '''
- (id<MTLFunction>)newFunctionWithName:(NSString *)name constantValues:(MTLFunctionConstantValues *)values pipelineLibrary:(id)pipelineLibrary error:(NSError **)error {
 (void)pipelineLibrary;
 if(values)return [self newFunctionWithName:name constantValues:values error:error];
 id<MTLFunction> f=[self newFunctionWithName:name];
 if(!f && error)*error=nbError([NSString stringWithFormat:@"function %@: %@",name,lastError()]);
 else if(f && error)*error=nil;
 return f;
}
- (void)newFunctionWithName:(NSString *)name constantValues:(MTLFunctionConstantValues *)values pipelineLibrary:(id)pipelineLibrary completionHandler:(void (^)(id<MTLFunction>,NSError *))handler {
 NSError *error=nil;id<MTLFunction> f=[self newFunctionWithName:name constantValues:values pipelineLibrary:pipelineLibrary error:&error];
 if(handler)handler(f,error);
}
- (void)newFunctionWithDescriptor:(MTLFunctionDescriptor *)d completionHandler:(void (^)(id<MTLFunction>,NSError *))handler {
 NSError *error=nil;id<MTLFunction> f=[self newFunctionWithDescriptor:d error:&error];
 if(handler)handler(f,error);
}
- (NSArray<NSString *> *)externFunctionNames {
 NSMutableArray<NSString *> *names=[NSMutableArray array];
 const uint8_t *file=self.bytes;const size_t length=self.length;
 if(!file || length<88 || memcmp(file,"MTLB",4))return names;
 uint64_t listAt;memcpy(&listAt,file+24,8);
 if(listAt>length-4)return names;
 uint32_t count;memcpy(&count,file+listAt,4);
 size_t at=listAt+4;
 for(uint32_t i=0;i<count;i++) {
  uint32_t size;if(at>length-4)break;memcpy(&size,file+at,4);
  if(size<8 || size>length-at)break;
  const size_t end=at+size;
  std::string entry;int type=-1;
  for(size_t t=at+4;t+4<=end && memcmp(file+t,"ENDT",4);) {
   if(t+6>end)return names;
   uint16_t n;memcpy(&n,file+t+4,2);const uint8_t *v=file+t+6;
   if(n>end-(t+6))return names;
   if(!memcmp(file+t,"NAME",4))entry.assign((const char *)v,strnlen((const char *)v,n));
   else if(!memcmp(file+t,"TYPE",4) && n>=1)type=v[0];
   t+=6+n;
  }
  if(type==5 && !entry.empty())if(NSString *name=@(entry.c_str()))[names addObject:name];
  at=end;
 }
 return names;
}'''
if old_lib_fn in s and '- (NSArray<NSString *> *)externFunctionNames' not in s:
 s = s.replace(old_lib_fn, new_lib_fn, 1)
 print('NBLibrary pipelineLibrary + AdrenoMetal externFunctionNames enabled')
# Port dracen-malimetal 9145168 + de64f6e (IOSurface NonVolatile + Lock guard on
# NBTexture replaceRegion/getBytes) and AdrenoMetal PR #78 (parentRelativeLevel/Slice).
old_nbtex_impl = '@implementation NBTexture\n'
new_nbtex_impl = '''struct SurfaceCpuLockGuard {
 IOSurfaceRef surface;
 bool locked;
 explicit SurfaceCpuLockGuard(IOSurfaceRef s) : surface(s), locked(false) {
  if(surface) {
   (void)IOSurfaceSetPurgeable(surface,kIOSurfacePurgeableNonVolatile,nullptr);
   locked=(IOSurfaceLock(surface,kIOSurfaceLockAvoidSync,nullptr)==0);
  }
 }
 ~SurfaceCpuLockGuard() {
  if(locked && surface)IOSurfaceUnlock(surface,kIOSurfaceLockAvoidSync,nullptr);
 }
};
@implementation NBTexture {
 NSUInteger _parentRelativeLevel;
 NSUInteger _parentRelativeSlice;
}
'''
if old_nbtex_impl in s and 'SurfaceCpuLockGuard' not in s:
 s = s.replace(old_nbtex_impl, new_nbtex_impl, 1)
old_parent_tex = '- (id<MTLTexture>)parentTexture {return _parent;}\n'
new_parent_tex = old_parent_tex + '- (NSUInteger)parentRelativeLevel {return _parentRelativeLevel;}\n- (NSUInteger)parentRelativeSlice {return _parentRelativeSlice;}\n'
if old_parent_tex in s and 'parentRelativeLevel' not in s:
 s = s.replace(old_parent_tex, new_parent_tex, 1)
old_view_fn = '''- (id<MTLTexture>)view:(NmbTexture *)handle {
 if(!handle){NBLOG(@"native-metal: texture view refused: %@",lastError());return nil;}
 NBTexture *view=[NBTexture new];view.handle=handle;NmbTextureDescriptor descriptor;nmb_texture_describe(handle,&descriptor);view.descriptor=descriptor;
 view.parent=(id<MTLTexture>)self;view.buffer=_buffer;view.offset=_offset;view.rowBytes=_rowBytes;
 if(_surface){view.surface=(IOSurfaceRef)CFRetain(_surface);[view countUse];}
 return (id<MTLTexture>)view;
}
- (id<MTLTexture>)newTextureViewWithPixelFormat:(MTLPixelFormat)format {
 if(isPvrtc(format))format=(MTLPixelFormat)pvrtcCarrier(format);
 return [self view:nmb_texture_new_view(_handle,gNarrowXR?(MTLPixelFormat)narrowXR(format):format,0,nullptr,nullptr,true)];
}
- (id<MTLTexture>)newTextureViewWithPixelFormat:(MTLPixelFormat)format textureType:(MTLTextureType)type levels:(NSRange)levels slices:(NSRange)slices {
 const uint64_t l[2]={levels.location,levels.length},s[2]={slices.location,slices.length};
 if(isPvrtc(format))format=(MTLPixelFormat)pvrtcCarrier(format);
 return [self view:nmb_texture_new_view(_handle,gNarrowXR?(MTLPixelFormat)narrowXR(format):format,type,l,s,false)];
}'''
new_view_fn = '''- (id<MTLTexture>)view:(NmbTexture *)handle baseLevel:(NSUInteger)baseLevel baseSlice:(NSUInteger)baseSlice {
 if(!handle){NBLOG(@"native-metal: texture view refused: %@",lastError());return nil;}
 NBTexture *view=[NBTexture new];view.handle=handle;NmbTextureDescriptor descriptor;nmb_texture_describe(handle,&descriptor);view.descriptor=descriptor;
 view.parent=(id<MTLTexture>)self;view->_parentRelativeLevel=baseLevel;view->_parentRelativeSlice=baseSlice;
 view.buffer=_buffer;view.offset=_offset;view.rowBytes=_rowBytes;
 if(_surface){view.surface=(IOSurfaceRef)CFRetain(_surface);[view countUse];}
 return (id<MTLTexture>)view;
}
- (id<MTLTexture>)view:(NmbTexture *)handle {
 return [self view:handle baseLevel:0 baseSlice:0];
}
- (id<MTLTexture>)newTextureViewWithPixelFormat:(MTLPixelFormat)format {
 if(isPvrtc(format))format=(MTLPixelFormat)pvrtcCarrier(format);
 return [self view:nmb_texture_new_view(_handle,gNarrowXR?(MTLPixelFormat)narrowXR(format):format,0,nullptr,nullptr,true) baseLevel:0 baseSlice:0];
}
- (id<MTLTexture>)newTextureViewWithPixelFormat:(MTLPixelFormat)format textureType:(MTLTextureType)type levels:(NSRange)levels slices:(NSRange)slices {
 const uint64_t l[2]={levels.location,levels.length},s[2]={slices.location,slices.length};
 if(isPvrtc(format))format=(MTLPixelFormat)pvrtcCarrier(format);
 return [self view:nmb_texture_new_view(_handle,gNarrowXR?(MTLPixelFormat)narrowXR(format):format,type,l,s,false) baseLevel:levels.location baseSlice:slices.location];
}'''
if old_view_fn in s:
 s = s.replace(old_view_fn, new_view_fn, 1)
 print('AdrenoMetal PR #78 parentRelativeLevel/Slice enabled')
old_replace_guard = ''' if(_pvrtc) {   // PVRTC blocks: decoded into the RGBA8 texture (the region taken as a whole level of its size)
  [self replacePvrtcRegion:r mipmapLevel:level slice:slice withBytes:bytes length:pvrtcLevelBytes((uint32_t)r.size.width,(uint32_t)r.size.height,
   _pvrtc==160 || _pvrtc==161 || _pvrtc==164 || _pvrtc==165)];
  return;
 }
 if(!nmb_texture_replace(_handle,region,level,slice,bytes,row,image,length))NBLOG(@"native-metal: replaceRegion refused: %@",lastError());'''
new_replace_guard = ' SurfaceCpuLockGuard surfaceGuard(_surface);\n' + old_replace_guard
if old_replace_guard in s and 'SurfaceCpuLockGuard surfaceGuard(_surface);' not in s:
 s = s.replace(old_replace_guard, new_replace_guard, 1)
old_getbytes_guard = ' if(!nmb_texture_get_bytes(_handle,bytes,row,image,length,region,level,slice))NBLOG(@"native-metal: getBytes refused: %@",lastError());'
new_getbytes_guard = ' SurfaceCpuLockGuard surfaceGuard(_surface);\n' + old_getbytes_guard
if old_getbytes_guard in s and 'SurfaceCpuLockGuard surfaceGuard(_surface);\n if(!nmb_texture_get_bytes' not in s:
 s = s.replace(old_getbytes_guard, new_getbytes_guard, 1)
 print('dracen-malimetal 9145168/de64f6e IOSurface lock guard on replaceRegion/getBytes enabled')

# Port dracen-malimetal 23212f6: route iOS 16 shader compilation out-of-process to
# com.apple.MTLCompilerService via XPC so sandboxed daemons (e.g. mediaserverd)
# do not hit OS_REASON_SANDBOX SIGKILL from in-process MTLCompiler/LLVM codegen.
# Falls back to in-process MTLCompiler.framework if XPC fails (unless
# NATIVE_METAL_XPC_COMPILER=only).
old_codegen = 'static NSData *codeGenRequest(uint32_t type,const std::vector<uint8_t> &request,NSString **warnings,NSString **failure) {'
new_codegen = '''static NSData *codeGenRequestInProcess(uint32_t type,const std::vector<uint8_t> &request,NSString **warnings,NSString **failure);
static NSData *codeGenRequest(uint32_t type,const std::vector<uint8_t> &request,NSString **warnings,NSString **failure) {
 static const char *xpcMode=getenv("NATIVE_METAL_XPC_COMPILER");
 if(xpcMode && !strcmp(xpcMode,"0"))return codeGenRequestInProcess(type,request,warnings,failure);
 struct NBXpcApi {
  void *(*conn_create)(const char *,dispatch_queue_t);
  void (*conn_set_handler)(void *,void (^)(void *));
  void (*conn_resume)(void *);
  void (*conn_cancel)(void *);
  void *(*conn_send_sync)(void *,void *);
  void *(*dict_create)(const char *const *,void *const *,size_t);
  void (*dict_set_u64)(void *,const char *,uint64_t);
  void (*dict_set_data)(void *,const char *,const void *,size_t);
  void (*dict_set_str)(void *,const char *,const char *);
  uint64_t (*dict_get_u64)(void *,const char *);
  const char *(*dict_get_str)(void *,const char *);
  const void *(*dict_get_data)(void *,const char *,size_t *);
  const void *(*get_type)(void *);
  void (*release)(void *);
  const void *type_dict;
  bool ready;
 };
 static NBXpcApi xpc={};
 static unsigned char xpcUuid[16];
 static dispatch_once_t once;
 static std::mutex lock;
 static void *xpcConn=nullptr;
 static std::atomic<bool> xpcLoggedFail{false};
 dispatch_once(&once,^{
  xpc.conn_create=(void *(*)(const char *,dispatch_queue_t))dlsym(RTLD_DEFAULT,"xpc_connection_create");
  xpc.conn_set_handler=(void (*)(void *,void (^)(void *)))dlsym(RTLD_DEFAULT,"xpc_connection_set_event_handler");
  xpc.conn_resume=(void (*)(void *))dlsym(RTLD_DEFAULT,"xpc_connection_resume");
  xpc.conn_cancel=(void (*)(void *))dlsym(RTLD_DEFAULT,"xpc_connection_cancel");
  xpc.conn_send_sync=(void *(*)(void *,void *))dlsym(RTLD_DEFAULT,"xpc_connection_send_message_with_reply_sync");
  xpc.dict_create=(void *(*)(const char *const *,void *const *,size_t))dlsym(RTLD_DEFAULT,"xpc_dictionary_create");
  xpc.dict_set_u64=(void (*)(void *,const char *,uint64_t))dlsym(RTLD_DEFAULT,"xpc_dictionary_set_uint64");
  xpc.dict_set_data=(void (*)(void *,const char *,const void *,size_t))dlsym(RTLD_DEFAULT,"xpc_dictionary_set_data");
  xpc.dict_set_str=(void (*)(void *,const char *,const char *))dlsym(RTLD_DEFAULT,"xpc_dictionary_set_string");
  xpc.dict_get_u64=(uint64_t (*)(void *,const char *))dlsym(RTLD_DEFAULT,"xpc_dictionary_get_uint64");
  xpc.dict_get_str=(const char *(*)(void *,const char *))dlsym(RTLD_DEFAULT,"xpc_dictionary_get_string");
  xpc.dict_get_data=(const void *(*)(void *,const char *,size_t *))dlsym(RTLD_DEFAULT,"xpc_dictionary_get_data");
  xpc.get_type=(const void *(*)(void *))dlsym(RTLD_DEFAULT,"xpc_get_type");
  xpc.release=(void (*)(void *))dlsym(RTLD_DEFAULT,"xpc_release");
  xpc.type_dict=dlsym(RTLD_DEFAULT,"_xpc_type_dictionary");
  xpc.ready=xpc.conn_create && xpc.conn_set_handler && xpc.conn_resume && xpc.conn_cancel &&
            xpc.conn_send_sync && xpc.dict_create && xpc.dict_set_u64 && xpc.dict_set_data &&
            xpc.dict_set_str && xpc.dict_get_u64 && xpc.dict_get_str && xpc.dict_get_data &&
            xpc.get_type && xpc.release && xpc.type_dict;
  static const char kUuidSeed[]="com.apple.MTLCompilerService:ios16:0x1000a";
  unsigned char digest[CC_SHA256_DIGEST_LENGTH];
  CC_SHA256(kUuidSeed,(CC_LONG)(sizeof kUuidSeed-1),digest);
  memcpy(xpcUuid,digest,sizeof xpcUuid);
 });
 const bool xpcOnly=(xpcMode && !strcmp(xpcMode,"only"));
 if(!xpc.ready) {
  if(xpcOnly){*failure=@"MTLCompilerService XPC is not available";return nil;}
  return codeGenRequestInProcess(type,request,warnings,failure);
 }
 NSString *cached=shaderCachePath(xpcUuid,type,request);
 NSData *kept=nil;NSString *keptWarnings=nil;
 if(shaderCacheRead(cached,&kept,&keptWarnings)) {
  strlcpy(gCompilerLoaded,"xpc",sizeof gCompilerLoaded);
  gCompileCached++;
  *warnings=keptWarnings;*failure=nil;
  return kept;
 }
 const uint32_t targetHeader[3]={0x1000au,0,0};
 void *msg=xpc.dict_create(nullptr,nullptr,0);
 xpc.dict_set_u64(msg,"requestType",type);
 xpc.dict_set_data(msg,"targetData",targetHeader,sizeof targetHeader);
 xpc.dict_set_data(msg,"data",request.data(),request.size());
 xpc.dict_set_str(msg,"pluginPath","/System/Library/PrivateFrameworks/AGXCompilerCore.framework/AGXCompilerCore");
 if(const char *prog=getprogname())xpc.dict_set_str(msg,"client_name",prog);
 NSData *metallib=nil;
 NSString *warned=nil,*message=nil;
 bool xpcTransportFailed=false;
 {
  std::lock_guard<std::mutex> guard(lock);
  const uint64_t compileBegan=nowUs();
  void *reply=nullptr;
  for(int attempt=0;attempt<2;attempt++) {
   if(!xpcConn) {
    xpcConn=xpc.conn_create("com.apple.MTLCompilerService",nullptr);
    if(!xpcConn)break;
    xpc.conn_set_handler(xpcConn,^(void *event){(void)event;});
    xpc.conn_resume(xpcConn);
   }
   reply=xpc.conn_send_sync(xpcConn,msg);
   if(reply && xpc.get_type(reply)==xpc.type_dict)break;
   if(reply){xpc.release(reply);reply=nullptr;}
   xpc.conn_cancel(xpcConn);
   xpc.release(xpcConn);
   xpcConn=nullptr;
  }
  gTimeCompile.add(compileBegan);
  if(!reply) {
   xpcTransportFailed=true;
   message=@"MTLCompilerService did not answer";
  } else {
   const uint64_t status=xpc.dict_get_u64(reply,"error");
   const char *why=xpc.dict_get_str(reply,"errorMessage");
   size_t length=0;
   const void *bytes=xpc.dict_get_data(reply,"reply",&length);
   uint32_t header=0,warning=0;
   if(bytes && length>=16){memcpy(&header,(const uint8_t *)bytes+8,4);memcpy(&warning,(const uint8_t *)bytes+12,4);}
   if(status || !bytes || length<16 || (uint64_t)header+warning>length) {
    message=why && *why?@(why):[NSString stringWithFormat:@"MTLCompilerService failed (status %llu)",status];
    if(!bytes)xpcTransportFailed=true;
   } else {
    strlcpy(gCompilerLoaded,"xpc",sizeof gCompilerLoaded);
    if(warning)warned=[[NSString alloc] initWithBytes:(const uint8_t *)bytes+header length:warning encoding:NSUTF8StringEncoding];
    metallib=[NSData dataWithBytes:(const uint8_t *)bytes+header+warning length:length-header-warning];
   }
   xpc.release(reply);
  }
 }
 xpc.release(msg);
 if(!message) {
  *warnings=warned;*failure=nil;
  shaderCacheWrite(cached,metallib,warned);
  return metallib;
 }
 if(xpcTransportFailed && !xpcOnly) {
  if(!xpcLoggedFail.exchange(true))
   NBLOG(@"native-metal: MTLCompilerService XPC unavailable (%@); falling back to in-process MTLCompiler",message);
  return codeGenRequestInProcess(type,request,warnings,failure);
 }
 *warnings=warned;*failure=message;
 return nil;
}
static NSData *codeGenRequestInProcess(uint32_t type,const std::vector<uint8_t> &request,NSString **warnings,NSString **failure) {'''
if old_codegen in s and 'codeGenRequestInProcess' not in s:
 s = s.replace(old_codegen, new_codegen, 1)
 print('dracen-malimetal 23212f6 XPC MTLCompilerService compiler routing enabled')

p.write_text(s)
print('Packed 1/2/3/4-lane function constants enabled')
