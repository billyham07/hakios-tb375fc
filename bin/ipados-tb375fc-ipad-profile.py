#!/usr/bin/env python3
"""Prepare an isolated iPadOS 16.5 userland tree; never replace the iPhone source baseline.

Uses HakiOS sysimage/unpack.sh and userland/build.sh, adapting their iPhone-only filenames
from the IPSW BuildManifest. Kernel/build dependencies are reused read-only; source scripts,
extracted Apple files, identity.h and APFS images belong to the new tree.

  python3 bin/ipados-tb375fc-ipad-profile.py prepare --ipsw FILE --out work/variants/ipad-16.5
  python3 bin/ipados-tb375fc-ipad-profile.py unpack --tree work/variants/ipad-16.5
  python3 bin/ipados-tb375fc-ipad-profile.py retarget --tree work/variants/ipad-16.5
  python3 bin/ipados-tb375fc-ipad-profile.py build-compat --tree work/variants/ipad-16.5
"""
import argparse
import datetime
import hashlib
import importlib.util
import json
import os
from pathlib import Path
import plistlib
import re
import shlex
import shutil
import struct
import subprocess
import sys
import zipfile

ROOT = Path(__file__).resolve().parent.parent
BASE = ROOT / 'work/sources/hakios-xnu-kernel'


def replace(path, old, new):
    text = path.read_text()
    if text.count(old) != 1:
        raise RuntimeError(f'{path}: expected one adaptation anchor: {old[:80]!r}')
    path.write_text(text.replace(old, new))


