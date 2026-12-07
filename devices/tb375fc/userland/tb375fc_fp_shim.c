// SPDX-License-Identifier: MIT
// TB375FC FileProvider HFSX->APFS volume eligibility shim for fileproviderd and
// LocalStorageFileProvider.
// On TB375FC, /private/var is HFSX (var_hfs=tbdata0) while / is APFS R/O.
// FileProviderDaemon (FPDVolumeManager) and LocalStorageFileProvider reject
// writable HFSX mounts unless statfs reports "apfs".
#include <objc/message.h>
#include <objc/objc.h>
#include <objc/runtime.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mount.h>
#include <sys/param.h>
#include <sys/sysctl.h>

static int fp_is_target(void) {
    static int match = -1;
    if (match < 0) {
        const char *p = getprogname();
        match = (p && (strcmp(p, "fileproviderd") == 0 ||
                       strcmp(p, "LocalStorageFileProvider") == 0)) ? 1 : 0;
    }
    return match;
}

static void fp_note(const char *msg) {
    sysctlbyname("kern.tbwifi_note", NULL, NULL, (void *)msg, strlen(msg) + 1);
}

static BOOL (*orig_fpdvol_isDefault)(id, SEL) = NULL;
static BOOL hook_fpdvol_isDefault(id self, SEL _cmd) {
    BOOL orig = orig_fpdvol_isDefault ? orig_fpdvol_isDefault(self, _cmd) : 0;
    if (orig) return 1;
    SEL rootSel = sel_registerName("root");
    if (rootSel && class_respondsToSelector(object_getClass(self), rootSel)) {
        id root = ((id (*)(id, SEL))objc_msgSend)(self, rootSel);
        if (root) {
            const char *s = ((const char *(*)(id, SEL))objc_msgSend)(root, sel_registerName("UTF8String"));
            if (s && strncmp(s, "/private/var", 12) == 0) {
                static int logged = 0;
                if (!logged++) fp_note("tb375fc-fp: FPDVolume isDefaultVolumeForCurrentPersona(/private/var) NO->YES");
                return 1;
            }
        }
    }
    return 0;
}

static int fp_obj_is_localstorage(id self) {
    const char *sels[] = { "identifier", "providerID", "domainIdentifier", NULL };
    for (int i = 0; sels[i]; i++) {
        SEL sel = sel_registerName(sels[i]);
        if (class_respondsToSelector(object_getClass(self), sel)) {
            id val = ((id (*)(id, SEL))objc_msgSend)(self, sel);
            if (val) {
                const char *s = ((const char *(*)(id, SEL))objc_msgSend)(val, sel_registerName("UTF8String"));
                if (s && strstr(s, "LocalStorage") != NULL) return 1;
            }
        }
    }
    return 0;
}

static BOOL (*orig_pd_isEjectable)(id, SEL) = NULL;
static BOOL hook_pd_isEjectable(id self, SEL _cmd) {
    BOOL orig = orig_pd_isEjectable ? orig_pd_isEjectable(self, _cmd) : 0;
    if (orig && fp_obj_is_localstorage(self)) {
        static int logged = 0;
        if (!logged++) fp_note("tb375fc-fp: FPProviderDomain isEjectable(LocalStorage) YES->NO");
        return 0;
    }
    return orig;
}

static void (*orig_pd_setEjectable)(id, SEL, BOOL) = NULL;
static void hook_pd_setEjectable(id self, SEL _cmd, BOOL v) {
    if (v && fp_obj_is_localstorage(self)) {
        static int logged = 0;
        if (!logged++) fp_note("tb375fc-fp: FPProviderDomain setEjectable(LocalStorage) YES->NO");
        v = 0;
    }
    if (orig_pd_setEjectable) orig_pd_setEjectable(self, _cmd, v);
}

static BOOL (*orig_dom_isEjectable)(id, SEL) = NULL;
static BOOL hook_dom_isEjectable(id self, SEL _cmd) {
    BOOL orig = orig_dom_isEjectable ? orig_dom_isEjectable(self, _cmd) : 0;
    if (orig && fp_obj_is_localstorage(self)) {
        static int logged = 0;
        if (!logged++) fp_note("tb375fc-fp: FPDDomain isEjectable(LocalStorage) YES->NO");
        return 0;
    }
    return orig;
}

__attribute__((constructor))
static void fp_install_objc_hooks(void) {
    const char *p = getprogname();
    if (!p || strcmp(p, "fileproviderd") != 0) return;
    int hooked = 0;
    Class vol = objc_getClass("FPDVolume");
    if (vol) {
        Method m = class_getInstanceMethod(vol, sel_registerName("isDefaultVolumeForCurrentPersona"));
        if (m) {
            orig_fpdvol_isDefault = (BOOL (*)(id, SEL))method_setImplementation(m, (IMP)hook_fpdvol_isDefault);
            hooked |= 1;
        }
    }
    Class pd = objc_getClass("FPProviderDomain");
    if (pd) {
        Method m1 = class_getInstanceMethod(pd, sel_registerName("isEjectable"));
        if (m1) {
            orig_pd_isEjectable = (BOOL (*)(id, SEL))method_setImplementation(m1, (IMP)hook_pd_isEjectable);
            hooked |= 2;
        }
        Method m2 = class_getInstanceMethod(pd, sel_registerName("setEjectable:"));
        if (m2) {
            orig_pd_setEjectable = (void (*)(id, SEL, BOOL))method_setImplementation(m2, (IMP)hook_pd_setEjectable);
            hooked |= 4;
        }
    }
    Class dom = objc_getClass("FPDDomain");
    if (dom) {
        Method m = class_getInstanceMethod(dom, sel_registerName("isEjectable"));
        if (m) {
            orig_dom_isEjectable = (BOOL (*)(id, SEL))method_setImplementation(m, (IMP)hook_dom_isEjectable);
            hooked |= 8;
        }
    }
    char buf[96];
    snprintf(buf, sizeof(buf), "tb375fc-fp: fileproviderd objc hooks installed mask=0x%x", hooked);
    fp_note(buf);
}

static void maybe_rewrite_statfs(struct statfs *sfs) {
    if (!sfs) return;
    if (strcmp(sfs->f_fstypename, "hfs") == 0 && (sfs->f_flags & MNT_RDONLY) == 0) {
        strlcpy(sfs->f_fstypename, "apfs", sizeof(sfs->f_fstypename));
    }
}

static int hooked_statfs(const char *path, struct statfs *buf) {
    int rc = statfs(path, buf);
    if (rc == 0 && fp_is_target()) maybe_rewrite_statfs(buf);
    return rc;
}

static int hooked_fstatfs(int fd, struct statfs *buf) {
    int rc = fstatfs(fd, buf);
    if (rc == 0 && fp_is_target()) maybe_rewrite_statfs(buf);
    return rc;
}

static int hooked_getfsstat(struct statfs *buf, int bufsize, int flags) {
    int rc = getfsstat(buf, bufsize, flags);
    if (rc > 0 && buf && fp_is_target()) {
        for (int i = 0; i < rc; i++) maybe_rewrite_statfs(&buf[i]);
    }
    return rc;
}

struct interpose_entry {
    const void *replacement;
    const void *original;
};

__attribute__((used, section("__DATA,__interpose")))
static const struct interpose_entry fp_interposes[] = {
    { (const void *)hooked_statfs, (const void *)statfs },
    { (const void *)hooked_fstatfs, (const void *)fstatfs },
    { (const void *)hooked_getfsstat, (const void *)getfsstat },
};
