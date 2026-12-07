#!/usr/bin/env python3
"""Carry what the TB375FC plugin uses from Ken-u/MaliMetal@ed4d549's frontend onto AdrenoMetal's (73d582f):
   native_bridge_metal_set_console (problems to the kernel log), the command-buffer timeline ring
   (native_bridge_metal_timeline, boot-arg mali-timeline=1), native_bridge_metal_message_kind and
   native_bridge_metal_texture_counts.  Ken's other frontend changes (wallpaper fit, draw/format skipping,
   probes, narrowXR and sched-wait for non-render-server clients, encode priority) are not used by the
   TB375FC plugin, which serves backboardd and metal-smoke only.
   usage: port-frontend-tb375fc.py <frontend dir>"""
import sys
from pathlib import Path

d = Path(sys.argv[1])
mm, hh = d / "NativeBridgeMetalFrontend.mm", d / "NativeBridgeMetalFrontend.h"
s, h = mm.read_text(), hh.read_text()


def put(text, anchor, insert, after=True):
    assert text.count(anchor) == 1, anchor
    return text.replace(anchor, anchor + insert if after else insert + anchor)


if "typedef MTLArgumentAccess MTLBindingAccess;" not in s:
    # 0. the iPhoneOS 16.5 SDK lacks two names the upstream frontend uses (Ken-u's shim)
    s = put(s, '#include "bridge/NativeMetalObjects.h"\n', '''// TB375FC: built with the iPhoneOS 16.5 SDK (Ken-u/MaliMetal ed4d549's shim for the two names it lacks).
typedef MTLArgumentAccess MTLBindingAccess;
static const MTLLanguageVersion MTLLanguageVersion3_1 = (MTLLanguageVersion)((3 << 16) | 1);
''', after=False)