def prepare(a):
    ipsw, source, out = a.ipsw.resolve(), a.source.resolve(), a.out.resolve()
    if out.exists():
        raise RuntimeError(f'Output already exists: {out}')
    if out.is_relative_to(source) or source.is_relative_to(out):
        raise RuntimeError('The independent output tree must not overlap the source baseline')
    if a.manifest:
        raw = a.manifest.read_bytes()
    else:
        with zipfile.ZipFile(ipsw) as z:
            raw = z.read('BuildManifest.plist')
    manifest = plistlib.loads(raw)
    if manifest.get('ProductBuildVersion') != '20F66' or a.product not in manifest.get('SupportedProductTypes', []):
        raise RuntimeError('Expected an iPadOS 16.5 / 20F66 IPSW supporting the requested product')
    identities = [i for i in manifest['BuildIdentities'] if i['Info']['DeviceClass'] == a.board]
    if not identities:
        raise RuntimeError(f'No BuildIdentity for {a.board}')
    ident = next((i for i in identities if i['Info'].get('RestoreBehavior') == 'Erase'), identities[0])
    members = {k: ident['Manifest'][k]['Info']['Path'] for k in
               ('OS', 'Cryptex1,SystemOS', 'Cryptex1,AppOS', 'DeviceTree')}
    if members['DeviceTree'] != f'Firmware/all_flash/DeviceTree.{a.board}.im4p':
        raise RuntimeError('Unexpected DeviceTree member layout')
    for key in ('OS', 'Cryptex1,SystemOS', 'Cryptex1,AppOS'):
        if not re.fullmatch(r'[A-Za-z0-9_-]+\.dmg', members[key]):
            raise RuntimeError(f'Unexpected disk image member path: {members[key]!r}')
    metadata_path = ipsw.parent / 'firmware.json'
    metadata = json.loads(metadata_path.read_text()) if metadata_path.is_file() else {}
    if metadata and (metadata.get('identifier') != a.product or metadata.get('buildid') != '20F66'):
        raise RuntimeError('firmware.json does not match the selected product/build')
    expected_size = metadata.get('filesize') or (ipsw.stat().st_size if ipsw.is_file() else None)
    if expected_size is None:
        raise RuntimeError('Need the complete IPSW or firmware.json containing its expected size')
    cache = '20F66__' + a.product
    out.mkdir(parents=True)
    for directory in ('tools', 'xnuloader'):
        shutil.copytree(source / directory, out / directory,
                        ignore=shutil.ignore_patterns('identity.h', '*.efi', '*.o', '__pycache__'), symlinks=True)
    for directory in ('sysimage', 'userland'):
        dst = out / directory
        dst.mkdir()
        for p in (source / directory).iterdir():
            if p.is_file() and (p.suffix in ('.py', '.sh', '.plist', '.entitlements') or p.name.startswith('rc.')):
                shutil.copy2(p, dst / p.name)
    for directory in ('src', 'libmini', 'var'):
        shutil.copytree(source / 'userland' / directory, out / 'userland' / directory, symlinks=True)
    shutil.copy2(source / 'xnu-env.sh', out / 'xnu-env.sh')
    (out / 'xnu-deps').symlink_to(source / 'xnu-deps', target_is_directory=True)
    # Compatibility libraries must be rebuilt at iPad cache addresses; never write through a baseline link.
    shutil.copytree(source / 'prebuilt', out / 'prebuilt', symlinks=True)
    unpack = out / 'sysimage/unpack.sh'
    for name, key in (('ROOTFS_DMG', 'OS'), ('CRYPTEX_DMG', 'Cryptex1,SystemOS'),
                      ('APP_CRYPTEX_DMG', 'Cryptex1,AppOS')):
        text = unpack.read_text()
        text, n = re.subn(r'^' + name + r'=.*$', name + '=' + shlex.quote(members[key]), text, flags=re.M)
        if n != 1:
            raise RuntimeError(f'unpack.sh: missing {name}')
        unpack.write_text(text)
    replace(unpack, 'CACHE=20F66__iPhone10,3_6', 'CACHE=' + shlex.quote(cache))
    text = unpack.read_text().replace('DeviceTree.d22ap.im4p', Path(members['DeviceTree']).name)
    text = text.replace('6165698198', str(expected_size))
    unpack.write_text(text)
    replace(unpack, '[ "$(ls $CACHE | wc -l)" -eq 43 ] || { echo "unpack.sh: the dyld shared cache is incomplete"; exit 1; }',
            'python3 ' + shlex.quote(str(Path(__file__).resolve())) + ' check-cache "$CACHE" cryptex-os.dmg')
    replace(out / 'userland/build.sh', 'CACHE=$DARWIN/20F66__iPhone10,3_6', 'CACHE=$DARWIN/' + cache)
    # The upstream selector keeps D22 audio tunings only; an iPad needs its own board's VAD/AU resources.
    audio_board = re.sub(r'ap$', '', a.board, flags=re.I).upper()
    replace(out / 'sysimage/select-system.py', 'Library/Audio/Tunings/D22/',
            'Library/Audio/Tunings/' + audio_board + '/')
    # Include offline Simplified Chinese / Pinyin linguistic assets (mix2s-ios keyboard-fix-20261205).
    replace(out / 'sysimage/select-system.py',
            "def wanted_file(path, size):\n",
            "CHINESE_INPUT_ASSETS = (\n"
            "    'System/Library/LinguisticData/Info.plist',\n"
            "    'System/Library/LinguisticData/RequiredAssets_root.bundle/',\n"
            "    'System/Library/LinguisticData/RequiredAssets_zh.bundle/',\n"
            "    'System/Library/LinguisticData/RequiredAssets_zh-Hans.bundle/',\n"
            ")\n\n\n"
            "def wanted_file(path, size):\n"
            "    if path == CHINESE_INPUT_ASSETS[0] or path.startswith(CHINESE_INPUT_ASSETS[1:]):\n"
            "        return True\n")
    # Keep native audio capabilities; absent haptics are omitted by the stage0 header generator.
    identity = out / 'xnuloader/mkidentity.py'
    product_anchor = "    product = {name_of(c): c for c in children['product'][1]}\n"
    replace(identity, product_anchor, product_anchor +
            "    if 'audio' in product:\n"
            "        emit('identity_audio', product['audio'][0], ('name', 'AAPL,phandle'))\n"
            "    else:\n        emit_empty('identity_audio')\n")
    for name in ('haptics', 'camera'):
        replace(identity, "    emit('identity_" + name + "', product['" + name + "'][0], ('name', 'AAPL,phandle'))",
                "    if '" + name + "' in product:\n"
                "        emit('identity_" + name + "', product['" + name + "'][0], ('name', 'AAPL,phandle'))\n"
                "    else:\n        emit_empty('identity_" + name + "')")
    profile = {
        'product': a.product, 'board': a.board, 'version': '16.5', 'build': '20F66',
        'ipsw': str(ipsw), 'cache_dir': cache, 'members': members,
        'firmware_sha256': metadata.get('sha256sum'), 'firmware_bytes': expected_size,
        'source': str(source), 'reference_unpack_sha256': hashlib.sha256((source / 'sysimage/unpack.sh').read_bytes()).hexdigest(),
        'identity': {'chip_id': int(ident['ApChipID'], 0), 'board_id': int(ident['ApBoardID'], 0),
                     'platform_name': 't' + format(int(ident['ApChipID'], 0), 'x'),
                     'display_scale': 2, 'regulatory_model_number': 'A1701', 'model_number': 'MPDY2'},
        'boot_args': 'fbwidth=2944 fbheight=1840',   # native 16:10, 2x = 1472x920 pt (devloop 20261108T094917Z)
    }
    (out / 'profile.json').write_text(json.dumps(profile, indent=2) + '\n')
    (out / 'sysimage/BuildManifest.plist').write_bytes(raw)
    print(json.dumps({'tree': str(out), **profile}, indent=2))


