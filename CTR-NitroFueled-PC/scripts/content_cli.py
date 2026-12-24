#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""Launcher CLI for OCTR online events, built-in content pack, and custom/server tracks."""
import argparse
import json
import os
import shutil
import subprocess
import sys
import tempfile
import urllib.error
import urllib.request
import zipfile
from pathlib import Path

SCRIPTS = Path(__file__).resolve().parent
PORT = SCRIPTS.parent
sys.path.insert(0, str(SCRIPTS))

import archive_patch  # noqa: E402
import builtin_content  # noqa: E402
import components  # noqa: E402
import track_content  # noqa: E402


def read_ini(path):
    values = {}
    if not path:
        return values
    try:
        for line in Path(path).read_text(encoding='utf-8', errors='replace').splitlines():
            k, sep, v = line.partition('=')
            if sep and not k.strip().startswith('#'):
                values[k.strip()] = v.strip()
    except OSError:
        pass
    return values


def write_ini_key(path, key, value):
    """Losslessly update or remove a single key=value entry in bbport.ini."""
    p = Path(path)
    p.parent.mkdir(parents=True, exist_ok=True)
    lines = []
    if p.is_file():
        lines = p.read_text(encoding='utf-8', errors='replace').splitlines()
    out = []
    replaced = False
    for line in lines:
        k, sep, _v = line.partition('=')
        if sep and not k.strip().startswith('#') and k.strip() == key:
            if value:
                if not replaced:
                    out.append(f'{key}={value}')
                    replaced = True
            else:
                replaced = True
            continue
        out.append(line)
    if value and not replaced:
        out.append(f'{key}={value}')
    p.write_text('\n'.join(out) + ('\n' if out else ''), encoding='utf-8')


def detect_sacredfire(explicit=None):
    if explicit and Path(explicit).is_file():
        return Path(explicit)
    for candidate in (
        PORT / 'out' / 'arm64' / 'sacredfire',
        PORT / 'bin' / 'arm64' / 'sacredfire',
        PORT / 'bin' / 'sacredfire-arm64',
        PORT / 'bin' / 'sacredfire',
        PORT / 'out' / 'sacredfire',
    ):
        if candidate.is_file():
            return candidate
    return None


def check_content_key_ready(sacredfire_path):
    exe = detect_sacredfire(sacredfire_path)
    if not exe:
        return False
    try:
        res = subprocess.run([str(exe), '--content-key-ready'], stdin=subprocess.DEVNULL,
                             stdout=subprocess.PIPE, stderr=subprocess.DEVNULL, text=True, timeout=5)
        return res.returncode == 0 and res.stdout.strip() == '1'
    except (OSError, subprocess.SubprocessError):
        return False


def detect_title_id(game_dir, explicit=None):
    if explicit in ('CUSA13795', 'CUSA14876'):
        return explicit
    if game_dir and (Path(game_dir) / 'eboot.bin').is_file():
        try:
            res = subprocess.run([sys.executable, '-B', '-X', 'utf8', str(SCRIPTS / 'game_check.py'),
                                  '--info', str(game_dir)],
                                 stdin=subprocess.DEVNULL, stdout=subprocess.PIPE,
                                 stderr=subprocess.DEVNULL, text=True, timeout=10)
            parts = res.stdout.split()
            if parts and parts[0] in ('CUSA13795', 'CUSA14876'):
                return parts[0]
        except (OSError, subprocess.SubprocessError):
            pass
    return 'CUSA13795'


def fetch_live_theme(host, port, timeout=4):
    urls = [f'https://{host}/ryunet/theme', f'http://{host}:{port}/ryunet/theme']
    last_error = None
    for url in urls:
        req = urllib.request.Request(url, headers={
            'User-Agent': 'SacredFire-Mac/1',
            'Cache-Control': 'no-cache',
        })
        try:
            with urllib.request.urlopen(req, timeout=timeout) as reply:
                if 'json' not in (reply.headers.get('Content-Type') or ''):
                    continue
                data = json.loads(reply.read(1 << 16))
                if isinstance(data, dict):
                    return data, True, None
        except (OSError, ValueError, urllib.error.URLError) as error:
            last_error = str(getattr(error, 'reason', error))
    return {}, False, last_error


