#!/bin/bash
# TB375FC G4: PanVK (Mesa 26.3.0) for arm64-apple-ios16.0 with Ken-u/MaliMetal's darwin-drm shim (Panthor ioctls -> MaliClient selectors).
# Adapted from ken-malimetal/mesa-build/{prepare-mesa-src,build-mesa-host,build-mesa-ios}.sh: system LLVM/Clang 19 (Debian) instead of a
# self-built LLVM 20; iOS 16.0 target (the device runs 16.5); our mali_uapi.h (devices/tb375fc/drivers/gpu). Usage: build.sh [prep|host|ios|all]
set -x
ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/../../../.." && pwd)"
W=${TB375FC_METAL_WORK:-$ROOT/work/metal-ios}
MM=$ROOT/work/references/ken-malimetal
MALI_DIR=$ROOT/devices/tb375fc/drivers/gpu
SDK=$ROOT/work/toolchains/theos/sdks/iPhoneOS16.5.sdk
A=/usr/lib/llvm-19/bin
J=${J:-10}
cd $W || exit 1
OPTS_COMMON=(-Dvulkan-drivers=panfrost -Dgallium-drivers= -Dplatforms= -Dglx=disabled -Degl=disabled -Dgbm=disabled -Dopengl=false
  -Dgles1=disabled -Dgles2=disabled -Dtools= -Dvideo-codecs= -Dvulkan-layers= -Dxmlconfig=disabled -Dshader-cache=disabled
  -Dvalgrind=disabled -Dlibunwind=disabled -Dlmsensors=disabled -Dzstd=disabled -Dbuild-tests=false -Dbuildtype=release)

prep() {
  rm -rf src && rsync -a --exclude .git mesa-26.3.0/ src/ || return 1
  # Metal-only patches 0004/0006/0008/0011 left out for G4 (they do not apply cleanly on 26.3.0; needed later for the Metal plugin)
  for p in 0001 0002 0003 0005 0007 0009 0012; do   # 0010: already in 26.3.0
    f=$(ls $MM/mesa-patches/${p}-*.patch); patch -p1 --forward -d src < $f > patch-$p.log 2>&1; echo "patch $p rc=$?"
  done
  python3 - <<'EOF'
p='src/src/panfrost/vulkan/panvk_physical_device.c'
s=open(p).read()
a='   const char *path = drm_device->nodes[DRM_NODE_RENDER];\n   int fd = open(path, O_RDWR | O_CLOEXEC);\n'
b=('   const char *path = drm_device->nodes[DRM_NODE_RENDER];\n#ifdef __APPLE__\n'
   '   /* No device node on Darwin: the libdrm shim hands out an fd bound to the Mali IOKit user client (0001, rebased on 26.3.0). */\n'
   '   int fd = drm_darwin_open_render();\n#else\n   int fd = open(path, O_RDWR | O_CLOEXEC);\n#endif\n')
assert s.count(a) == 1, 'create_kmod_dev anchor'
open(p, 'w').write(s.replace(a, b)); print('0001 hunk 1 rebased by hand')
EOF
  python3 $W/darwin-kmod.py src || return 1
  patch --batch --forward -p1 -d src < "$ROOT/devices/tb375fc/patches/m4-panvk-tiler-oom-fbd.patch" || return 1
  find src -name '*.rej' | while read r; do echo "REJECT $r"; done
  echo PREP-DONE
}

host() {
  export PATH=$W/venv/bin:$PATH CC=gcc CXX=g++ LLVM_CONFIG=$A/llvm-config
  unset CLANG_BIN CCC_OVERRIDE_OPTIONS
  if [ ! -f build/mesa-host/build.ninja ]; then
    meson setup build/mesa-host src --prefix=$W/prefix/mesa-host --wrap-mode=nodownload "${OPTS_COMMON[@]}" \
      -Dllvm=enabled -Dshared-llvm=enabled -Dmesa-clc=enabled -Dinstall-mesa-clc=true -Dprecomp-compiler=enabled -Dinstall-precomp-compiler=true || return 1
  fi
  ninja -C build/mesa-host -j$J install || return 1
  echo MESA-HOST-DONE
}

