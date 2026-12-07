/* File-backed external host memory must be copied, not persistently wired.
 * Adapted from Ken-u/UniXNU-evb10 patches/tools/evb10-thread-sample.c.inc,
 * evb10_range_is_file_backed (fixed reference in docs/references.md).
 * Built as osfmk/kern/tb375fc_host_memory.c for the private VM interfaces.
 * A long-lived IOMemoryDescriptor::prepare() over a vnode pager otherwise
 * holds its activity count, deadlocking ubc_destroy_named during unmount.
 * Anonymous memory and IOSurface device pagers stay on the zero-copy path.
 */
#include <mach/mach_types.h>
#include <kern/task.h>
#include <kern/kalloc.h>
#include <vm/vm_map.h>
#include <vm/vm_object.h>
#include <vm/vm_protos.h>
/* BSD headers conflict with osfmk's clock_t/dev_t. Keep these declarations
 * identical to bsd/sys/{vnode,ubc}.h without importing BSD type aliases. */
struct vnode;
extern int vnode_writecount(struct vnode *);
extern boolean_t ubc_is_mapped(const struct vnode *, boolean_t *);

/* Bits describe vnode-backed entries only: file=1, writable=2,
 * inherit-share=4, needs-copy=8, open-writer=16, mapped-writer=32,
 * shadowed=64. Inheritance is not a claim about MAP_SHARED. Writer counts
 * are observations, not a guarantee that the file stays immutable.
 * Walk the whole range, not just its first vnode entry. */
/* Atomic, conservative vnode write generations. Hash collisions only cause
 * extra refreshes; no vnode pointers or VM objects are retained here. A new
 * first writable UBC map increments a bucket count; the last UBC unmap
 * decrements it. Colliding live vnodes cannot clear each other's marks.
 * VFS callbacks never acquire the Mali lock or any VM lock. */
#define TB_FILE_BUCKETS 16384
#define TB_FILE_WATCH_MAX 16
struct tb_file_bucket { uint64_t generation; uint32_t active, mapped, watchers; };
static struct tb_file_bucket tb_file_buckets[TB_FILE_BUCKETS];
static uint64_t tb_file_maps, tb_file_unmaps;
struct tb_file_watch {
    unsigned count;
    boolean_t volatile_source;
    unsigned slot[TB_FILE_WATCH_MAX];
    uint64_t seen[TB_FILE_WATCH_MAX], pending[TB_FILE_WATCH_MAX];
};
static unsigned tb_file_slot(const void *vp)
{
    uintptr_t v = (uintptr_t)vp;
    return ((v >> 8) ^ (v >> 22)) & (TB_FILE_BUCKETS - 1);
}
extern const char *vnode_getname(struct vnode *);
extern void vnode_putname(const char *);
void tb375fc_host_write_begin(struct vnode *, uint64_t, uint64_t);
void tb375fc_host_write_end(struct vnode *);
void tb375fc_host_writable_map(struct vnode *);
void tb375fc_host_writable_unmap(struct vnode *);
void tb375fc_host_mapping_report(void);
void *tb375fc_host_watch_create(task_t, uint64_t, uint64_t, uint32_t);
void tb375fc_host_watch_free(void *);
int tb375fc_host_watch_dirty(void *);
int tb375fc_host_watch_begin(void *);
int tb375fc_host_watch_commit(void *);