if "native_bridge_metal_timeline" not in s:
    # 1. console
    s = put(s, "static void noteProblem(NSString *what) {\n", '''// TB375FC (Ken-u/MaliMetal ed4d549): the plugin's console is the kernel log through MaliService; backboardd's stderr and NSLog reach none.
static void (*gConsole)(const char *)=nullptr;
extern "C" void native_bridge_metal_set_console(void (*console)(const char *)) {gConsole=console;}
static void forwardConsole(const char *text) {
 if(!gConsole)return;
 if(!text)text="?";
 if(!strncmp(text,"missing ",8))return;
 const size_t length=strlen(text);
 for(size_t at=0;at<length || at==0;at+=160){char line[168];strlcpy(line,text+at,sizeof line>161?161:sizeof line);gConsole(line);if(!length)break;}
}
''', after=False)
    s = put(s, "static void noteProblem(NSString *what) {\n gProblems++;\n", " forwardConsole(what.UTF8String);\n")
    # 2. timeline ring
    s = put(s, "static CommitRecord gCommitRing[32];\n", '''// TB375FC (Ken-u/MaliMetal ed4d549): mali-timeline=1, one record per completed command buffer for the plugin's timeline thread.
struct TimelineRecord {uint64_t committedUs;uint32_t ageUs,gpuUs,callbackUs;int32_t startUs;uint16_t passes,draws;uint32_t kpx;
                      uint32_t replayUs,submitUs;int32_t scheduledUs;int8_t cpuAtReplay,cpuAtSubmit;};
static constexpr size_t kTimeline=8192;
static TimelineRecord gTimeline[kTimeline];
static uint64_t gTimelineCount;   // guarded by gCommitLock
''')
    s = put(s, "  if(r.index==commandBuffer.commitIndex) {\n   r.callbackUs=took;\n", '''   {
    uint64_t gpuUs=0;int64_t gpuStartUs=-1;
    if(commandBuffer.submitted && !commandBuffer.failedLocally) {
     const double t0=nmb_command_buffer_gpu_time(commandBuffer.handle,false),t1=nmb_command_buffer_gpu_time(commandBuffer.handle,true);
     if(t1>t0 && t0>0){gpuUs=(uint64_t)((t1-t0)*1e6);gpuStartUs=(int64_t)(t0*1e6)-(int64_t)commandBuffer.committedUs;}
    }
    TimelineRecord &t=gTimeline[gTimelineCount++%kTimeline];
    t.committedUs=r.committedUs;t.ageUs=(uint32_t)std::min<uint64_t>(r.ageUs,0xffffffffu);t.gpuUs=(uint32_t)std::min<uint64_t>(gpuUs,0xffffffffu);
    t.callbackUs=(uint32_t)std::min<uint64_t>(took,0xffffffffu);t.startUs=(int32_t)std::max<int64_t>(-1,std::min<int64_t>(gpuStartUs,0x7fffffff));
    t.passes=(uint16_t)std::min<uint32_t>(r.work.passes,65535);t.draws=(uint16_t)std::min<uint32_t>(r.work.draws,65535);t.kpx=(uint32_t)(r.work.pixels>>10);
    {
     const uint64_t at=commandBuffer.tbSubmitAtUs,done=commandBuffer.tbSubmittedUs;
     t.replayUs=at>=r.committedUs?(uint32_t)std::min<uint64_t>(at-r.committedUs,0xffffffffu):0;
     t.submitUs=done>=at && at?(uint32_t)std::min<uint64_t>(done-at,0xffffffffu):0;
    }t.scheduledUs=(int32_t)std::max<int64_t>(-1,std::min<int64_t>(r.scheduledUs,0x7fffffff));
    t.cpuAtReplay=-1;t.cpuAtSubmit=-1;
   }
''')
    # 3. exported readers
    s += '''
// ---- TB375FC (Ken-u/MaliMetal ed4d549) ----
extern "C" bool native_bridge_metal_texture_counts(uint64_t out[8]) {
 return gDevice && nmb_device_texture_counts(gDevice,out);
}
extern "C" size_t native_bridge_metal_work_counts_text(char *out,size_t size) {
 if(!gDevice){if(size)*out=0;return 0;}
 return nmb_device_work_counts_text(gDevice,out,size);
}
extern "C" size_t native_bridge_metal_message_kind(size_t index,uint64_t *count,char *out,size_t size) {
 return nmb_message_kind(index,count,out,size);
}
// "t age start gpu ctc rp.dr.kpx rep.sub.sch.ca.cb" per command buffer, up to five joined by ';', in units of 100 us (rep: commit to the encoding
// thread's submit, sub: that submit's runtime commit; ca and cb are not measured on this frontend: -1).
extern "C" size_t native_bridge_metal_timeline(uint64_t *cursor,char *out,size_t size) {
 std::lock_guard<std::mutex> lock(gCommitLock);
 if(gTimelineCount>*cursor+kTimeline)*cursor=gTimelineCount-kTimeline;
 size_t at=0;
 for(unsigned n=0;n<5 && *cursor<gTimelineCount;n++) {
  const TimelineRecord &r=gTimeline[*cursor%kTimeline];
  const int w=snprintf(out+at,size-at,"%s%llu %u %d %u %u %u.%u.%u %u.%u.%d.%d.%d",n?";":"",(unsigned long long)(r.committedUs/100),r.ageUs/100,
   r.startUs<0?-1:(int)(r.startUs/100),r.gpuUs/100,r.callbackUs/100,(unsigned)r.passes,(unsigned)r.draws,r.kpx,
   r.replayUs/100,r.submitUs/100,r.scheduledUs<0?-1:r.scheduledUs/100,(int)r.cpuAtReplay,(int)r.cpuAtSubmit);
  if(w<0 || (size_t)w>=size-at)break;
  at+=(size_t)w;++*cursor;
 }
 if(size)out[at<size?at:size-1]=0;
 return at;
}
'''
    mm.write_text(s)
    print("frontend: console, timeline, message kinds, texture counts carried")

if "uint64_t tbSubmitAtUs,tbSubmittedUs" not in s:
    # 4. when the encoding thread took the commit up, and when the runtime's commit returned (the timeline's rep and sub)
    s = put(s, "@property(nonatomic) uint64_t committedUs;\n", "@property(nonatomic) uint64_t tbSubmitAtUs,tbSubmittedUs;   // TB375FC\n")
    s = put(s, " frontStage(traceNumber,self.commitIndex,3);\n", " self.tbSubmitAtUs=nowUs();\n")
    s = put(s, "   frontStage(traceNumber,self.commitIndex,7);\n", "   self.tbSubmittedUs=nowUs();\n")
    mm.write_text(s)
    print("frontend: submit times carried")

if "native_bridge_metal_timeline" not in h:
    anchor = "id native_bridge_metal_open("
    h = put(h, anchor, '''// TB375FC (Ken-u/MaliMetal ed4d549): where problems are written (160-byte lines), and the readers the plugin's status/timeline threads use.
void native_bridge_metal_set_console(void (*console)(const char *));
bool native_bridge_metal_texture_counts(uint64_t out[8]);
size_t native_bridge_metal_message_kind(size_t index, uint64_t *count, char *out, size_t size);
size_t native_bridge_metal_timeline(uint64_t *cursor, char *out, size_t size);
size_t native_bridge_metal_work_counts_text(char *out, size_t size);
''', after=False)
    hh.write_text(h)
    print("header: declarations carried")