def unpack(a):
    tree = a.tree.resolve()
    profile = json.loads((tree / 'profile.json').read_text())
    ipsw = Path(profile['ipsw'])
    if profile.get('firmware_bytes') and ipsw.stat().st_size != profile['firmware_bytes']:
        raise RuntimeError('IPSW size differs from firmware metadata')
    with ipsw.open('rb') as stream:
        digest = hashlib.file_digest(stream, 'sha256').hexdigest()
    if profile.get('firmware_sha256') and digest != profile['firmware_sha256']:
        raise RuntimeError('IPSW SHA256 differs from firmware metadata')
    print('IPSW SHA256:', digest,
          '(matched firmware metadata)' if profile.get('firmware_sha256') else '(no expected hash provided)', flush=True)
    env = dict(os.environ)
    if a.keep:
        env['KEEP'] = '1'
    subprocess.run(['bash', tree / 'sysimage/unpack.sh', ipsw], cwd=tree, env=env, check=True)
    dt = tree / 'sysimage' / Path(profile['members']['DeviceTree']).name
    subprocess.run(['bash', tree / 'xnuloader/mkidentity.sh', dt], cwd=tree, check=True)
    print('Userland unpacked and independent iPad identity generated:', tree)


def check_cache(a):
    listing = subprocess.check_output(['7z', 'l', '-slt', str(a.image)], text=True)
    expected = {}
    for block in listing.split('\n\n'):
        fields = dict(line.split(' = ', 1) for line in block.splitlines() if ' = ' in line)
        name = fields.get('Path', '').rsplit('/', 1)[-1]
        if re.fullmatch(r'dyld_shared_cache_arm64(?:\.[^.]+)*', name) and '.symbols' not in name and 'Size' in fields:
            expected[name] = int(fields['Size'])
    if 'dyld_shared_cache_arm64' not in expected:
        raise RuntimeError('The selected cryptex has no arm64 shared cache')
    for name, size in expected.items():
        p = a.cache / name
        if not p.is_file() or p.stat().st_size != size:
            raise RuntimeError(f'Cache member missing or incomplete: {name}, expected {size}')
    print(f'arm64 cache: all {len(expected)} listed members have the expected sizes')


