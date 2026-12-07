/*
 * TB375FC stage0 FDT recorder. Freestanding: no libc, byte-wise memory access
 * only (MMU is off, so memory is Device-type and unaligned word access faults).
 *
 * Fail-safe rule: any unexpected FDT layout or size => record nothing and leave
 * the FDT byte-for-byte untouched, so LOS boots exactly as without stage0.
 *
 * Growth rule: the edited blob must still end inside the 4 KiB page in which
 * the original blob ended. Those bytes are already part of a page LK used for
 * the FDT; no memory beyond it is touched.
 */
#include "stage0.h"

typedef unsigned char u8;
typedef unsigned int u32;
typedef unsigned long long u64;
typedef unsigned long uptr;

#define FDT_MAGIC 0xd00dfeedu
#define FDT_BEGIN_NODE 1u
#define FDT_END_NODE 2u
#define FDT_PROP 3u
#define FDT_NOP 4u
#define FDT_END 9u
#define FDT_MAX_BYTES (4u << 20)

enum {
	S0_OK = 0, S0_BAD_HEADER = 1, S0_BAD_LAYOUT = 2, S0_NO_CHOSEN = 3,
	S0_ALREADY = 4, S0_NO_ROOM = 5, S0_BAD_STRUCT = 6,
};

static u32 modified_extent;
int stage0_last_status;

static u32 be32(const u8 *p)
{
	return ((u32)p[0] << 24) | ((u32)p[1] << 16) | ((u32)p[2] << 8) | p[3];
}

static void put32(u8 *p, u32 v)
{
	p[0] = (u8)(v >> 24); p[1] = (u8)(v >> 16); p[2] = (u8)(v >> 8); p[3] = (u8)v;
}

static void put64(u8 *p, u64 v)
{
	put32(p, (u32)(v >> 32));
	put32(p + 4, (u32)v);
}

static u64 le64(const u8 *p)
{
	u64 v = 0;
	for (int i = 7; i >= 0; i--)
		v = (v << 8) | p[i];
	return v;
}

static u32 align4(u32 v) { return (v + 3u) & ~3u; }

static u32 cstrlen_bounded(const u8 *p, u32 max)
{
	u32 n = 0;
	while (n < max && p[n])
		n++;
	return n;
}

static int name_eq(const u8 *p, u32 max, const char *s)
{
	u32 i = 0;
	for (; s[i]; i++)
		if (i >= max || p[i] != (u8)s[i])
			return 0;
	return i < max && p[i] == 0;
}

/* Node name match ignoring an optional "@unit" suffix is not needed: /chosen has none. */

static void move_up(u8 *base, u32 from, u32 to, u32 len)
{
	/* to > from: copy backwards so overlapping ranges stay correct. */
	for (u32 i = len; i > 0; i--)
		base[to + i - 1] = base[from + i - 1];
}

/*
 * Returns the struct-block offset just after the /chosen BEGIN_NODE token and name,
 * or 0 on failure. Also rejects an existing stage0 property inside /chosen.
 */
static u32 find_chosen(const u8 *fdt, u32 off_struct, u32 size_struct,
		       const u8 *strings, u32 size_strings, const char *prop_name, int *status)
{
	u32 p = off_struct, end = off_struct + size_struct;
	int depth = 0;
	u32 chosen_body = 0;
	int in_chosen_depth = -1;

	while (p + 4 <= end) {
		u32 tok = be32(fdt + p);
		p += 4;
		if (tok == FDT_BEGIN_NODE) {
			u32 n = cstrlen_bounded(fdt + p, end - p);
			if (p + n >= end) { *status = S0_BAD_STRUCT; return 0; }
			int is_chosen = depth == 1 && name_eq(fdt + p, end - p, "chosen");
			p += align4(n + 1);
			depth++;
			if (is_chosen && !chosen_body) {
				chosen_body = p;
				in_chosen_depth = depth;
			}
		} else if (tok == FDT_END_NODE) {
			if (depth == in_chosen_depth)
				in_chosen_depth = -1;
			if (--depth < 0) { *status = S0_BAD_STRUCT; return 0; }
		} else if (tok == FDT_PROP) {
			if (p + 8 > end) { *status = S0_BAD_STRUCT; return 0; }
			u32 len = be32(fdt + p), nameoff = be32(fdt + p + 4);
			if (nameoff >= size_strings || len > end - p - 8) { *status = S0_BAD_STRUCT; return 0; }
			if (depth == in_chosen_depth &&
			    name_eq(strings + nameoff, size_strings - nameoff, prop_name)) {
				*status = S0_ALREADY; return 0;
			}
			p += 8 + align4(len);
		} else if (tok == FDT_NOP) {
			continue;
		} else if (tok == FDT_END) {
			if (depth != 0 || p != end) { *status = S0_BAD_STRUCT; return 0; }
			if (!chosen_body) { *status = S0_NO_CHOSEN; return 0; }
			return chosen_body;
		} else {
			*status = S0_BAD_STRUCT; return 0;
		}
	}
	*status = S0_BAD_STRUCT;
	return 0;
}

