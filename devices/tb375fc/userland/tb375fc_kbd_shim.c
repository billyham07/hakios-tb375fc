// SPDX-License-Identifier: MIT
// TB375FC UIKeyboard right-margin layout fix for 2944x1840 (@2x = 1472x920 pt).
// Root cause: +[UIKeyboardLayoutStar keyboardSizeForInputMode:screenTraits:keyboardType:]
// (and UIKeyboard/UIKeyboardImpl orientation size helpers) cap keyboard width at 1366 pt
// (12.9" iPad Pro max), while UIKBKeyplaneView lays out all 60 keys across full 1472 pt.
// UIKeyboardAutomatic (1366 pt) is then centered inside _UIKBCompatInputView (1472 pt) at
// x = +53 pt (+106 px), shifting the 1472 pt keyplane right and clipping delete/return.
// Fix (v6): explicitly hook only the exact type-safe CGSize class methods and widen
// 1366 pt -> UIScreen.mainScreen.bounds.size.width (1472 pt).
#include <CoreGraphics/CoreGraphics.h>
#include <objc/message.h>
#include <objc/objc.h>
#include <objc/runtime.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/sysctl.h>

static int g_kbd_logs = 0;

static void kbd_note(const char *msg) {
    if (g_kbd_logs >= 32) return;
    g_kbd_logs++;
    sysctlbyname("kern.tbwifi_note", NULL, NULL, (void *)msg, strlen(msg) + 1);
}

static double screen_width_pt(void) {
    Class scrCls = objc_getClass("UIScreen");
    if (!scrCls) return 0.0;
    id mainScr = ((id (*)(id, SEL))objc_msgSend)((id)scrCls, sel_registerName("mainScreen"));
    if (!mainScr) return 0.0;
    CGRect b = ((CGRect (*)(id, SEL))objc_msgSend)(mainScr, sel_registerName("bounds"));
    return b.size.width;
}

static CGSize widen_if_1366(const char *tag, CGSize sz) {
    double sw = screen_width_pt();
    if (sw > 1400.0 && sz.width >= 1360.0 && sz.width <= 1372.0) {
        char buf[192];
        snprintf(buf, sizeof(buf), "tb375fc-kbd: %s (%.1fx%.1f)->(%.1fx%.1f)",
                 tag, sz.width, sz.height, sw, sz.height);
        kbd_note(buf);
        sz.width = sw;
    }
    return sz;
}

typedef CGSize (*SizeModeTraitsTypeIMP)(id, SEL, id, id, long);
typedef CGSize (*SizeOrientIMP)(id, SEL, long);
typedef CGSize (*SizeOrientBoolIMP)(id, SEL, long, BOOL);
typedef CGSize (*SizeOrientIdIMP)(id, SEL, long, id);

static SizeModeTraitsTypeIMP orig_star_kbSize = NULL;
static SizeOrientIMP orig_kb_defaultSize = NULL;
static SizeOrientIMP orig_kb_size = NULL;
static SizeOrientBoolIMP orig_kb_sizeIgnore = NULL;
static SizeOrientIMP orig_impl_defaultSize = NULL;
static SizeOrientIMP orig_impl_size = NULL;
static SizeOrientIdIMP orig_impl_sizeTF = NULL;
static SizeOrientIMP orig_impl_kbSize = NULL;

