"""The online race playlist with every track of the game, at the same weight.

Public online races vote between tracks drawn from the race playlist in
looseData/OnlineSystemData.igz (the game's archives; the newest copy is in update2.pak). Its last
version (October 2019) stops at the Spooky Grand Prix: the four later Grand Prix tracks (Koala
Carnival, Gingerbread Joyride, Megamix Mania, Drive-Thru Danger) were added by the official server,
so they never came up. This rebuilds the playlist with every race track in the archives plus any
loaded custom tracks, written as an archive patch (<out>/online_playlist.bbpatch).
"""
import argparse
import hashlib
import json
import os
import re
import struct
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import archive_patch  # noqa: E402
import mod_file_paths  # noqa: E402
from archive_reader import Archive  # noqa: E402
from igz_file import Igz  # noqa: E402

FORMAT = 2
RANKED_FACTOR = 3
ENTRY = 'loosedata/onlinesystemdata.igz'
ARCHIVES = ('update2.pak', 'update.pak', 'permanent.pak')  # newest first
TRACK = re.compile(r'(?:^|/)maps/octane/(t\d{3}_[a-z0-9_]+)/\1_zoneinfo\.igz$')

PLAYLIST_MAPLIST, PLAYLIST_WEIGHTED = 0x28, 0x30
LIST_COUNT, LIST_CAPACITY, LIST_MEMORY, LIST_ITEMS = 0x0C, 0x10, 0x18, 0x20
MAP_NAME, MAP_WEIGHT, MAP_MODES = 0x10, 0x18, 0x20
MAP_PAIR = 0x68


def track_key(name):
    return name.rsplit('/', 1)[-1].lower()


def content_tracks():
    """Readable custom tracks loaded by track_content.py."""
    try:
        import track_content
        key_ready = os.environ.get('BB_CONTENT_KEY_READY') == '1'
        return {track_content.zone(m) for _folder, m in track_content.readable_packages(key_ready=key_ready)}
    except (ImportError, OSError, ValueError):
        return set()


def game_tracks(archives):
    """Race tracks of the game (folder names), from every archive's names."""
    found = set()
    for pak in mod_file_paths.archives(archives):
        try:
            a = Archive(pak)
            try:
                for entry in a.files:
                    m = TRACK.search(entry['path'].replace('\\', '/').lower())
                    if m:
                        found.add(m.group(1))
            finally:
                a.data.close()
                a._file.close()
        except (OSError, struct.error, ValueError, UnicodeDecodeError):
            continue
    return found


def list_items(g, lst):
    count = g.u32(lst + LIST_COUNT)
    items = g.u64(lst + LIST_ITEMS)
    return [items + 8 * i for i in range(count)]


def set_list(g, lst, items, tag, values):
    raw = b''.join(struct.pack('<Q', v) for v in values)
    at = g.append(raw)
    for i in range(len(values)):
        g.add_site(tag, at + 8 * i)
    g.set_u32(lst + LIST_COUNT, len(values))
    g.set_u64(lst + LIST_CAPACITY, len(values))
    memory = g.u64(lst + LIST_MEMORY)
    g.set_u64(lst + LIST_MEMORY, (memory & ~0xFFFFFFFF) | len(raw))
    g.set_u64(lst + LIST_ITEMS, at)


def race_playlist(g):
    best, best_count = None, 0
    for off, t in g.objects():
        if t != 'COnlinePlaylistData':
            continue
        weighted = g.u64(off + PLAYLIST_WEIGHTED)
        names = [track_key(g.string_at(g.u64(item) + MAP_NAME)) for item in list_items(g, weighted)]
        count = sum(1 for n in names if TRACK.match(f'maps/octane/{n}/{n}_zoneinfo.igz'))
        if count > best_count:
            best, best_count = off, count
    if best is None:
        raise ValueError('no race playlist in OnlineSystemData')
    return best


