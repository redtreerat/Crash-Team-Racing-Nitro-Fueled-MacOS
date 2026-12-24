# SPDX-License-Identifier: GPL-2.0-or-later
"""The port's optional content packages, downloaded on demand and verified by size + SHA-256."""
import argparse
import hashlib
import os
import re
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
MIRROR = 'https://dlctr.ryu7w7.xyz/components/'
FALLBACK = 'https://octr.ryu7w7.xyz/components/'
USER_AGENT = 'SacredFire-content/1'

COMPONENTS = {
    'content-usa': [('content/packs/octr-content-usa-1.5.7.zip', 398178772,
                     '875588dfbe6cc37570fe3cd66c58d5d254d5afdcfd71a22c8a8953cde6b63988')],
    'content-eu': [('content/packs/octr-content-eu-1.5.7.zip', 400257207,
                    '9c3be7ebc6a94e04210c7cd7180e9ba13ce82c564263ab7b5295d33148d17363')],
}
TITLES = {
    'content-usa': "OCTR Built-in Content Pack (USA)",
    'content-eu': "OCTR Built-in Content Pack (EU)",
}


def mirror():
    url = os.environ.get('BB_COMPONENTS_URL') or MIRROR
    return url if url.endswith('/') else url + '/'


def mirrors():
    return [mirror()] if os.environ.get('BB_COMPONENTS_URL') else [MIRROR, FALLBACK]


def update_version(manifest=None):
    if isinstance(manifest, dict):
        given = str(manifest.get('version') or '').strip()
        if given and len(given) <= 32 and all(c.isalnum() or c in '.-_' for c in given):
            return given.lstrip('vV')
    for rel in ('out/arm64/VERSION', 'out/VERSION', 'bin/VERSION'):
        try:
            text = (ROOT / rel).read_text(encoding='utf-8').strip()
            if text:
                for suffix in ('-windows', '-linux', '-macos-arm64', '-macos'):
                    if text.endswith(suffix):
                        text = text[:-len(suffix)]
                return text.lstrip('vV')
        except OSError:
            continue
    return ''


def pack_version(path):
    found = re.search(r'-(\d+(?:\.\d+)+)\.zip$', str(path))
    return found.group(1) if found else None


def progress(log, percent, version=None):
    if percent is None:
        log('@progress update done')
    else:
        log(f'@progress update {min(max(int(percent), 0), 100)} {update_version() if version is None else version}'.rstrip())


def file_sha(path):
    h = hashlib.sha256()
    with open(path, 'rb') as f:
        for block in iter(lambda: f.read(1 << 20), b''):
            h.update(block)
    return h.hexdigest()


def present(name, root=ROOT):
    if name not in COMPONENTS:
        return False
    return all((Path(root) / path).is_file() and (Path(root) / path).stat().st_size == size
               for path, size, _sha in COMPONENTS[name])


def download(url, target, size, sha, log, title, version=None):
    import urllib.request
    part = target.with_name(target.name + '.part')
    target.parent.mkdir(parents=True, exist_ok=True)
    h, done, shown = hashlib.sha256(), 0, -1
    request = urllib.request.Request(url, headers={'User-Agent': USER_AGENT})
    with urllib.request.urlopen(request, timeout=30) as reply, open(part, 'wb') as out:
        while True:
            block = reply.read(1 << 20)
            if not block:
                break
            out.write(block)
            h.update(block)
            done += len(block)
            percent = done * 100 // max(size, 1)
            if percent != shown:
                shown = percent
                progress(log, percent, version)
            if done > size:
                break
    if done != size or h.hexdigest() != sha:
        part.unlink(missing_ok=True)
        raise ValueError(f'{target.name}: the download is not the expected file ({done} bytes)')
    os.replace(part, target)


def ensure(name, root=ROOT, log=print, tries=2):
    if name not in COMPONENTS:
        return False
    if present(name, root):
        return True
    title = TITLES.get(name, name)
    total = sum(size for _p, size, _s in COMPONENTS[name])
    log(f'Components: downloading {title} ({total / 1e6:.0f} MB, once)')
    try:
        for path, size, sha in COMPONENTS[name]:
            target = Path(root) / path
            if target.is_file() and target.stat().st_size == size and file_sha(target) == sha:
                continue
            error = None
            for place, base in enumerate(mirrors()):
                if place:
                    log(f'Components: {title} from the second mirror ({error})')
                for _ in range(tries):
                    try:
                        download(f'{base}{sha}/{Path(path).name}', target, size, sha, log, title, pack_version(path))
                        error = None
                        break
                    except (OSError, ValueError) as e:
                        error = e
                if not error:
                    break
            if error:
                log(f'Components: {title} could not be downloaded ({error})')
                return False
    finally:
        progress(log, None)
    log(f'Components: {title} ready')
    return True


class MissingComponent(Exception):
    pass


def require(name, root=ROOT, log=print):
    if name not in COMPONENTS:
        return
    if not ensure(name, root, log):
        raise MissingComponent(name)


def main():
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument('action', choices=('ensure',))
    p.add_argument('name', choices=sorted(COMPONENTS))
    p.add_argument('--root', type=Path, default=ROOT)
    a = p.parse_args()
    sys.exit(0 if ensure(a.name, a.root, log=lambda s: print(s, flush=True)) else 1)


if __name__ == '__main__':
    main()
