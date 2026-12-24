# SPDX-License-Identifier: GPL-2.0-or-later
"""IGA v13 archive reader/writer and port update archive builder (custom track registration)."""
import argparse
from contextlib import ExitStack
import hashlib
import lzma
import struct
import sys
import zlib
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))

ARCHIVES = ('update2.pak', 'update.pak', 'juicedomain_permanent.pak',
            'juicedomain_onlinemenus.pak')
OUTPUT = 'archives/update3.pak'
SECTOR = 0x800


def fnv1a(text):
    h = 0x811C9DC5
    for c in text.lower().encode('utf-8'):
        h = ((h ^ c) * 0x01000193) & 0xFFFFFFFF
    return h


class Incomplete(ValueError):
    """An archive cut short: a copy or download of the game that did not finish."""


class Archive:
    """An igArchive (IGA version 13) read in place: the header and tables, then file data."""

    def __init__(self, path):
        self.f = open(path, 'rb')
        head = self.f.read(0x38)
        if len(head) != 0x38:
            self.f.close()
            raise Incomplete(f'{Path(path).name} is incomplete ({len(head)} bytes)')
        (magic, version, _toc, count, sector, self.divider, self.slop, n_large, n_medium, n_small,
         name_off, name_size, self.flags) = struct.unpack('<IIIIIIIIIIQII', head)
        if magic != 0x1A414749 or version != 13 or sector != SECTOR:
            self.f.close()
            raise ValueError(f'{Path(path).name}: unexpected archive header')
        tables = self.f.read(4 * count + 16 * count + 4 * n_large + 2 * n_medium + n_small)
        pos = 4 * count
        self.infos = [struct.unpack_from('<IiIi', tables, pos + 16 * i) for i in range(count)]
        pos += 16 * count
        self.large = struct.unpack_from(f'<{n_large}I', tables, pos)
        pos += 4 * n_large
        self.medium = struct.unpack_from(f'<{n_medium}H', tables, pos)
        pos += 2 * n_medium
        self.small = tables[pos:pos + n_small]
        self.f.seek(name_off)
        names = self.f.read(name_size)
        if len(names) != name_size:
            end_pos = self.f.seek(0, 2)
            self.f.close()
            raise Incomplete(f'{Path(path).name} is incomplete ({end_pos} bytes, at least '
                             f'{name_off + name_size} expected)')
        self.names = []
        for i in range(count):
            o = struct.unpack_from('<i', names, 4 * i)[0]
            end = names.index(b'\0', o)
            end2 = names.index(b'\0', end + 1)
            self.names.append((names[o:end].decode('utf-8', 'replace'),
                               names[end + 1:end2].decode('utf-8', 'replace')))

    def logical(self, i):
        full, logical = self.names[i]
        return (logical or full).replace('\\', '/')

    def read(self, i):
        offset, ordinal, size, block_index = self.infos[i]
        offset |= (ordinal & 0xFF) << 32
        if block_index == -1:
            self.f.seek(offset)
            return self.f.read(size)
        comp = (block_index & 0xFFFFFFFF) >> 28
        first = block_index & 0x0FFFFFFF
        out = bytearray(size)
        for b in range((size + 0x7FFF) >> 15):
            bi = first + b
            if 0x7F * SECTOR < size:
                if 0x7FFF * SECTOR < size:
                    e, n, mask, bit = self.large[bi], self.large[bi + 1], 0x7FFFFFFF, 31
                else:
                    e, n, mask, bit = self.medium[bi], self.medium[bi + 1], 0x7FFF, 15
            else:
                e, n, mask, bit = self.small[bi], self.small[bi + 1], 0x7F, 7
            boff = (e & mask) * SECTOR
            bsize = (n & mask) * SECTOR - boff
            dsize = min(0x8000, size - b * 0x8000)
            self.f.seek(offset + boff)
            src = self.f.read(bsize)
            if not (e >> bit) & 1:
                chunk = src[:dsize]
            elif comp == 1:
                csize = struct.unpack_from('<H', src, 0)[0]
                chunk = zlib.decompress(src[2:2 + csize], -15)
            elif comp == 2:
                csize = struct.unpack_from('<I', src, 0)[0]
                alone = src[4:9] + struct.pack('<Q', dsize) + src[9:9 + csize]
                try:
                    chunk = lzma.LZMADecompressor(format=lzma.FORMAT_ALONE).decompress(alone, dsize)
                except lzma.LZMAError:
                    alone = src[4:9] + struct.pack('<q', -1) + src[9:9 + csize]
                    chunk = lzma.LZMADecompressor(format=lzma.FORMAT_ALONE).decompress(alone, dsize)
            else:
                raise ValueError(f'compression {comp}')
            out[b * 0x8000:b * 0x8000 + dsize] = chunk[:dsize]
        return bytes(out)


