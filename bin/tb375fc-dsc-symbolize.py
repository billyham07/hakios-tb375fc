#!/usr/bin/env python3
"""Name addresses in the iOS 16.5 dyld shared cache (HakiOS sysimage/20F66__iPhone10,3_6).

Give unslid addresses (pc - slide, as the kernel's tb375fc-user-exc lines print both), or
--slide S and the addresses as printed. Prints the image, the offset in it, and the nearest
exported symbol at or below the address (the export trie; local symbols are not read).

    python3 bin/tb375fc-dsc-symbolize.py --slide 0x2e6c000 0x1c6361b10 0x1c6350000
"""
import argparse, glob, os, struct, sys

CACHE = 'work/sources/hakios-xnu-kernel/sysimage/20F66__iPhone10,3_6/dyld_shared_cache_arm64'


class Cache:
    def __init__(self, path):
        self.files = []          # (vmaddr, size, fileoff, fh)
        main = open(path, 'rb')
        hdr = main.read(0x200)
        if not hdr.startswith(b'dyld_v1'):
            sys.exit(f'{path}: not a dyld cache')
        self._mappings(main, hdr)
        for sub in sorted(glob.glob(path + '.[0-9]*')):
            fh = open(sub, 'rb')
            self._mappings(fh, fh.read(0x200))
        off, count = struct.unpack_from('<II', hdr, 0x1c0)
        if not count:
            off, count = struct.unpack_from('<II', hdr, 0x18)
        self.images = []
        main.seek(off)
        data = main.read(count * 32)
        for i in range(count):
            addr, _mt, _ino, path_off = struct.unpack_from('<QQQI', data, i * 32)
            main.seek(path_off)
            name = main.read(256).split(b'\0')[0].decode()
            self.images.append((addr, name))
        self.images.sort()

    def _mappings(self, fh, hdr):
        moff, mcount = struct.unpack_from('<II', hdr, 0x10)
        fh.seek(moff)
        for i in range(mcount):
            addr, size, foff, _maxp, _initp = struct.unpack('<QQQII', fh.read(32))
            self.files.append((addr, size, foff, fh))

    def read(self, addr, n):
        for a, size, foff, fh in self.files:
            if a <= addr < a + size:
                fh.seek(foff + addr - a)
                return fh.read(n)
        return None

    def image_of(self, addr):
        lo = None
        for a, name in self.images:
            if a <= addr:
                lo = (a, name)
            else:
                break
        return lo

    def exports(self, base):
        """{address: name} from the image's export trie (LC_DYLD_EXPORTS_TRIE or LC_DYLD_INFO)."""
        mh = self.read(base, 32)
        ncmds, sizeofcmds = struct.unpack_from('<II', mh, 16)
        cmds = self.read(base + 32, sizeofcmds)
        linkedit = text = None
        trie = None
        p = 0
        for _ in range(ncmds):
            cmd, size = struct.unpack_from('<II', cmds, p)
            if cmd == 0x19:  # LC_SEGMENT_64
                name = cmds[p + 8:p + 24].split(b'\0')[0]
                vmaddr, vmsize, fileoff = struct.unpack_from('<QQQ', cmds, p + 24)
                if name == b'__LINKEDIT':
                    linkedit = (vmaddr, fileoff)
                if name == b'__TEXT':
                    text = (vmaddr, fileoff)
            elif cmd == 0x80000033:  # LC_DYLD_EXPORTS_TRIE
                trie = struct.unpack_from('<II', cmds, p + 8)
            elif cmd in (0x22, 0x80000022) and trie is None:  # LC_DYLD_INFO(_ONLY)
                eo, es = struct.unpack_from('<II', cmds, p + 40)
                trie = (eo, es)
            p += size
        if not trie or not linkedit or not text:
            return {}
        # linkedit file offsets are relative to the cache file that holds __LINKEDIT
        data = self.read(linkedit[0] + trie[0] - linkedit[1], trie[1])
        out = {}

        def uleb(b, i):
            v = s = 0
            while True:
                c = b[i]; i += 1
                v |= (c & 0x7f) << s; s += 7
                if c < 0x80:
                    return v, i

        def walk(node, prefix, depth=0):
            if depth > 128:
                return
            size, i = uleb(data, node)
            if size:
                flags, j = uleb(data, i)
                if not flags & 0x8:  # not a re-export
                    off, _ = uleb(data, j)
                    out[base + off] = prefix
            i += size
            n = data[i]; i += 1
            for _ in range(n):
                e = data.index(b'\0', i)
                edge = data[i:e].decode(errors='replace'); i = e + 1
                child, i = uleb(data, i)
                walk(child, prefix + edge, depth + 1)

        if data:
            walk(0, '')
        return out


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('--cache', default=CACHE)
    ap.add_argument('--slide', default='0')
    ap.add_argument('addresses', nargs='+')
    a = ap.parse_args()
    c = Cache(a.cache)
    slide = int(a.slide, 0)
    cache_exports = {}
    for text in a.addresses:
        addr = int(text, 0) - slide
        img = c.image_of(addr)
        if not img:
            print(f'{text}: 0x{addr:x} not in the cache')
            continue
        base, name = img
        if base not in cache_exports:
            cache_exports[base] = c.exports(base)
        ex = cache_exports[base]
        best = max((k for k in ex if k <= addr), default=None)
        sym = f'{ex[best]}+0x{addr - best:x}' if best is not None else '?'
        print(f'{text}: 0x{addr:x} {os.path.basename(name)}+0x{addr - base:x} {sym}')


if __name__ == '__main__':
    main()