def rebuild(blob, tracks, weight, ranked_only=()):
    g = Igz(blob)
    playlist = race_playlist(g)
    weighted, maplist = g.u64(playlist + PLAYLIST_WEIGHTED), g.u64(playlist + PLAYLIST_MAPLIST)
    entries = [g.u64(item) for item in list_items(g, weighted)]
    path_of = {track_key(s): s for s in g.strings}
    keep, seen, spare = [], set(), []
    for e in entries:
        key = track_key(g.string_at(e + MAP_NAME))
        if key in seen:
            spare.append(e)
        else:
            seen.add(key)
            keep.append(e)
    missing = sorted(t for t in tracks if t not in seen)
    template = keep[0]
    added = []
    for key in missing:
        path = path_of.get(key, f'octane/{key}/{key}')
        if spare:
            e = spare.pop(0)
        else:
            pair = bytes(g.data[template:template + MAP_PAIR])
            e = g.append(pair)
            for tag in ('RVTB', 'RSTT', 'ROFS', 'RPID'):
                for site in list(g.sites[tag]):
                    if template <= site < template + MAP_PAIR:
                        g.add_site(tag, site - template + e)
            for site in [s for s in g.sites['ROFS'] if e <= s < e + MAP_PAIR]:
                target = g.u64(site)
                if template <= target < template + MAP_PAIR:
                    g.set_u64(site, target - template + e)
        g.set_u64(e + MAP_NAME, g.string_index(path))
        keep.append(e)
        added.append(key)
    for e in keep:
        key = track_key(g.string_at(e + MAP_NAME))
        g.set_u64(e + MAP_WEIGHT, weight * RANKED_FACTOR if key in ranked_only else weight)
    set_list(g, weighted, keep, 'ROFS', keep)
    set_list(g, maplist, keep, 'RSTT', [g.u64(e + MAP_NAME) for e in keep])
    names = [track_key(g.string_at(e + MAP_NAME)) for e in keep]
    return g.build(), {'tracks': names, 'added': added, 'weight': weight, 'ranked_only': sorted(ranked_only)}


def build(game, out, weight):
    out = Path(out)
    archives = Path(game) / 'archives'
    target = out / 'online_playlist.bbpatch'
    stamp_file = out / 'online_playlist.json'
    paks = mod_file_paths.archives(archives)
    if not paks:
        print('Online playlist: no archives folder in the game; left as the game has it')
        target.unlink(missing_ok=True)
        return 0
    custom = content_tracks()
    ranked_only = custom if os.environ.get('BB_TRACKS_ONLINE', '1') == '0' else set()
    stamp = {'format': FORMAT, 'weight': weight, 'custom': sorted(custom), 'ranked_only': sorted(ranked_only),
             'factor': RANKED_FACTOR,
             'code': hashlib.sha256(Path(__file__).read_bytes()).hexdigest(),
             'archives': [mod_file_paths.file_stamp(p) for p in paks]}
    try:
        if target.is_file() and json.loads(stamp_file.read_text())['stamp'] == stamp:
            return 0
    except (OSError, ValueError, KeyError):
        pass
    for name in list(reversed(mod_file_paths.extra_updates(game))) + list(ARCHIVES):
        pak = mod_file_paths.resolve(archives / name)
        if not pak.is_file():
            continue
        a = Archive(pak)
        try:
            entry = next((f for f in a.files if f['path'].replace('\\', '/').lower() == ENTRY), None)
            if entry is None:
                continue
            blob = bytes(a.extract(entry))
            index = entry['index']
        finally:
            a.data.close()
            a._file.close()
        new, report = rebuild(blob, game_tracks(archives) | custom, weight, ranked_only)
        Igz(new)
        out.mkdir(parents=True, exist_ok=True)
        archive_patch.write_entry_patch(target, pak, f'/app0/archives/{name}', index, new)
        stamp_file.write_text(json.dumps({'stamp': stamp, 'report': report}))
        print(f'Online playlist: {len(report["tracks"])} race tracks at the same weight'
              + (f', added {", ".join(report["added"])}' if report['added'] else '')
              + (f'; custom tracks, {RANKED_FACTOR}x: {", ".join(sorted(ranked_only))}' if ranked_only else ''))
        return 0
    print('Online playlist: OnlineSystemData not found in the archives; left as the game has it')
    target.unlink(missing_ok=True)
    return 0


if __name__ == '__main__':
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument('game')
    p.add_argument('--out', required=True)
    p.add_argument('--weight', type=int, default=100)
    a = p.parse_args()
    try:
        sys.exit(build(a.game, a.out, a.weight))
    except Exception as error:
        print(f'Online playlist: not built ({error!r}); the game keeps its own')
        sys.exit(0)
