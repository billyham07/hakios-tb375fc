#!/usr/bin/env python3
"""Host-only TB375FC boot v4 packaging check using official AOSP tools.

Default: repack the original kernel unchanged. --kernel supplies an experimental
raw/gzip ARM64 Image. The candidate is a full 64 MiB partition image carrying a
fresh unsigned (algorithm NONE) AVB hash footer of the same type as the source
backup, so writing the whole image also replaces the stale footer at the end of
the partition. Outputs are UNSIGNED OFFLINE ARTIFACTS, not approved to boot or
flash. No adb/fastboot, vbmeta changes, device writes, or init_boot/vendor_boot edits.
"""
import argparse
import gzip
import hashlib
import json
import shutil
import struct
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
WORK = ROOT / 'work'
TOOLS = WORK / 'sources/aosp-mkbootimg'
AVB_TOOLS = WORK / 'sources/aosp-avb'
PARTITION_BYTES = 64 << 20


def digest(data):
    return hashlib.sha256(data).hexdigest()


def header(data):
    if len(data) < 4096 or data[:8] != b'ANDROID!':
        raise ValueError('Not an Android boot image')
    version = struct.unpack_from('<I', data, 40)[0]
    size = struct.unpack_from('<I', data, 20)[0]
    if version != 4 or size != 1584:
        raise ValueError('Only boot v4 with a 1584-byte header is supported')
    kernel, ramdisk, osver = struct.unpack_from('<III', data, 8)
    signature = struct.unpack_from('<I', data, 1580)[0]
    end = 4096 + ((kernel + 4095) & ~4095) + ((ramdisk + 4095) & ~4095) + signature
    if not kernel or end > len(data):
        raise ValueError('Missing kernel or truncated image sections')
    if signature:
        raise ValueError('GKI-signed boot is not supported; never retain a stale signature')
    if ramdisk:
        raise ValueError('Expected TB375FC boot with ramdisk in separate init_boot')
    return {'version': version, 'header_bytes': size, 'kernel_bytes': kernel,
            'ramdisk_bytes': ramdisk, 'os_version_patch_bits': osver,
            'cmdline': data[44:1580].split(b'\0')[0].decode(),
            'reserved_hex': data[24:40].hex(), 'signature_bytes': signature}


def validate_kernel(kernel):
    raw = gzip.decompress(kernel) if kernel[:2] == b'\x1f\x8b' else kernel
    if len(raw) < 64 or raw[56:60] != b'ARM\x64':
        raise ValueError('Kernel is not a raw/gzip ARM64 Linux Image')
    text_offset, image_size, flags = struct.unpack_from('<QQQ', raw, 8)
    if not image_size:
        raise ValueError('Image must declare a nonzero memory footprint')
    return {'compression': 'gzip' if kernel[:2] == b'\x1f\x8b' else 'raw',
            'uncompressed_bytes': len(raw), 'text_offset': hex(text_offset),
            'image_size': hex(image_size), 'flags': hex(flags), 'sha256': digest(raw)}


def unpack(image, out):
    p = subprocess.run([sys.executable, str(TOOLS / 'unpack_bootimg.py'),
                        '--boot_img', str(image), '--out', str(out),
                        '--format', 'mkbootimg', '-0'], check=True, capture_output=True)
    if not p.stdout.endswith(b'\0'):
        raise ValueError('AOSP arguments are not NUL-terminated')
    return p.stdout[:-1].decode().split('\0')


