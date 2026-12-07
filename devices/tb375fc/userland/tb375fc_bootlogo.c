/*
 * TB375FC: the Apple logo of the boot UI (ProgressUI's PUIProgressWindow, in backboardd) at its own aspect.
 *
 * -[PUIProgressWindow _collectDisplayInfo] (20F66, disassembled 2026-11-10) takes _displaySize from
 * MobileGestalt main-screen-width/height -- always portrait, here 1840x2944 -- and _framebufferSize from the
 * CoreAnimation display, here 2944x1840 because MiniIOMobileFramebuffer's panel is landscape. Only
 * DisplayBootRotation=90/270 swaps the first. _layoutScreen lays the logo out in _displaySize and the
 * layer is shown on the framebuffer, so a portrait layout lands on a landscape screen: the logo's aspect is
 * multiplied by (2944/1840)^2 = 2.56 (the "flat apple"). On a real iPad both are portrait and equal.
 * Here, after the original method, a _displaySize whose orientation differs from _framebufferSize's is
 * swapped, so the layout is made for the screen it is shown on. Compiled into libhakios.dylib (backboardd).
 */
#include <objc/runtime.h>
#include <mach-o/dyld.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include <stdlib.h>

struct tb_size { double width, height; };
static void (*tb_original_collect)(id, SEL);
static int tb_hooked;

static void
tb_say(const char *format, double a, double b, double c, double d)
{
	char line[200];
	int n = snprintf(line, sizeof(line), format, a, b, c, d);
	if (n > 0) write(2, line, (size_t)(n < (int)sizeof(line) ? n : (int)sizeof(line) - 1));
}

static void
tb_collect(id self, SEL selector)
{
	tb_original_collect(self, selector);
	Class cls = object_getClass(self);
	Ivar display = class_getInstanceVariable(cls, "_displaySize");
	Ivar framebuffer = class_getInstanceVariable(cls, "_framebufferSize");
	if (display == NULL || framebuffer == NULL) return;
	struct tb_size *d = (struct tb_size *)((char *)self + ivar_getOffset(display));
	struct tb_size *f = (struct tb_size *)((char *)self + ivar_getOffset(framebuffer));
	if (f->width > 0 && f->height > 0 && d->width > 0 && d->height > 0 &&
	    (d->width < d->height) != (f->width < f->height)) {
		double w = d->width;
		d->width = d->height;
		d->height = w;
		tb_say("tb375fc: boot logo: display size swapped to %.0fx%.0f for a %.0fx%.0f framebuffer\n",
		    d->width, d->height, f->width, f->height);
	} else {
		tb_say("tb375fc: boot logo: display %.0fx%.0f framebuffer %.0fx%.0f left alone\n",
		    d->width, d->height, f->width, f->height);
	}
}

static void
tb_try_hook(void)
{
	if (tb_hooked) return;
	Class cls = objc_getClass("PUIProgressWindow");
	Method method = cls ? class_getInstanceMethod(cls, sel_registerName("_collectDisplayInfo")) : NULL;
	if (method == NULL) return;
	tb_hooked = 1;
	tb_original_collect = (void (*)(id, SEL))method_setImplementation(method, (IMP)tb_collect);
	tb_say("tb375fc: boot logo: -[PUIProgressWindow _collectDisplayInfo] hooked\n", 0, 0, 0, 0);
}

static void
tb_image_added(__unused const struct mach_header *header, __unused intptr_t slide)
{
	tb_try_hook();
}

__attribute__((constructor))
static void
tb375fc_bootlogo_init(void)
{
	const char *name = getprogname();
	if (name == NULL || strcmp(name, "backboardd") != 0) return;
	char arguments[1024] = "";
	size_t size = sizeof(arguments) - 1;
	extern int sysctlbyname(const char *, void *, size_t *, void *, size_t);
	if (sysctlbyname("kern.bootargs", arguments, &size, NULL, 0) == 0 && strstr(arguments, "tblogo=0") != NULL) return;
	tb_try_hook();
	if (!tb_hooked) _dyld_register_func_for_add_image(tb_image_added);
}