def retarget(a):
    tree = a.tree.resolve()
    profile = json.loads((tree / 'profile.json').read_text())
    if (tree / 'cache-retarget.json').exists():
        raise RuntimeError('This tree was already retargeted; do not apply the address transform twice')
    baseline = Path(profile['source'])
    if tree == baseline or tree.is_relative_to(baseline):
        raise RuntimeError('Refusing to retarget the source baseline')
    spec = importlib.util.spec_from_file_location('tb_dsc', ROOT / 'bin/tb375fc-dsc-symbolize.py')
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    old = module.Cache(str(baseline / 'sysimage/20F66__iPhone10,3_6/dyld_shared_cache_arm64'))
    new = module.Cache(str(tree / 'sysimage' / profile['cache_dir'] / 'dyld_shared_cache_arm64'))

    def images(cache):
        out = {}
        for base, name in cache.images:
            header = cache.read(base, 32)
            count, size = struct.unpack_from('<II', header, 16)
            commands = cache.read(base + 32, size)
            at, uuid, segments = 0, None, {}
            for _ in range(count):
                cmd, length = struct.unpack_from('<II', commands, at)
                if cmd == 0x1b:
                    uuid = commands[at + 8:at + 24].hex()
                if cmd == 0x19:
                    seg = commands[at + 8:at + 24].split(b'\0')[0].decode()
                    va, n = struct.unpack_from('<QQ', commands, at + 24)
                    if seg != '__LINKEDIT' and n:
                        segments[seg] = (va, n)
                at += length
            out[name] = (uuid, segments)
        return out

    before, after = images(old), images(new)
    changes = []
    outputs = {}
    for filename in ('inject.c', 'inject_sb.c', 'inject_media.c'):
        path = tree / 'userland/src' / filename
        if not path.resolve().is_relative_to(tree):
            raise RuntimeError(f'Refusing to retarget a source link outside the independent tree: {path}')
        source = path.read_text()

        def address(match):
            value = int(match.group(), 16)
            if not 0x180000000 < value < 0x280000000:
                return match.group()
            owners = [(name, seg, va, size) for name, (_, segs) in before.items()
                      for seg, (va, size) in segs.items() if va <= value < va + size]
            if not owners:
                raise RuntimeError(f'{filename}: no owning image segment for {match.group()}')
            if len(owners) != 1:
                raise RuntimeError(f'{filename}: ambiguous owning image for {match.group()}: {owners}')
            name, seg, va, _ = owners[0]
            if name not in after or before[name][0] is None or before[name][0] != after[name][0]:
                raise RuntimeError(f'{filename}: binary UUID differs for {name}; cannot translate private addresses')
            target, size = after[name][1][seg]
            if value - va >= size:
                raise RuntimeError(f'{filename}: target offset outside {name} {seg}')
            mapped = target + value - va
            changes.append({'file': filename, 'old': hex(value), 'new': hex(mapped),
                            'image': name, 'segment': seg, 'uuid': before[name][0]})
            return hex(mapped)

        outputs[path] = re.sub(r'0x[0-9a-fA-F]{9,16}', address, source)
    # Validate every mapping before modifying any source file.
    for path, text in outputs.items():
        path.write_text(text)
    (tree / 'cache-retarget.json').write_text(json.dumps(changes, indent=2) + '\n')
    print(f'Retargeted {len(changes)} private-address occurrences in independent compatibility sources; UUIDs all matched')


