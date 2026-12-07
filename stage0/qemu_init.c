/*
 * QEMU-only initramfs /init (aarch64 Linux, no libc). Prints the stage0 FDT
 * property as seen by the running LOS kernel, then powers the VM off.
 */
typedef unsigned long u64;

static long sys(long n, long a, long b, long c, long d, long e)
{
	register long x8 __asm__("x8") = n;
	register long x0 __asm__("x0") = a;
	register long x1 __asm__("x1") = b;
	register long x2 __asm__("x2") = c;
	register long x3 __asm__("x3") = d;
	register long x4 __asm__("x4") = e;
	__asm__ volatile("svc #0" : "+r"(x0) : "r"(x8), "r"(x1), "r"(x2), "r"(x3), "r"(x4) : "memory");
	return x0;
}

#define AT_FDCWD -100
static void out(const char *s)
{
	long n = 0;
	while (s[n])
		n++;
	sys(64, 1, (long)s, n, 0, 0);
}

static void hex32(unsigned v)
{
	char b[10];
	for (int i = 0; i < 8; i++)
		b[i] = "0123456789abcdef"[(v >> (28 - 4 * i)) & 15];
	b[8] = ' ';
	b[9] = 0;
	out(b);
}

static unsigned char buf[4096];

static void dump(const char *path, int as_hex)
{
	long fd = sys(56, AT_FDCWD, (long)path, 0, 0, 0);
	out(path);
	if (fd < 0) {
		out(": ABSENT\n");
		return;
	}
	long n = sys(63, fd, (long)buf, sizeof(buf), 0, 0);
	sys(57, fd, 0, 0, 0, 0);
	out(": ");
	if (n < 0)
		n = 0;
	if (as_hex) {
		for (long i = 0; i + 4 <= n; i += 4)
			hex32(((unsigned)buf[i] << 24) | ((unsigned)buf[i + 1] << 16) |
			      ((unsigned)buf[i + 2] << 8) | buf[i + 3]);
		out("\n");
	} else {
		sys(64, 1, (long)buf, n, 0, 0);
	}
}

void _start(void)
{
	sys(34, AT_FDCWD, (long)"/proc", 0555, 0, 0);
	sys(40, (long)"proc", (long)"/proc", (long)"proc", 0, 0);
	/* /proc/device-tree is a symlink into sysfs. */
	sys(34, AT_FDCWD, (long)"/sys", 0555, 0, 0);
	sys(40, (long)"sysfs", (long)"/sys", (long)"sysfs", 0, 0);
	out("\nSTAGE0-QEMU-INIT begin\n");
	dump("/proc/device-tree/chosen/tb375fc,stage0", 1);
	dump("/proc/device-tree/chosen/tb375fc,ufs-ro", 1);
	dump("/proc/device-tree/chosen/tb375fc,ufs-hce", 1);
	dump("/proc/device-tree/chosen/tb375fc,ufs-link", 1);
	dump("/proc/device-tree/chosen/tb375fc,ufs-read", 1);
	dump("/proc/cmdline", 0);
	dump("/proc/iomem", 0);
	out("STAGE0-QEMU-INIT end\n");
	sys(142, 0xfee1dead, 672274793, 0x4321fedc, 0, 0); /* reboot(POWER_OFF) */
	for (;;)
		;
}