def cmd_status(args):
    data = Path(args.data)
    content_dir = data / 'content'
    ini = read_ini(args.settings)
    disabled_ids = {x.strip().lower() for x in ini.get('disabled_tracks', '').split(',') if x.strip()}
    server = (ini.get('online_server') or 'octr.ryu7w7.xyz').strip() or 'octr.ryu7w7.xyz'
    host = server
    port = (ini.get('online_http_port') or '8080').strip() or '8080'
    if ':' in server and not server.startswith('['):
        h, _, p = server.partition(':')
        if p.isdigit():
            host, port = h, p

    key_ready = check_content_key_ready(args.sacredfire)
    title_id = detect_title_id(args.game, args.title_id)
    pack = builtin_content.pack_info(title_id, data)
    pack['enabled'] = ini.get('builtin_content', '1') != '0'

    announced, server_reachable, server_error = fetch_live_theme(host, port)
    items = announced.get('items') if isinstance(announced.get('items'), dict) else {}
    live_event = {
        'reachable': server_reachable,
        'server': host,
        'error': server_error,
        'theme': announced.get('theme') or 'default',
        'hidden_objects': announced.get('hidden_objects'),
        'golden_odds': announced.get('golden_odds'),
        'end_race_timeout': announced.get('end_race_timeout'),
        'items_id': announced.get('items_id') or '',
        'items_name': items.get('name') or ('default' if not items else 'custom'),
        'itemless_matchmaking': bool(announced.get('itemless_matchmaking') == 1),
    }

    local_map = {}
    for folder, m in track_content.packages(content_dir):
        tid = m['id']
        enc = track_content.is_encrypted(folder, m)
        readable = (not enc) or key_ready
        enabled = tid.lower() not in disabled_ids
        state = 'requires_key' if not readable else ('ready' if enabled else 'disabled')
        local_map[tid] = {
            'id': tid,
            'name': (m.get('names') or {}).get('en') or tid,
            'version': m.get('version', ''),
            'level': m.get('level', ''),
            'source': 'local',
            'installed': True,
            'encrypted': enc,
            'readable': readable,
            'enabled': enabled,
            'state': state,
            'size': sum((folder / p).stat().st_size for p in list(m['archives']) + [m['registration']]
                        if (folder / p).is_file()),
        }

    manifest_tracks = []
    manifest_reachable = False
    try:
        manifest, fetched, _base = track_content.fetch_manifest(args.settings, content_dir, log=lambda _s: None, timeout=4)
        manifest_reachable = fetched
        manifest_tracks = [t for t in manifest.get('tracks', [])
                           if track_content.track_entry_ok(str(t.get('id', '')), t.get('files') or [])]
    except (track_content.RequiredContent, OSError, ValueError):
        pass

    tracks = []
    seen = set()
    for t in manifest_tracks:
        tid = str(t['id'])
        seen.add(tid)
        files = t.get('files') or []
        total_size = sum(int(f.get('size', 0)) for f in files)
        if tid in local_map:
            entry = dict(local_map[tid])
            entry['source'] = 'server'
            entry['version'] = t.get('version', '') or entry['version']
            entry['name'] = t.get('name') or entry['name']
            tracks.append(entry)
        else:
            # Official server-hosted tracks from octr.ryu7w7.xyz ship OCTRENC1-encrypted .pak archives.
            is_enc = True
            tracks.append({
                'id': tid,
                'name': t.get('name') or tid,
                'version': t.get('version', ''),
                'level': '',
                'source': 'server',
                'installed': False,
                'encrypted': is_enc,
                'readable': False,
                'enabled': tid.lower() not in disabled_ids,
                'state': 'available' if key_ready else 'requires_key',
                'size': total_size,
            })

    for tid, entry in sorted(local_map.items()):
        if tid not in seen:
            tracks.append(entry)

    output = {
        'content_key_ready': key_ready,
        'title_id': title_id,
        'content_dir': str(content_dir),
        'tracks_dir': str(content_dir / 'tracks'),
        'manifest_reachable': manifest_reachable,
        'disabled_tracks': sorted(disabled_ids),
        'live_event': live_event,
        'builtin_pack': pack,
        'tracks': tracks,
    }
    print(json.dumps(output), flush=True)


def _find_track_root(base_dir):
    """Locate the folder containing track.json inside an extracted archive or selected folder."""
    base = Path(base_dir)
    if (base / 'track.json').is_file():
        return base
    candidates = [p.parent for p in base.rglob('track.json')
                  if p.is_file() and '__MACOSX' not in p.parts and len(p.relative_to(base).parts) <= 4]
    if len(candidates) == 1:
        return candidates[0]
    if len(candidates) > 1:
        raise ValueError(f'Found multiple track.json manifests ({len(candidates)}); import one track at a time.')
    raise ValueError('No track.json manifest found. Select a custom track package folder or .zip containing track.json.')