def build_compat(a):
    tree = a.tree.resolve()
    if not (tree / 'cache-retarget.json').is_file():
        raise RuntimeError('Retarget the independent compatibility sources before compiling')
    prebuilt = tree / 'prebuilt/userland'
    if not prebuilt.resolve().is_relative_to(tree):
        raise RuntimeError('The profile must own its prebuilt libraries, not link to the baseline')
    ldid = a.ldid.resolve()
    if not ldid.is_file():
        raise RuntimeError(f'Entitlement signer missing: {ldid}')
    obj = tree / 'userland/obj'
    obj.mkdir(exist_ok=True)
    stamp = datetime.datetime.now(datetime.timezone.utc).strftime('%Y%m%dT%H%M%SZ')
    log_path = tree / ('compat-build-' + stamp + '.log')
    prefix = ('set -eu; . ' + shlex.quote(str(ROOT / 'work/env.sh')) + '; . ' +
              shlex.quote(str(tree / 'xnu-env.sh')) + '; cd ' + shlex.quote(str(tree / 'userland')) + '; ')
    compiler = 'xnu-clang -arch arm64 -isysroot "$THEOS/sdks/iPhoneOS16.5.sdk" -O1 '
    libraries = (
        # + TB375FC boot-logo aspect fix for backboardd (PUIProgressWindow display size, 2026-11-10)
        ('libhakios.dylib', ['CoreFoundation', 'IOKit'], ['src/inject.c', str(ROOT / 'devices/tb375fc/userland/tb375fc_bootlogo.c')]),
        ('libhakios.sb.dylib', ['CoreFoundation', 'CoreGraphics', 'IOKit', 'IOSurface'], ['src/inject_sb.c']),
        ('libhakios.media.dylib', ['CoreFoundation', 'CoreMedia', 'CoreVideo', 'IOSurface'],
         ['src/inject_media.c', 'src/camera_device.c', 'src/camera_isp.c']),
        ('libhakios.app.dylib', [], ['src/inject_app.c']),
    )
    with log_path.open('x') as log:
        for name, frameworks, sources in libraries:
            args = ['-dynamiclib', '-install_name', '/redwood/lib/' + name, '-lobjc']
            for framework in frameworks:
                args += ['-framework', framework]
            args += ['-o', 'obj/' + name, *sources]
            subprocess.run(['bash', '-c', prefix + compiler + shlex.join(args)], stdout=log, stderr=subprocess.STDOUT, check=True)
            subprocess.run([ldid, '-S', obj / name], stdout=log, stderr=subprocess.STDOUT, check=True)
        for name, sources, frameworks, extra, entitlements in (
            ('battery_test', ['src/battery_test.c'], ['CoreFoundation', 'IOKit'], ['-lsqlite3'],
             tree / 'userland/src/battery_test.entitlements'),
            ('app-launch', [str(ROOT / 'devices/tb375fc/tests/app-launch.c')], ['CoreFoundation'], [],
             ROOT / 'devices/tb375fc/tests/app-launch.entitlements'),
        ):
            args = ['-o', 'obj/' + name, *sources, *extra]
            for framework in frameworks:
                args += ['-framework', framework]
            subprocess.run(['bash', '-c', prefix + compiler + shlex.join(args)], stdout=log, stderr=subprocess.STDOUT, check=True)
            subprocess.run([ldid, '-S' + str(entitlements), obj / name], stdout=log, stderr=subprocess.STDOUT, check=True)
    names = [row[0] for row in libraries] + ['battery_test', 'app-launch']
    for name in names:
        target = prebuilt / name
        if target.is_symlink():
            raise RuntimeError(f'Refusing to overwrite a prebuilt symlink: {target}')
        shutil.copy2(obj / name, target)
    recipe = tree / 'userland/build.sh'
    if 'obj/app-launch' not in recipe.read_text():
        anchor = '\t[ -f obj/battery_test ] && cp obj/battery_test root/bin/'
        replace(recipe, anchor, anchor + '\n\t[ -f obj/app-launch ] && cp obj/app-launch root/bin/')
    print('Independent iPad compatibility libraries and signed application helpers compiled; log:', log_path)


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    sub = ap.add_subparsers(dest='command', required=True)
    p = sub.add_parser('prepare')
    p.add_argument('--ipsw', type=Path, required=True)
    p.add_argument('--out', type=Path, required=True)
    p.add_argument('--source', type=Path, default=BASE)
    p.add_argument('--manifest', type=Path, help='previously fetched BuildManifest while the IPSW is downloading')
    p.add_argument('--board', choices=('j207ap',), default='j207ap')
    p.add_argument('--product', choices=('iPad7,3',), default='iPad7,3')
    p.set_defaults(func=prepare)
    p = sub.add_parser('unpack')
    p.add_argument('--tree', type=Path, required=True)
    p.add_argument('--keep', action='store_true')
    p.set_defaults(func=unpack)
    p = sub.add_parser('retarget')
    p.add_argument('--tree', type=Path, required=True)
    p.set_defaults(func=retarget)
    p = sub.add_parser('build-compat')
    p.add_argument('--tree', type=Path, required=True)
    p.add_argument('--ldid', type=Path, default=ROOT / 'work/toolchains/theos/toolchain/linux/iphone/bin/ldid')
    p.set_defaults(func=build_compat)
    p = sub.add_parser('check-cache')
    p.add_argument('cache', type=Path)
    p.add_argument('image', type=Path)
    p.set_defaults(func=check_cache)
    a = ap.parse_args()
    try:
        a.func(a)
    except (OSError, ValueError, RuntimeError, subprocess.CalledProcessError, zipfile.BadZipFile) as error:
        sys.exit(str(error))


if __name__ == '__main__':
    main()