void tb375fc_host_write_begin(struct vnode *vp, uint64_t offset, uint64_t size)
{
    struct tb_file_bucket *b = &tb_file_buckets[tb_file_slot(vp)];
    __atomic_fetch_add(&b->active, 1, __ATOMIC_SEQ_CST);
    uint64_t gen = __atomic_add_fetch(&b->generation, 1, __ATOMIC_SEQ_CST);
    static unsigned reports;
    if (__atomic_load_n(&b->watchers, __ATOMIC_RELAXED) &&
        __atomic_load_n(&reports, __ATOMIC_RELAXED) < 64) {
        const char *name = vnode_getname(vp);
        /* Reserve the bounded diagnostic for real UI inputs, not the test. */
        if ((!name || strncmp(name, "tb-host-file-", 13)) &&
            __atomic_fetch_add(&reports, 1, __ATOMIC_RELAXED) < 64)
            printf("tb-file: write name=%s bucket=%u gen=%llu offset=%llu bytes=%llu\n",
                name ? name : "?", tb_file_slot(vp), gen, offset, size);
        if (name) vnode_putname(name);
    }
}
void tb375fc_host_write_end(struct vnode *vp)
{
    struct tb_file_bucket *b = &tb_file_buckets[tb_file_slot(vp)];
    __atomic_fetch_add(&b->generation, 1, __ATOMIC_SEQ_CST);
    __atomic_fetch_sub(&b->active, 1, __ATOMIC_SEQ_CST);
}
void tb375fc_host_writable_map(struct vnode *vp)
{
    struct tb_file_bucket *b = &tb_file_buckets[tb_file_slot(vp)];
    __atomic_fetch_add(&b->mapped, 1, __ATOMIC_SEQ_CST);
    __atomic_fetch_add(&tb_file_maps, 1, __ATOMIC_RELAXED);
    __atomic_fetch_add(&b->generation, 1, __ATOMIC_SEQ_CST);
}
void tb375fc_host_writable_unmap(struct vnode *vp)
{
    struct tb_file_bucket *b = &tb_file_buckets[tb_file_slot(vp)];
    /* Final mmap stores must trigger one last copy after volatility clears. */
    __atomic_fetch_add(&b->generation, 1, __ATOMIC_SEQ_CST);
    __atomic_fetch_sub(&b->mapped, 1, __ATOMIC_SEQ_CST);
    __atomic_fetch_add(&tb_file_unmaps, 1, __ATOMIC_RELAXED);
}
void tb375fc_host_mapping_report(void)
{
    uint64_t maps = __atomic_load_n(&tb_file_maps, __ATOMIC_RELAXED);
    uint64_t unmaps = __atomic_load_n(&tb_file_unmaps, __ATOMIC_RELAXED);
    printf("tb-file: writable UBC maps=%llu unmaps=%llu\n", maps, unmaps);
}

/* Called only under Mali's lock, outside the VM map/object locks. */
void tb375fc_host_watch_free(void *opaque)
{
    struct tb_file_watch *w = opaque;
    if (!w) return;
    for (unsigned i = 0; i < w->count; ++i)
        __atomic_fetch_sub(&tb_file_buckets[w->slot[i]].watchers, 1, __ATOMIC_RELAXED);
    kfree_data(w, sizeof(*w));
}
int tb375fc_host_watch_dirty(void *opaque)
{
    struct tb_file_watch *w = opaque;
    if (!w || w->volatile_source) return 1;
    for (unsigned i = 0; i < w->count; ++i) {
        struct tb_file_bucket *b = &tb_file_buckets[w->slot[i]];
        if (__atomic_load_n(&b->generation, __ATOMIC_SEQ_CST) != w->seen[i] ||
            __atomic_load_n(&b->active, __ATOMIC_SEQ_CST) ||
            __atomic_load_n(&b->mapped, __ATOMIC_SEQ_CST)) return 1;
    }
    return 0;
}
int tb375fc_host_watch_begin(void *opaque)
{
    struct tb_file_watch *w = opaque;
    if (!w) return 1; /* conservative full-copy fallback */
    for (unsigned i = 0; i < w->count; ++i) {
        struct tb_file_bucket *b = &tb_file_buckets[w->slot[i]];
        w->pending[i] = __atomic_load_n(&b->generation, __ATOMIC_SEQ_CST);
        if (__atomic_load_n(&b->active, __ATOMIC_SEQ_CST)) return 0;
    }
    return 1;
}
int tb375fc_host_watch_commit(void *opaque)
{
    struct tb_file_watch *w = opaque;
    if (!w) return 1;
    for (unsigned i = 0; i < w->count; ++i) {
        struct tb_file_bucket *b = &tb_file_buckets[w->slot[i]];
        if (__atomic_load_n(&b->active, __ATOMIC_SEQ_CST) ||
            __atomic_load_n(&b->generation, __ATOMIC_SEQ_CST) != w->pending[i]) return 0;
    }
    for (unsigned i = 0; i < w->count; ++i) w->seen[i] = w->pending[i];
    return 1;
}
void *tb375fc_host_watch_create(task_t task, uint64_t ptr, uint64_t size, uint32_t flags)
{
    struct tb_file_watch *w = kalloc_data(sizeof(*w), Z_WAITOK | Z_ZERO);
    if (!w) return NULL;
    /* CPU-writable/shadow mappings may change without going through VNOP_WRITE. */
    w->volatile_source = (flags & (2u | 64u)) != 0;
    vm_map_t map = get_task_map_reference(task);
    if (map == VM_MAP_NULL) { kfree_data(w, sizeof(*w)); return NULL; }
    vm_map_offset_t addr = ptr, end = ptr + size;
    vm_map_lock_read(map);
    while (addr < end) {
        vm_map_entry_t entry;
        if (!vm_map_lookup_entry(map, addr, &entry) || entry->is_sub_map) {
            w->volatile_source = TRUE; break;
        }
        vm_object_t object = VME_OBJECT(entry);
        if (object != VM_OBJECT_NULL) vm_object_lock(object);
        while (object != VM_OBJECT_NULL) {
            vm_object_t next = object->shadow;
            struct vnode *vp = object->pager != MEMORY_OBJECT_NULL ?
                (struct vnode *)vnode_pager_lookup_vnode(object->pager) : NULL;
            if (vp) {
                unsigned slot = tb_file_slot(vp), i;
                for (i = 0; i < w->count && w->slot[i] != slot; ++i) {}
                if (i == w->count) {
                    if (i == TB_FILE_WATCH_MAX) w->volatile_source = TRUE;
                    else {
                        w->slot[w->count++] = slot;
                        __atomic_fetch_add(&tb_file_buckets[slot].watchers, 1, __ATOMIC_RELAXED);
                    }
                }
                vm_object_unlock(object); break;
            }
            if (next != VM_OBJECT_NULL) vm_object_lock(next);
            vm_object_unlock(object);
            object = next;
        }
        addr = entry->vme_end;
    }
    vm_map_unlock_read(map);
    vm_map_deallocate(map);
    if (!w->count) w->volatile_source = TRUE;
    /* seen stays zero: first submit always refreshes generations changed before
     * or during the initial copy, rather than blessing a racing initial read. */
    return w;
}