def _safe_extract_zip(zip_path, dest_dir):
    dest_resolved = Path(dest_dir).resolve()
    with zipfile.ZipFile(zip_path, 'r') as zf:
        for info in zf.infolist():
            name = info.filename
            if not name or name.startswith('/') or name.startswith('\\') or '__MACOSX' in Path(name).parts:
                continue
            target = (dest_resolved / name).resolve()
            if dest_resolved != target and dest_resolved not in target.parents:
                raise ValueError(f'Unsafe archive path rejected: {name}')
            if info.is_dir():
                target.mkdir(parents=True, exist_ok=True)
            else:
                target.parent.mkdir(parents=True, exist_ok=True)
                with zf.open(info, 'r') as src, open(target, 'wb') as dst:
                    shutil.copyfileobj(src, dst, length=1 << 20)


def cmd_install_track(args):
    source = Path(args.source).expanduser().resolve()
    data = Path(args.data)
    tracks_dir = data / 'content' / 'tracks'
    tracks_dir.mkdir(parents=True, exist_ok=True)
    key_ready = check_content_key_ready(args.sacredfire)

    if not source.exists():
        print(json.dumps({'ok': False, 'error': f'Source not found: {source}'}), flush=True)
        sys.exit(1)

    try:
        with tempfile.TemporaryDirectory(prefix='ctr-track-import-') as tmp:
            if source.is_file():
                if not zipfile.is_zipfile(source):
                    raise ValueError('Selected file is not a .zip archive. Select a custom track .zip or folder containing track.json.')
                _safe_extract_zip(source, tmp)
                pkg_root = _find_track_root(tmp)
            elif source.is_dir():
                pkg_root = _find_track_root(source)
            else:
                raise ValueError('Unsupported track source.')

            manifest = json.loads((pkg_root / 'track.json').read_text(encoding='utf-8'))
            track_content.check(pkg_root, manifest)
            tid = manifest['id']
            dest = tracks_dir / tid
            if dest.resolve() != pkg_root.resolve():
                staging = tracks_dir / f'.{tid}.staging'
                if staging.exists():
                    shutil.rmtree(staging)
                shutil.copytree(pkg_root, staging, ignore=shutil.ignore_patterns('__MACOSX', '.DS_Store'))
                if dest.exists():
                    shutil.rmtree(dest)
                staging.rename(dest)

            enc = track_content.is_encrypted(dest, manifest)
            readable = (not enc) or key_ready
            size = sum((dest / p).stat().st_size for p in list(manifest['archives']) + [manifest['registration']]
                       if (dest / p).is_file())
            track_info = {
                'id': tid,
                'name': (manifest.get('names') or {}).get('en') or tid,
                'version': manifest.get('version', ''),
                'level': manifest.get('level', ''),
                'encrypted': enc,
                'readable': readable,
                'size': size,
                'path': str(dest),
            }
            print(json.dumps({'ok': True, 'track': track_info}), flush=True)
    except (OSError, ValueError, KeyError, TypeError, zipfile.BadZipFile) as error:
        print(json.dumps({'ok': False, 'error': str(error)}), flush=True)
        sys.exit(1)


def cmd_remove_track(args):
    tid = args.track_id.strip()
    if not track_content.ID.match(tid):
        print(json.dumps({'ok': False, 'error': f'Invalid track id: {tid}'}), flush=True)
        sys.exit(1)
    target = Path(args.data) / 'content' / 'tracks' / tid
    if not target.is_dir():
        print(json.dumps({'ok': False, 'error': f'Track "{tid}" is not installed.'}), flush=True)
        sys.exit(1)
    try:
        shutil.rmtree(target)
        print(json.dumps({'ok': True, 'removed': tid}), flush=True)
    except OSError as error:
        print(json.dumps({'ok': False, 'error': str(error)}), flush=True)
        sys.exit(1)


def cmd_set_track_enabled(args):
    tid = args.track_id.strip().lower()
    if not track_content.ID.match(tid):
        print(json.dumps({'ok': False, 'error': f'Invalid track id: {tid}'}), flush=True)
        sys.exit(1)
    enabled = args.enabled in ('1', 'true', 'yes', 'on')
    ini = read_ini(args.settings)
    disabled = {x.strip().lower() for x in ini.get('disabled_tracks', '').split(',') if x.strip()}
    if enabled:
        disabled.discard(tid)
    else:
        disabled.add(tid)
    write_ini_key(args.settings, 'disabled_tracks', ','.join(sorted(disabled)))
    print(json.dumps({'ok': True, 'id': tid, 'enabled': enabled, 'disabled_tracks': sorted(disabled)}), flush=True)