/*
 * MMU is off, so stage0's own accesses bypass the caches. If the previous stage
 * left dirty lines covering the FDT, (a) memory may be stale when read and
 * (b) a later write-back would overwrite stage0's edits. Clean+invalidate to
 * PoC BEFORE reading or editing; start.S cleans the edited range again after.
 */
static void cache_clean_inval(const void *p, uptr len)
{
#if defined(__aarch64__)
	u64 ctr;
	__asm__ volatile("mrs %0, ctr_el0" : "=r"(ctr));
	uptr line = 4ul << ((ctr >> 16) & 0xf);
	uptr a = (uptr)p & ~(line - 1), end = (uptr)p + len;
	for (; a < end; a += line)
		__asm__ volatile("dc civac, %0" : : "r"(a) : "memory");
	__asm__ volatile("dsb sy" : : : "memory");
#else
	(void)p; (void)len; /* host unit test: no caches to manage */
#endif
}

int stage0_record_blob(u8 *fdt, const char *prop_name, const u8 *value, u32 value_len)
{
	cache_clean_inval(fdt, 64);
	if (be32(fdt) != FDT_MAGIC)
		return S0_BAD_HEADER;
	u32 total = be32(fdt + 4), off_struct = be32(fdt + 8), off_strings = be32(fdt + 12);
	u32 off_rsv = be32(fdt + 16), version = be32(fdt + 20), last_comp = be32(fdt + 24);
	u32 size_strings = be32(fdt + 32), size_struct = be32(fdt + 36);
	if (version < 17 || last_comp > 16 || total < 40 || total > FDT_MAX_BYTES)
		return S0_BAD_HEADER;
	/* Whole blob plus the rest of its last page (the only growth area). */
	cache_clean_inval(fdt, ((((uptr)fdt + total) + 0xfffu) & ~(uptr)0xfffu) - (uptr)fdt);
	/*
	 * Accept rsvmap < struct < strings with strings as the last block. Free
	 * space after strings (inside totalsize) is allowed and is used first.
	 */
	u32 used_end = off_strings + size_strings;
	if (off_rsv < 40 || off_rsv > off_struct || (off_struct & 3) ||
	    off_struct + size_struct != off_strings || used_end < off_strings || used_end > total)
		return S0_BAD_LAYOUT;

	int status = S0_OK;
	u32 ins = find_chosen(fdt, off_struct, size_struct, fdt + off_strings, size_strings, prop_name, &status);
	if (!ins)
		return status;

	u32 name_len = 1;
	while (prop_name[name_len - 1]) name_len++;
	if (name_len > 128 || value_len > 4096) return S0_NO_ROOM;
	const u32 prop_len = 12 + align4(value_len);
	u32 new_used = used_end + prop_len + name_len;
	uptr start = (uptr)fdt;
	uptr page_end = ((start + total) + 0xfffu) & ~(uptr)0xfffu;
	if (start + new_used > page_end)
		return S0_NO_ROOM;
	u32 new_total = new_used > total ? new_used : total;

	/* Shift struct tail + strings up by prop_len, then fill the gap. */
	move_up(fdt, ins, ins + prop_len, used_end - ins);
	u8 *prop = fdt + ins;
	put32(prop, FDT_PROP);
	put32(prop + 4, value_len);
	put32(prop + 8, size_strings);
	u8 *v = prop + 12;
	for (u32 i = 0; i < value_len; i++) v[i] = value[i];
	for (u32 i = value_len; i < align4(value_len); i++)
		v[i] = 0;
	u8 *name = fdt + off_strings + prop_len + size_strings;
	for (u32 i = 0; i < name_len; i++)
		name[i] = (u8)prop_name[i];

	put32(fdt + 4, new_total);
	put32(fdt + 12, off_strings + prop_len);
	put32(fdt + 32, size_strings + name_len);
	put32(fdt + 36, size_struct + prop_len);
	modified_extent = new_total;
	return S0_OK;
}

int stage0_record(u8 *fdt, const u8 *diag)
{
    u8 value[16 + DIAG_BYTES];
    put32(value, STAGE0_PROP_MAGIC);
    put32(value + 4, STAGE0_PROP_VERSION);
    put32(value + 8, DIAG_WORDS);
    put32(value + 12, 0);
    for (u32 i = 0; i < DIAG_WORDS; i++) put64(value + 16 + i * 8, le64(diag + i * 8));
    return stage0_record_blob(fdt, STAGE0_PROP_NAME, value, sizeof(value));
}

void stage0_main(u8 *fdt, const u8 *diag)
{
	modified_extent = 0;
	stage0_last_status = fdt ? stage0_record(fdt, diag) : S0_BAD_HEADER;
}

u32 stage0_fdt_extent(const u8 *fdt)
{
	(void)fdt;
	return modified_extent;
}
