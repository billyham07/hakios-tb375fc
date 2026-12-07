/*
 * Ported from hakios-xnu-mtk-new commit 229d8934 ("SpringBoard: the card's clip held
 * through the close gesture's end"). Linked into libhakios.sb.dylib.
 *
 * When closing an app right after opening it, SpringBoard lays _SBFActualClippingView out
 * at its final bounds before BSRunLoopPerformAfterCACommit attaches the presentation
 * modifiers, briefly clipping the closing card across its middle for 2-4 frames.
 * Hold the old bounds/position via a short CABasicAnimation until the first presentation
 * modifier arrives (0.6 s max). /private/var/tmp/hakios-no-clip-hold disables it.
 */
#include <CoreGraphics/CGGeometry.h>
#include <math.h>
#include <objc/message.h>
#include <objc/runtime.h>
#include <stdbool.h>
#include <stdio.h>
#include <unistd.h>

#define SB_HOLD_SECONDS 0.6

static void (*sb_uiview_set_bounds)(id, SEL, CGRect);
static void (*sb_uiview_set_center)(id, SEL, CGPoint);
static void (*sb_uiview_set_frame)(id, SEL, CGRect);
static void (*sb_old_add_modifier)(id, SEL, id);

static bool
sb_hold_off(void)
{
	static int off = -1;
	if (off < 0)
		off = access("/private/var/tmp/hakios-no-clip-hold", F_OK) == 0;
	return off != 0;
}

static long
sb_modifier_count(id layer)
{
	id mods = ((id (*)(id, SEL))objc_msgSend)(layer, sel_registerName("presentationModifiers"));
	return mods != nil ? ((long (*)(id, SEL))objc_msgSend)(mods, sel_registerName("count")) : 0;
}

static bool
sb_animated(id layer, const char *keyPath)
{
	id key = ((id (*)(id, SEL, const char *))objc_msgSend)((id)objc_getClass("NSString"),
	    sel_registerName("stringWithUTF8String:"), keyPath);
	return ((id (*)(id, SEL, id))objc_msgSend)(layer, sel_registerName("animationForKey:"), key) != nil;
}

static void
sb_hold(id layer, const char *keyPath, const void *value, const char *type)
{
	char holdKey[48];
	snprintf(holdKey, sizeof(holdKey), "hakios.hold.%s", keyPath);
	if (sb_animated(layer, holdKey))
		return;
	id nsstr = (id)objc_getClass("NSString");
	id key = ((id (*)(id, SEL, const char *))objc_msgSend)(nsstr, sel_registerName("stringWithUTF8String:"), keyPath);
	id hk = ((id (*)(id, SEL, const char *))objc_msgSend)(nsstr, sel_registerName("stringWithUTF8String:"), holdKey);
	id v = ((id (*)(id, SEL, const void *, const char *))objc_msgSend)((id)objc_getClass("NSValue"),
	    sel_registerName("valueWithBytes:objCType:"), value, type);
	id a = ((id (*)(id, SEL, id))objc_msgSend)((id)objc_getClass("CABasicAnimation"),
	    sel_registerName("animationWithKeyPath:"), key);
	((void (*)(id, SEL, id))objc_msgSend)(a, sel_registerName("setFromValue:"), v);
	((void (*)(id, SEL, id))objc_msgSend)(a, sel_registerName("setToValue:"), v);
	((void (*)(id, SEL, double))objc_msgSend)(a, sel_registerName("setDuration:"), SB_HOLD_SECONDS);
	((void (*)(id, SEL, id, id))objc_msgSend)(layer, sel_registerName("addAnimation:forKey:"), a, hk);
}

static void
sb_clip_set_bounds(id self, SEL cmd, CGRect b)
{
	id layer = ((id (*)(id, SEL))objc_msgSend)(self, sel_registerName("layer"));
	CGRect old = ((CGRect (*)(id, SEL))objc_msgSend)(layer, sel_registerName("bounds"));
	long nm = sb_modifier_count(layer);

	sb_uiview_set_bounds(self, cmd, b);
	if (sb_hold_off() || nm != 0 || old.size.height < 100 ||
	    fabs(b.size.height - old.size.height) < old.size.height * 0.2 ||
	    sb_animated(layer, "bounds")) {
		return;
	}
	sb_hold(layer, "bounds", &old, "{CGRect={CGPoint=dd}{CGSize=dd}}");
}