ios() {
  export PATH=$W/prefix/mesa-host/bin:$W/venv/bin:$PATH
  unset PKG_CONFIG_PATH PKG_CONFIG_LIBDIR LLVM_CONFIG CLANG_BIN CC CXX CCC_OVERRIDE_OPTIONS
  # Ensure PanVK tiler OOM FBD preservation (upstream Mesa c1584b1 + 141f953) is present even on incremental ios builds.
  if ! grep -q 'ir_final_fbds' "$W/src/src/panfrost/vulkan/csf/panvk_vX_gpu_queue.c"; then
    patch --batch --forward -p1 -d "$W/src" < "$ROOT/devices/tb375fc/patches/m4-panvk-tiler-oom-fbd.patch" || return 1
  fi
  SHIM=$MM/darwin-drm; SHIMOUT=$W/build/darwin-drm
  mkdir -p $SHIMOUT/pkgconfig $SHIMOUT/src
  # Preserve the fixed upstream checkout; batch metadata is a local adaptation.
  cp "$SHIM/drm_darwin.c" "$SHIMOUT/src/drm_darwin.c" || return 1
  patch --batch --fuzz=0 -p1 -d "$SHIMOUT/src" < "$ROOT/devices/tb375fc/patches/m4-drm-submit-batch.patch" || return 1
  patch --batch --fuzz=0 -p1 -d "$SHIMOUT/src" < "$ROOT/devices/tb375fc/patches/m4-drm-mmap-refcount.patch" || return 1
  # (port-shim-tb375fc.py, wait counts and same-queue waits left to the GPU, is not applied: every wait was already signaled
  #  when the submit came, m2v555-20261114/shim1)
  $A/clang -target arm64-apple-ios16.0 -isysroot $SDK -O2 -Wall -Wextra -fPIC -I$SHIM/include -I$W/src/include -I$MALI_DIR \
    -c $SHIMOUT/src/drm_darwin.c -o $SHIMOUT/drm_darwin.o || return 1
  rm -f $SHIMOUT/libdrm_darwin.a && $A/llvm-ar rcs $SHIMOUT/libdrm_darwin.a $SHIMOUT/drm_darwin.o
  sed -e "s|@PREFIX@|$SHIM|" -e "s|@LIBDIR@|$SHIMOUT|" $SHIM/pkgconfig/libdrm.pc.in > $SHIMOUT/pkgconfig/libdrm.pc
  FLAGS="'-target', 'arm64-apple-ios16.0', '-isysroot', '$SDK', '-I$SHIM/include', '-I$W/compat-include', '-UHAVE___BUILTIN_ADD_OVERFLOW_P', '-UHAVE___BUILTIN_SUB_OVERFLOW_P'"
  LFLAGS="$FLAGS, '-fuse-ld=lld', '-B$A', '-Wl,-adhoc_codesign', '-Wl,-S', '-Wl,-x', '-Wl,-map,$W/panvk.map'"
  cat > build/mesa-ios.cross <<EOF
[binaries]
c = ['$A/clang']
cpp = ['$A/clang', '--driver-mode=g++']
objc = ['$A/clang']
ar = '$A/llvm-ar'
ranlib = '$A/llvm-ranlib'
strip = '$A/llvm-strip'
pkg-config = '/usr/bin/pkg-config'
[host_machine]
system = 'darwin'
subsystem = 'ios'
cpu_family = 'aarch64'
cpu = 'arm64'
endian = 'little'
[properties]
needs_exe_wrapper = true
pkg_config_libdir = ['$SHIMOUT/pkgconfig']
[built-in options]
c_args = [$FLAGS]
cpp_args = [$FLAGS, '-stdlib=libc++']
objc_args = [$FLAGS]
c_link_args = [$LFLAGS]
cpp_link_args = [$LFLAGS, '-stdlib=libc++']
objc_link_args = [$LFLAGS]
EOF
  if [ ! -f build/mesa-ios/build.ninja ]; then
    meson setup build/mesa-ios src --cross-file build/mesa-ios.cross --wrap-mode=nodownload "${OPTS_COMMON[@]}" \
      -Dllvm=disabled -Dmesa-clc=system -Dprecomp-compiler=system -Dshared-glapi=disabled -Dexpat=disabled -Db_ndebug=true || return 1
  fi
  export CCC_OVERRIDE_OPTIONS='# +-Wl,-undefined,dynamic_lookup'
  ninja -C build/mesa-ios -j$J -k 0 src/panfrost/vulkan/libvulkan_panfrost.dylib; rc=$?
  [ $rc = 0 ] && { python3 $MM/mesa-build/fix-weak-imports.py build/mesa-ios/src/panfrost/vulkan/libvulkan_panfrost.dylib || rc=1; }
  echo MESA-IOS-EXIT=$rc
  return $rc
}

case "${1:-all}" in
  prep) prep ;; host) host ;; ios) ios ;;
  all) prep && host && ios ;;
esac
