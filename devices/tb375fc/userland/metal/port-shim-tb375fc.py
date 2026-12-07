#!/usr/bin/env python3
"""TB375FC changes to Ken-u/MaliMetal@ed4d549's darwin-drm shim (a copy; the reference stays as it is):
   - a GROUP_SUBMIT wait whose every unsignaled leaf is an earlier job of the same queue of the same group is not waited for on the
     CPU: the queue runs its jobs in order, each to its end (the kernel's wrapper: WAIT(all), cache clean, then the syncobj), so the
     GPU orders it. TB375FC_SHIM_CPU_WAITS=1 waits for every one as before.
   - counts of the waits by kind and the time the submitting thread spent blocked, written to the kernel log every 10 s
     ("shim waits ...").
   usage: port-shim-tb375fc.py <drm_darwin.c copy>"""
import sys
from pathlib import Path

p = Path(sys.argv[1])
s = p.read_text()
if "TB375FC_SHIM_CPU_WAITS" in s:
    print("shim: already")
    sys.exit(0)


def sub(old, new):
    global s
    assert s.count(old) == 1, old
    s = s.replace(old, new)


sub('''/* The wait syncs of one operation: block on the CPU until each is done. */
static int process_waits(const struct drm_panthor_obj_array *syncs)
{
   for (uint32_t i = 0; i < syncs->count; i++) {
      struct drm_panthor_sync_op op;
      ARRAY_ELEMENT(op, *syncs, i);
      if (op.flags & DRM_PANTHOR_SYNC_OP_SIGNAL)
         continue;
      const uint64_t point = (op.flags & DRM_PANTHOR_SYNC_OP_HANDLE_TYPE_MASK) == DRM_PANTHOR_SYNC_OP_HANDLE_TYPE_TIMELINE_SYNCOBJ ? op.timeline_value : 0;
      int ret = syncobj_wait(&op.handle, &point, 1, INT64_MAX, DRM_SYNCOBJ_WAIT_FLAGS_WAIT_FOR_SUBMIT | DRM_SYNCOBJ_WAIT_FLAGS_WAIT_ALL, NULL);
      if (ret < 0)
         return ret;
   }
   return 0;
}''', '''/* TB375FC: the waits of GROUP_SUBMIT by kind ([0] already signaled or nothing pending, [1] only earlier jobs of the submitting queue,
 * [2] jobs of other queues of the same group, [3] jobs of other groups, [4] not submitted yet), the ones of [1] that were left to the
 * queue's order, and the time submitting threads spent blocked in them. Logged every 10 s through MALI_LOG. */
static uint64_t g_wait_kind[5], g_wait_skipped, g_wait_blocked_ns, g_wait_blocked_max_ns, g_wait_log_at;
static int cpu_waits_only(void)
{
   static int on = -1;
   if (on < 0)
      on = getenv("TB375FC_SHIM_CPU_WAITS") != NULL;
   return on;
}
static void wait_log(void)
{
   const uint64_t now = stat_now();
   if (!g_wait_log_at) {
      g_wait_log_at = now;
      return;
   }
   if (now - g_wait_log_at < 10000000000ull)
      return;
   g_wait_log_at = now;
   struct mali_log_in in;
   memset(&in, 0, sizeof in);
   snprintf(in.text, sizeof in.text, "metal16 %s: shim waits done=%llu queue=%llu (gpu-ordered %llu) group=%llu other=%llu unsubmitted=%llu blocked=%llums max=%lluus",
            getprogname(), (unsigned long long)g_wait_kind[0], (unsigned long long)g_wait_kind[1], (unsigned long long)g_wait_skipped,
            (unsigned long long)g_wait_kind[2], (unsigned long long)g_wait_kind[3], (unsigned long long)g_wait_kind[4],
            (unsigned long long)(g_wait_blocked_ns / 1000000), (unsigned long long)(g_wait_blocked_max_ns / 1000));
   IOConnectCallStructMethod(g_conn, MALI_LOG, &in, sizeof in, NULL, NULL);
}
/* The kind of a wait of a job for (group, gen, queue) on the fence `point` of `handle` stands for, as above. Locked. */
static unsigned wait_kind(uint32_t handle, uint64_t point, uint32_t group, uint32_t gen, uint32_t queue)
{
   struct syncobj *so = syncobj_get(handle);
   struct fence f;
   if (!so || syncobj_find(so, point, &f) != 0)
      return 4;
   fence_prune(&f);
   if (!f.n)
      return 0;
   unsigned kind = 1;
   for (unsigned i = 0; i < f.n; i++) {
      if (f.l[i].group_id != group || f.l[i].gen != gen)
         return 3;
      if (f.l[i].queue != queue)
         kind = 2;
   }
   return kind;
}

/* The wait syncs of one operation: block on the CPU until each is done. TB375FC: for a job of (group, gen, queue) (queue < 0: none),
 * a wait on earlier jobs of that queue alone is left to the queue's order. */
static int process_waits_for(const struct drm_panthor_obj_array *syncs, uint32_t group, uint32_t gen, int queue)
{
   for (uint32_t i = 0; i < syncs->count; i++) {
      struct drm_panthor_sync_op op;
      ARRAY_ELEMENT(op, *syncs, i);
      if (op.flags & DRM_PANTHOR_SYNC_OP_SIGNAL)
         continue;
      const uint64_t point = (op.flags & DRM_PANTHOR_SYNC_OP_HANDLE_TYPE_MASK) == DRM_PANTHOR_SYNC_OP_HANDLE_TYPE_TIMELINE_SYNCOBJ ? op.timeline_value : 0;
      if (queue >= 0) {
         pthread_mutex_lock(&g_lock);
         const unsigned kind = wait_kind(op.handle, point, group, gen, (uint32_t)queue);
         g_wait_kind[kind]++;
         const int ordered = kind == 1 && !cpu_waits_only();
         if (ordered)
            g_wait_skipped++;
         pthread_mutex_unlock(&g_lock);
         if (ordered || kind == 0)
            continue;
      }
      const uint64_t began = stat_now();
      int ret = syncobj_wait(&op.handle, &point, 1, INT64_MAX, DRM_SYNCOBJ_WAIT_FLAGS_WAIT_FOR_SUBMIT | DRM_SYNCOBJ_WAIT_FLAGS_WAIT_ALL, NULL);
      if (queue >= 0) {
         const uint64_t took = stat_now() - began;
         __atomic_fetch_add(&g_wait_blocked_ns, took, __ATOMIC_RELAXED);
         if (took > g_wait_blocked_max_ns)
            g_wait_blocked_max_ns = took;
      }
      if (ret < 0)
         return ret;
   }
   return 0;
}
static int process_waits(const struct drm_panthor_obj_array *syncs)
{
   return process_waits_for(syncs, 0, 0, -1);
}''')

sub('''      if (qs.queue_index >= queues)
         return -EINVAL;
      int ret = process_waits(&qs.syncs);''', '''      if (qs.queue_index >= queues)
         return -EINVAL;
      wait_log();
      int ret = process_waits_for(&qs.syncs, gs->group_handle, gen, (int)qs.queue_index);''')
p.write_text(s)
print("shim: same-queue waits left to the GPU, wait counts logged")
