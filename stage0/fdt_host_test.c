/*
 * Host-only test of stage0_record() against a real FDT blob.
 * Usage: fdt_host_test <in.dtb> <out.dtb> <page_offset_hex>
 * The blob is placed at page_offset within a page-aligned buffer to model where
 * LK put it; the edited blob is written to out.dtb. Exit status = stage0 status.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

int stage0_record(unsigned char *fdt, const unsigned char *diag);

int main(int argc, char **argv)
{
	if (argc != 4)
		return 100;
	FILE *f = fopen(argv[1], "rb");
	if (!f)
		return 101;
	static unsigned char blob[8 << 20];
	size_t n = fread(blob, 1, sizeof(blob), f);
	fclose(f);
	unsigned long off = strtoul(argv[3], NULL, 16);
	size_t cap = ((off + n + 0xfff) & ~0xfffUL) + 0x2000;
	unsigned char *buf = aligned_alloc(4096, cap);
	memset(buf, 0xa5, cap); /* poison: bytes past the page must stay untouched */
	memcpy(buf + off, blob, n);
	unsigned char diag[17 * 8];
	for (int i = 0; i < (int)sizeof(diag); i++)
		diag[i] = (unsigned char)(i + 1);
	int st = stage0_record(buf + off, diag);
	unsigned char *fdt = buf + off;
	size_t total = st ? n : (((size_t)fdt[4] << 24) | ((size_t)fdt[5] << 16) |
				  ((size_t)fdt[6] << 8) | fdt[7]);
	size_t page_end = (off + n + 0xfff) & ~0xfffUL;
	for (size_t i = page_end; i < cap; i++)
		if (buf[i] != 0xa5) {
			fprintf(stderr, "wrote past the original page at +%zu\n", i - page_end);
			return 102;
		}
	FILE *o = fopen(argv[2], "wb");
	fwrite(fdt, 1, total, o);
	fclose(o);
	printf("status=%d total_before=%zu total_after=%zu\n", st, n, total);
	fflush(stdout);
	free(buf);
	return st;
}
