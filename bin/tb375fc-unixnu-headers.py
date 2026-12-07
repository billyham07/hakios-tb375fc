#!/usr/bin/env python3
"""Pre-populate the omitted DriverKit/TrustCache headers that UniXNU's prepare-xnu-source.py
downloads file by file from raw.githubusercontent.com (unreliable from wo4: TLS timeouts and
resets). Same files from a git fetch of the same Apple tags; each blob hash is checked against
the API listing the script already cached. prepare-xnu-source.py skips files that exist.

  python3 bin/tb375fc-unixnu-headers.py TREE   (TREE = out/<device>/<os>/<config>/tree)
"""
import hashlib, json, subprocess, sys
from pathlib import Path

REPO = Path(__file__).resolve().parent.parent / 'work/uefi/apple-xnu.git'
tree = Path(sys.argv[1])
JOBS = [
    ('xnu-10063.121.3', 'xnu-driverkit-10063.121.3.json', 'iokit/DriverKit', 'iokit/DriverKit', ''),
    ('xnu-10063.121.3', 'xnu-driverkit-crypto-10063.121.3.json', 'iokit/DriverKit/crypto', 'iokit/DriverKit', 'crypto/'),
    ('xnu-8796.101.5', 'xnu-trustcache-8796.101.5.json', 'EXTERNAL_HEADERS/TrustCache', 'EXTERNAL_HEADERS/TrustCache', ''),
]
if not REPO.is_dir():
    subprocess.run(['git', 'init', '-q', '--bare', str(REPO)], check=True)
count = 0
for tag, listing, src, dst, rel in JOBS:
    have = subprocess.run(['git', '-C', str(REPO), 'rev-parse', '-q', '--verify', f'refs/tags/{tag}'],
                          capture_output=True).returncode == 0
    if not have:
        subprocess.run(['git', '-C', str(REPO), 'fetch', '-q', '--depth', '1',
                        'https://github.com/apple-oss-distributions/xnu.git',
                        f'refs/tags/{tag}:refs/tags/{tag}'], check=True)
    path = tree / '.cache/sources' / listing
    if not path.exists():
        sys.exit(f'{path}: listing missing (run the kernel step once so the script caches it)')
    for entry in json.loads(path.read_text()):
        if entry['type'] != 'file' or not entry['name'].endswith('.h'):
            continue
        target = tree / '.cache/xnu-work' / dst / (rel + entry['name'])
        if target.exists():
            continue
        data = subprocess.run(['git', '-C', str(REPO), 'show', f'{tag}:{src}/{entry["name"]}'],
                              capture_output=True, check=True).stdout
        digest = hashlib.sha1(b'blob ' + str(len(data)).encode() + b'\0' + data).hexdigest()
        if digest != entry['sha']:
            sys.exit(f'blob hash mismatch: {entry["name"]}')
        target.parent.mkdir(parents=True, exist_ok=True)
        target.write_bytes(data)
        count += 1
print(f'populated {count} headers from git; blob hashes match the cached API listings')