uint32_t tb375fc_host_range_info(task_t, uint64_t, uint64_t);
uint32_t
tb375fc_host_range_info(task_t task, uint64_t ptr, uint64_t size)
{
    vm_map_offset_t addr = (vm_map_offset_t)ptr;
    const vm_map_offset_t end = (vm_map_offset_t)(ptr + size);
    uint32_t info = 0;
    if (task == TASK_NULL || size == 0 || end < addr) return FALSE;
    vm_map_t map = get_task_map_reference(task);
    if (map == VM_MAP_NULL) return FALSE;
    vm_map_lock_read(map);
    while (addr < end) {
        vm_map_entry_t entry;
        if (!vm_map_lookup_entry(map, addr, &entry) || entry->is_sub_map) break;
        vm_object_t object = VME_OBJECT(entry);
        boolean_t shadowed = FALSE;
        if (object != VM_OBJECT_NULL) vm_object_lock(object);
        while (object != VM_OBJECT_NULL) {
            vm_object_t next = object->shadow;
            struct vnode *vp = object->pager != MEMORY_OBJECT_NULL ?
                (struct vnode *)vnode_pager_lookup_vnode(object->pager) : NULL;
            if (vp != NULL) {
                /* The locked VM object keeps its pager/vnode alive. Both
                 * accessors only read fields: do not acquire a vnode lock
                 * under the map/object locks or retain it beyond this call. */
                boolean_t mapped_write = FALSE;
                (void)ubc_is_mapped(vp, &mapped_write);
                info |= 1u | ((entry->protection & VM_PROT_WRITE) ? 2u : 0u) |
                    (entry->inheritance == VM_INHERIT_SHARE ? 4u : 0u) |
                    (entry->needs_copy ? 8u : 0u) |
                    (vnode_writecount(vp) > 0 ? 16u : 0u) |
                    (mapped_write ? 32u : 0u) | (shadowed ? 64u : 0u);
                vm_object_unlock(object);
                break;
            }
            if (next != VM_OBJECT_NULL) vm_object_lock(next);
            vm_object_unlock(object);
            object = next;
            shadowed = TRUE;
        }
        addr = entry->vme_end;
    }
    vm_map_unlock_read(map);
    vm_map_deallocate(map);
    return info;
}