static CGSize hook_star_kbSize(id self, SEL _cmd, id mode, id traits, long kbType) {
    CGSize sz = orig_star_kbSize ? orig_star_kbSize(self, _cmd, mode, traits, kbType) : CGSizeZero;
    return widen_if_1366("+[UIKeyboardLayoutStar keyboardSizeForInputMode:screenTraits:keyboardType:]", sz);
}
static CGSize hook_kb_defaultSize(id self, SEL _cmd, long orient) {
    CGSize sz = orig_kb_defaultSize ? orig_kb_defaultSize(self, _cmd, orient) : CGSizeZero;
    return widen_if_1366("+[UIKeyboard defaultSizeForInterfaceOrientation:]", sz);
}
static CGSize hook_kb_size(id self, SEL _cmd, long orient) {
    CGSize sz = orig_kb_size ? orig_kb_size(self, _cmd, orient) : CGSizeZero;
    return widen_if_1366("+[UIKeyboard sizeForInterfaceOrientation:]", sz);
}
static CGSize hook_kb_sizeIgnore(id self, SEL _cmd, long orient, BOOL ignore) {
    CGSize sz = orig_kb_sizeIgnore ? orig_kb_sizeIgnore(self, _cmd, orient, ignore) : CGSizeZero;
    return widen_if_1366("+[UIKeyboard sizeForInterfaceOrientation:ignoringInputDelegate:]", sz);
}
static CGSize hook_impl_defaultSize(id self, SEL _cmd, long orient) {
    CGSize sz = orig_impl_defaultSize ? orig_impl_defaultSize(self, _cmd, orient) : CGSizeZero;
    return widen_if_1366("+[UIKeyboardImpl defaultSizeForInterfaceOrientation:]", sz);
}
static CGSize hook_impl_size(id self, SEL _cmd, long orient) {
    CGSize sz = orig_impl_size ? orig_impl_size(self, _cmd, orient) : CGSizeZero;
    return widen_if_1366("+[UIKeyboardImpl sizeForInterfaceOrientation:]", sz);
}
static CGSize hook_impl_sizeTF(id self, SEL _cmd, long orient, id tf) {
    CGSize sz = orig_impl_sizeTF ? orig_impl_sizeTF(self, _cmd, orient, tf) : CGSizeZero;
    return widen_if_1366("+[UIKeyboardImpl sizeForInterfaceOrientation:textField:]", sz);
}
static CGSize hook_impl_kbSize(id self, SEL _cmd, long orient) {
    CGSize sz = orig_impl_kbSize ? orig_impl_kbSize(self, _cmd, orient) : CGSizeZero;
    return widen_if_1366("+[UIKeyboardImpl keyboardSizeForInterfaceOrientation:]", sz);
}

static bool hook_class_method(const char *clsName, const char *selName, IMP hook, IMP *outOrig) {
    Class c = objc_getClass(clsName);
    if (!c) return false;
    Class meta = object_getClass((id)c);
    if (!meta) return false;
    SEL s = sel_registerName(selName);
    Method m = class_getClassMethod(c, s);
    if (!m) return false;
    const char *enc = method_getTypeEncoding(m);
    IMP orig = method_getImplementation(m);
    if (class_addMethod(meta, s, hook, enc)) {
        *outOrig = orig;
    } else {
        *outOrig = method_setImplementation(m, hook);
    }
    return true;
}

__attribute__((constructor))
static void kbd_install_hooks(void) {
    if (getenv("TB375FC_NO_KBD_SHIM")) return;
    int mask = 0;
    if (hook_class_method("UIKeyboardLayoutStar", "keyboardSizeForInputMode:screenTraits:keyboardType:", (IMP)hook_star_kbSize, (IMP *)&orig_star_kbSize)) mask |= 1;
    if (hook_class_method("UIKeyboard", "defaultSizeForInterfaceOrientation:", (IMP)hook_kb_defaultSize, (IMP *)&orig_kb_defaultSize)) mask |= 2;
    if (hook_class_method("UIKeyboard", "sizeForInterfaceOrientation:", (IMP)hook_kb_size, (IMP *)&orig_kb_size)) mask |= 4;
    if (hook_class_method("UIKeyboard", "sizeForInterfaceOrientation:ignoringInputDelegate:", (IMP)hook_kb_sizeIgnore, (IMP *)&orig_kb_sizeIgnore)) mask |= 8;
    if (hook_class_method("UIKeyboardImpl", "defaultSizeForInterfaceOrientation:", (IMP)hook_impl_defaultSize, (IMP *)&orig_impl_defaultSize)) mask |= 16;
    if (hook_class_method("UIKeyboardImpl", "sizeForInterfaceOrientation:", (IMP)hook_impl_size, (IMP *)&orig_impl_size)) mask |= 32;
    if (hook_class_method("UIKeyboardImpl", "sizeForInterfaceOrientation:textField:", (IMP)hook_impl_sizeTF, (IMP *)&orig_impl_sizeTF)) mask |= 64;
    if (hook_class_method("UIKeyboardImpl", "keyboardSizeForInterfaceOrientation:", (IMP)hook_impl_kbSize, (IMP *)&orig_impl_kbSize)) mask |= 128;

    char buf[160];
    snprintf(buf, sizeof(buf), "tb375fc-kbd: %s v6 installed mask=0x%x",
             getprogname() ? getprogname() : "?", mask);
    kbd_note(buf);
}