def avb_footer(path):
    """Parse an AVB hash footer with the pinned official avbtool."""
    if str(AVB_TOOLS) not in sys.path:
        sys.path.insert(0, str(AVB_TOOLS))
    import avbtool  # pylint: disable=import-outside-toplevel
    footer, vbmeta, descriptors, image_size = avbtool.Avb()._parse_image(
        avbtool.ImageHandler(str(path), read_only=True))
    if footer is None:
        raise ValueError('Image has no AVB footer')
    hashes = [d for d in descriptors if isinstance(d, avbtool.AvbHashDescriptor)]
    props = [[d.key, d.value.decode()] for d in descriptors
             if isinstance(d, avbtool.AvbPropertyDescriptor)]
    others = [d for d in descriptors
              if not isinstance(d, (avbtool.AvbHashDescriptor, avbtool.AvbPropertyDescriptor))]
    if len(hashes) != 1 or hashes[0].partition_name != 'boot' or others:
        raise ValueError('Expected exactly one boot hash descriptor plus properties')
    h = hashes[0]
    return {'image_size': image_size, 'original_image_size': footer.original_image_size,
            'vbmeta_offset': footer.vbmeta_offset, 'vbmeta_size': footer.vbmeta_size,
            'algorithm_type': vbmeta.algorithm_type, 'flags': vbmeta.flags,
            'rollback_index': vbmeta.rollback_index,
            'hash_algorithm': h.hash_algorithm, 'hashed_bytes': h.image_size,
            'salt': h.salt.hex(), 'digest': h.digest.hex(), 'properties': props}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--source', required=True, type=Path)
    parser.add_argument('--out', required=True, type=Path, help='new host directory')
    parser.add_argument('--kernel', type=Path)
    args = parser.parse_args()
    source = args.source.resolve()
    if not source.is_file() or source.stat().st_size != PARTITION_BYTES:
        raise ValueError('Source must be a regular 64 MiB TB375FC boot backup')
    original = source.read_bytes()
    before = header(original)
    if not (TOOLS / 'mkbootimg.py').is_file() or not (AVB_TOOLS / 'avbtool.py').is_file():
        raise ValueError('Pinned AOSP tools are missing')
    source_avb = avb_footer(source)
    if source_avb['algorithm_type'] != 0 or source_avb['rollback_index'] != 0:
        raise ValueError('Source footer is signed or rollback-protected; refusing an unsigned copy')
    supplied = None
    if args.kernel:
        if not args.kernel.is_file():
            raise ValueError('Replacement kernel must be a regular file')
        supplied = args.kernel.read_bytes()
        validate_kernel(supplied)
    # Refuse reuse/overwriting: original images and existing artifacts stay intact.
    out = args.out.resolve()
    out.mkdir(parents=True, exist_ok=False)
    mkargs = unpack(source, out / 'source')
    intended = supplied if supplied is not None else (out / 'source/kernel').read_bytes()
    kernel_info = validate_kernel(intended)
    kernel_file = out / 'candidate-kernel'
    kernel_file.write_bytes(intended)
    mkargs[mkargs.index('--kernel') + 1] = str(kernel_file)
    raw_image = out / 'boot-v4-payload-no-footer.img'
    subprocess.run([sys.executable, str(TOOLS / 'mkbootimg.py'), *mkargs,
                    '--output', str(raw_image)], check=True)
    raw = raw_image.read_bytes()
    # Fresh footer of the source's unsigned type. Reusing the source salt keeps the
    # unchanged-kernel run directly comparable with the source hash descriptor.
    candidate = out / 'boot-v4-UNSIGNED-OFFLINE.img'
    shutil.copyfile(raw_image, candidate)
    footer_args = [sys.executable, str(AVB_TOOLS / 'avbtool.py'), 'add_hash_footer',
                   '--image', str(candidate), '--partition_size', str(PARTITION_BYTES),
                   '--partition_name', 'boot', '--algorithm', 'NONE',
                   '--hash_algorithm', source_avb['hash_algorithm'],
                   '--salt', source_avb['salt']]
    for key, value in source_avb['properties']:
        footer_args += ['--prop', f'{key}:{value}']
    subprocess.run(footer_args, check=True)
    new = candidate.read_bytes()
    after = header(new)
    candidate_avb = avb_footer(candidate)
    unpack(candidate, out / 'verify')
    expected_digest = hashlib.new(candidate_avb['hash_algorithm'],
                                  bytes.fromhex(candidate_avb['salt']) + raw).hexdigest()
    checks = {
        'aosp_extracted_kernel_matches_intent': (out / 'verify/kernel').read_bytes() == intended,
        'ramdisk_unchanged': (out / 'verify/ramdisk').read_bytes() == (out / 'source/ramdisk').read_bytes(),
        'metadata_preserved': all(before[k] == after[k] for k in before if k != 'kernel_bytes'),
        'source_backup_unchanged': digest(source.read_bytes()) == digest(original),
        'full_partition_image': len(new) == PARTITION_BYTES,
        'payload_unchanged_by_footer': new[:len(raw)] == raw,
        'footer_covers_payload': (candidate_avb['original_image_size'] == len(raw)
                                  and candidate_avb['hashed_bytes'] == len(raw)),
        'footer_digest_matches_payload': candidate_avb['digest'] == expected_digest,
        'footer_unsigned_like_source': (candidate_avb['algorithm_type'] == 0
                                        and candidate_avb['rollback_index'] == 0),
        'footer_properties_preserved': candidate_avb['properties'] == source_avb['properties'],
    }
    result = {
        'scope': 'Offline packaging only; no target boot, flash, AVB acceptance or XNU execution verified',
        'source_sha256': digest(original), 'candidate_sha256': digest(new),
        'candidate_bytes': len(new), 'payload_bytes': len(raw),
        'partition_capacity': PARTITION_BYTES,
        'replacement_kernel': supplied is not None, 'kernel': kernel_info,
        'source_avb_footer': source_avb, 'candidate_avb_footer': candidate_avb,
        'candidate_signed': False, 'original_avb_footer_reused': False,
        'write_note': ('Only the full 64 MiB candidate replaces the stale source footer; '
                       'writing the payload-only file leaves it in place'),
        'candidate_deployment_approved': False, 'header': after,
        'checks': checks, 'passed': all(checks.values()),
    }
    (out / 'result.json').write_text(json.dumps(result, indent=2) + '\n')
    print(json.dumps(result, indent=2))
    if not result['passed']:
        raise SystemExit(1)


if __name__ == '__main__':
    main()
