#!/usr/bin/env python3
"""TB375FC local change to UniXNU scripts/prepare-xnu-source.py (idempotent).

raw.githubusercontent.com resets/times out from wo4. fetch() then serves raw files from a local
bare clone of the same Apple xnu tags (UNIXNU_XNU_GIT, filled by bin/tb375fc-unixnu-headers.py)
and retries the network otherwise. The script still checks every blob hash against Apple's API
listing, so the content is identical to a network download.

  python3 bin/tb375fc-unixnu-local-fetch.py work/uefi/UniXNU
"""
import sys
from pathlib import Path

p = Path(sys.argv[1]) / 'scripts/prepare-xnu-source.py'
s = p.read_text()
if 'UNIXNU_XNU_GIT' in s:
    print('already patched')
    sys.exit()
old = """def fetch(url):
    request = urllib.request.Request(url, headers={'User-Agent': 'unixnu-prepare-xnu-source'})
    if TOKEN and urllib.parse.urlsplit(url).hostname in ('api.github.com', 'raw.githubusercontent.com'):
        request.add_header('Authorization', f'Bearer {TOKEN}')
    with urllib.request.urlopen(request, timeout=30) as response:
        return response.read()
"""
new = """LOCAL_GIT = os.environ.get('UNIXNU_XNU_GIT')   # TB375FC local: bare clone holding the Apple xnu tags


def fetch(url):
    # TB375FC local change (bin/tb375fc-unixnu-local-fetch.py): local git first, then retries.
    parts = urllib.parse.urlsplit(url)
    if LOCAL_GIT and parts.hostname == 'raw.githubusercontent.com':
        import subprocess
        _, _, _, ref, path = parts.path.split('/', 4)
        result = subprocess.run(['git', '-C', LOCAL_GIT, 'show', ref + ':' + urllib.parse.unquote(path)],
                                capture_output=True)
        if result.returncode == 0:
            return result.stdout
    last = None
    for attempt in range(6):
        request = urllib.request.Request(url, headers={'User-Agent': 'unixnu-prepare-xnu-source'})
        if TOKEN and parts.hostname in ('api.github.com', 'raw.githubusercontent.com'):
            request.add_header('Authorization', f'Bearer {TOKEN}')
        try:
            with urllib.request.urlopen(request, timeout=30) as response:
                return response.read()
        except OSError as error:
            last = error
            import time
            time.sleep(2 * (attempt + 1))
    raise last
"""
if s.count(old) != 1:
    sys.exit('fetch() not found as expected; upstream changed')
p.write_text(s.replace(old, new))
print('patched', p)