def cmd_download_pack(args):
    edition = args.edition.lower()
    comp_map = {
        'usa': 'content-usa',
        'cusa13795': 'content-usa',
        'content-usa': 'content-usa',
        'eu': 'content-eu',
        'cusa14876': 'content-eu',
        'content-eu': 'content-eu',
    }
    comp = comp_map.get(edition)
    if not comp:
        print(json.dumps({'ok': False, 'error': f'Unknown edition: {args.edition}'}), flush=True)
        sys.exit(1)
    title_id = 'CUSA14876' if comp == 'content-eu' else 'CUSA13795'
    data = Path(args.data)
    data.mkdir(parents=True, exist_ok=True)
    ok = components.ensure(comp, data, log=lambda s: print(s, flush=True))
    info = builtin_content.pack_info(title_id, data)
    print(json.dumps({'ok': bool(ok and info['installed']), 'component': comp, 'builtin_pack': info}), flush=True)
    sys.exit(0 if (ok and info['installed']) else 1)


def cmd_scan(args):
    data = Path(args.data)
    try:
        report = track_content.verify(args.settings, data / 'content', log=lambda s: print(s, flush=True))
    except track_content.RequiredContent as error:
        print(json.dumps({'ok': False, 'error': str(error)}), flush=True)
        sys.exit(1)
    print(json.dumps({'ok': True, **report}), flush=True)


def cmd_repair(args):
    data = Path(args.data)
    if not check_content_key_ready(args.sacredfire):
        print(json.dumps({
            'ok': False,
            'error': 'Server tracks are OCTRENC1-encrypted and require a build with SACREDFIRE_CONTENT_KEY_FILE.',
        }), flush=True)
        sys.exit(1)
    try:
        changed = track_content.repair(args.settings, data / 'content', log=lambda s: print(s, flush=True))
    except track_content.RequiredContent as error:
        print(json.dumps({'ok': False, 'error': str(error)}), flush=True)
        sys.exit(1)
    print(json.dumps({'ok': True, 'changed': changed}), flush=True)


def main():
    p = argparse.ArgumentParser(description=__doc__)
    sub = p.add_subparsers(dest='action', required=True)

    st = sub.add_parser('status', help='Report live online event, built-in content pack, and tracks as JSON')
    st.add_argument('--settings', type=Path)
    st.add_argument('--data', type=Path, required=True)
    st.add_argument('--game', type=Path)
    st.add_argument('--sacredfire', type=Path)
    st.add_argument('--title-id')

    inst = sub.add_parser('install-track', help='Validate and install a custom track from a .zip archive or folder')
    inst.add_argument('source', type=Path, help='Path to custom track .zip or folder containing track.json')
    inst.add_argument('--data', type=Path, required=True)
    inst.add_argument('--sacredfire', type=Path)

    rm = sub.add_parser('remove-track', help='Remove an installed custom track package')
    rm.add_argument('track_id', help='Track ID folder to remove')
    rm.add_argument('--data', type=Path, required=True)

    tog = sub.add_parser('set-track-enabled', help='Enable or disable a custom track in bbport.ini')
    tog.add_argument('track_id', help='Track ID')
    tog.add_argument('enabled', help='1 or 0')
    tog.add_argument('--settings', type=Path, required=True)

    dl = sub.add_parser('download-pack', help='Download and verify the OCTR built-in content pack')
    dl.add_argument('edition', help='usa or eu (or CUSA13795 / CUSA14876)')
    dl.add_argument('--data', type=Path, required=True)

    sc = sub.add_parser('scan', help='Verify installed server tracks against manifest.json')
    sc.add_argument('--settings', type=Path)
    sc.add_argument('--data', type=Path, required=True)

    rp = sub.add_parser('repair', help='Re-download missing/damaged server tracks (when content key is built in)')
    rp.add_argument('--settings', type=Path)
    rp.add_argument('--data', type=Path, required=True)
    rp.add_argument('--sacredfire', type=Path)

    args = p.parse_args()
    if args.action == 'status':
        cmd_status(args)
    elif args.action == 'install-track':
        cmd_install_track(args)
    elif args.action == 'remove-track':
        cmd_remove_track(args)
    elif args.action == 'set-track-enabled':
        cmd_set_track_enabled(args)
    elif args.action == 'download-pack':
        cmd_download_pack(args)
    elif args.action == 'scan':
        cmd_scan(args)
    elif args.action == 'repair':
        cmd_repair(args)


if __name__ == '__main__':
    main()