static void
sb_clip_set_center(id self, SEL cmd, CGPoint c)
{
	id layer = ((id (*)(id, SEL))objc_msgSend)(self, sel_registerName("layer"));
	CGPoint old = ((CGPoint (*)(id, SEL))objc_msgSend)(layer, sel_registerName("position"));
	long nm = sb_modifier_count(layer);
	bool holding = sb_animated(layer, "hakios.hold.bounds");

	sb_uiview_set_center(self, cmd, c);
	if (sb_hold_off() || nm != 0 || !holding || sb_animated(layer, "position"))
		return;
	sb_hold(layer, "position", &old, "{CGPoint=dd}");
}

static void
sb_clip_set_frame(id self, SEL cmd, CGRect f)
{
	id layer = ((id (*)(id, SEL))objc_msgSend)(self, sel_registerName("layer"));
	CGRect old = ((CGRect (*)(id, SEL))objc_msgSend)(layer, sel_registerName("bounds"));
	CGPoint oldp = ((CGPoint (*)(id, SEL))objc_msgSend)(layer, sel_registerName("position"));
	long nm = sb_modifier_count(layer);

	sb_uiview_set_frame(self, cmd, f);
	if (sb_hold_off() || nm != 0 || old.size.height < 100 ||
	    fabs(f.size.height - old.size.height) < old.size.height * 0.2 ||
	    sb_animated(layer, "bounds")) {
		return;
	}
	sb_hold(layer, "bounds", &old, "{CGRect={CGPoint=dd}{CGSize=dd}}");
	if (!sb_animated(layer, "position"))
		sb_hold(layer, "position", &oldp, "{CGPoint=dd}");
}

static void
sb_add_modifier(id self, SEL cmd, id modifier)
{
	sb_old_add_modifier(self, cmd, modifier);
	for (int k = 0; k < 2; k++) {
		id hk = ((id (*)(id, SEL, const char *))objc_msgSend)((id)objc_getClass("NSString"),
		    sel_registerName("stringWithUTF8String:"),
		    k == 0 ? "hakios.hold.bounds" : "hakios.hold.position");
		if (((id (*)(id, SEL, id))objc_msgSend)(self, sel_registerName("animationForKey:"), hk) != nil) {
			((void (*)(id, SEL, id))objc_msgSend)(self, sel_registerName("removeAnimationForKey:"), hk);
		}
	}
}

__attribute__((constructor))
static void
tb375fc_sb_clip_hold_init(void)
{
	Class clip = objc_getClass("_SBFActualClippingView");
	Class view = objc_getClass("UIView");
	Class layer = objc_getClass("CALayer");
	Method b = class_getInstanceMethod(view, sel_registerName("setBounds:"));
	Method c = class_getInstanceMethod(view, sel_registerName("setCenter:"));
	Method fr = class_getInstanceMethod(view, sel_registerName("setFrame:"));
	Method m = class_getInstanceMethod(layer, sel_registerName("addPresentationModifier:"));

	if (clip == Nil || b == NULL || c == NULL || m == NULL) {
		fprintf(stderr, "hakios: SpringBoard: card clip hold: %s\n",
		    clip == Nil ? "no _SBFActualClippingView" : "missing method");
		return;
	}
	sb_uiview_set_bounds = (void (*)(id, SEL, CGRect))method_getImplementation(b);
	sb_uiview_set_center = (void (*)(id, SEL, CGPoint))method_getImplementation(c);
	class_addMethod(clip, sel_registerName("setBounds:"), (IMP)sb_clip_set_bounds, method_getTypeEncoding(b));
	class_addMethod(clip, sel_registerName("setCenter:"), (IMP)sb_clip_set_center, method_getTypeEncoding(c));
	if (fr != NULL) {
		sb_uiview_set_frame = (void (*)(id, SEL, CGRect))method_getImplementation(fr);
		class_addMethod(clip, sel_registerName("setFrame:"), (IMP)sb_clip_set_frame, method_getTypeEncoding(fr));
	}
	sb_old_add_modifier = (void (*)(id, SEL, id))method_getImplementation(m);
	method_setImplementation(m, (IMP)sb_add_modifier);
	fprintf(stderr, "hakios: SpringBoard: card clip hold installed (_SBFActualClippingView)\n");
}