def write_archive(dest, files, template):
    """files: [(full name, logical name, ordinal, data)], uncompressed (block index -1)."""
    files = sorted(files, key=lambda f: fnv1a(f[1]))
    count = len(files)
    names = bytearray(4 * count)
    for i, (full, logical, _ordinal, _data) in enumerate(files):
        struct.pack_into('<i', names, 4 * i, len(names))
        names += full.encode('utf-8') + b'\0' + logical.encode('utf-8') + b'\0' + b'\0' * 4
    toc_size = 4 * count + 16 * count
    data_start = (0x38 + toc_size + SECTOR - 1) // SECTOR * SECTOR
    infos = bytearray()
    body = bytearray()
    for full, logical, ordinal, data in files:
        infos += struct.pack('<IiIi', data_start + len(body), ordinal, len(data), -1)
        body += data + b'\0' * (-len(data) % SECTOR)
    name_off = data_start + len(body)
    divider = (1 << 32) // count - 1
    slop = max(abs(i - fnv1a(f[1]) // divider) for i, f in enumerate(files)) + 1
    head = struct.pack('<IIIIIIIIIIQII', 0x1A414749, 13, toc_size, count, SECTOR, divider,
                       slop, 0, 0, 0, name_off, len(names), template.flags)
    toc = b''.join(struct.pack('<I', fnv1a(f[1])) for f in files) + infos
    out = bytearray(head + toc)
    out += b'\0' * (data_start - len(out))
    out += body + names
    tmp = dest.with_suffix('.tmp')
    tmp.write_bytes(out)
    tmp.replace(dest)


def search_archives(game):
    from mod_file_paths import extra_updates
    return list(reversed(extra_updates(game))) + list(ARCHIVES)


def slot(game):
    from mod_file_paths import extra_updates
    return f'update{3 + len(extra_updates(game))}.pak'


def build(game, dest, dump=None, *, asset_transform=None, tracks=None, menus=False):
    if tracks is None:
        try:
            import track_content
            tracks = track_content.entries(game)
        except (OSError, ValueError, KeyError, StopIteration, struct.error, ImportError) as error:
            print(f'Tracks: not added ({error})')
            tracks = []
    if not tracks:
        return False
    from mod_file_paths import resolve
    with ExitStack() as stack:
        template = None
        for name in search_archives(game):
            path = resolve(Path(game) / 'archives' / name)
            if path.is_file():
                template = Archive(path)
                stack.callback(template.f.close)
                break
        if template is None:
            raise ValueError('no base update archive found in game')
        files = [(full, logical, 0, data) for full, logical, data in tracks]
        dest.parent.mkdir(parents=True, exist_ok=True)
        write_archive(dest, files, template)
        print(f'Tracks archive: {len(tracks)} files written to {dest.name}')
        return True


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('game', type=Path)
    parser.add_argument('--out', required=True, type=Path)
    parser.add_argument('--settings', type=Path)
    args = parser.parse_args()
    import track_content
    found = track_content.readable_packages()
    if not found:
        return
    from mod_file_paths import resolve, file_stamp
    archive_paths = [(a, resolve(args.game / 'archives' / a)) for a in search_archives(args.game)]
    stamp = hashlib.sha256(repr([
        (a, *file_stamp(p))
        for a, p in archive_paths if p.is_file()]).encode()).hexdigest()[:16]
    output = 'archives/' + slot(args.game)
    folder = args.out / 'graphics-tab'
    scripts = Path(__file__).resolve().parent
    digest = hashlib.sha256(
        (scripts / 'graphics_tab.py').read_bytes()
        + (scripts / 'igz_file.py').read_bytes()
        + track_content.digest().encode()
    ).hexdigest()[:16]
    dest = folder / f'update3-{digest}-{stamp}-tracks.pak'
    try:
        if not dest.is_file():
            tracks = track_content.entries(args.game)
            if not tracks:
                return
            build(args.game, dest, tracks=tracks, menus=False)
        from cache_cleanup import discard_files
        discard_files(folder, [old for old in folder.glob('update3-*.pak') if old != dest])
    except (OSError, ValueError, lzma.LZMAError, zlib.error) as error:
        print(f'Tracks archive: {error}', file=sys.stderr)
        sys.exit(3)
    print(f'{output}={dest}')


if __name__ == '__main__':
    main()
