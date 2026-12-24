# SPDX-License-Identifier: GPL-2.0-or-later
"""OCTR Built-in Content Pack (Hatsune Miku + Tacho's Grand Prix pack) for macOS.

Each edition's package (octr-content-usa-1.5.7.zip / octr-content-eu-1.5.7.zip) is an unencrypted
OCTR mod format 2 ZIP verified by size and SHA-256 (scripts/components.py). When present and
enabled, this module extracts it once into data/content/packs/extracted/<name>/, generates a
BBFILE01 file map (BB_MOD_FILE_MAP) for all game_file operations (e.g. archives/drivermiku.pak,
archives/update3.pak), and composes BBPAK001 archive patches for any archive_asset operations.
"""
import hashlib
import json
import os
import shutil
import struct
import zipfile
from pathlib import Path

import archive_patch
import components
from archive_reader import Archive
from mod_components import payload_bytes, replace_bytes, safe_path, sha_bytes, under

PACKAGES = {'CUSA13795': 'content-usa', 'CUSA14876': 'content-eu'}


def root(data):
    """Where downloaded component zips live (data directory on macOS/Linux)."""
    return Path(data)


def pack_info(title_id, data):
    """Return status metadata for the edition's built-in content pack."""
    name = PACKAGES.get(title_id) or 'content-usa'
    rel, size, sha = components.COMPONENTS[name][0]
    path = root(data) / rel
    installed = path.is_file() and path.stat().st_size == size
    return {
        'component': name,
        'title_id': title_id or 'CUSA13795',
        'filename': Path(rel).name,
        'version': components.pack_version(rel) or '1.5.7',
        'size': size,
        'sha256': sha,
        'path': str(path),
        'installed': installed,
    }


def extract_pack(zip_path, extract_root, log=print):
    """Extract an OCTR mod format 2 zip once into extract_root/<stem>-<sha[:12]>."""
    zip_path = Path(zip_path)
    st = zip_path.stat()
    tag = hashlib.sha256(f'{zip_path.name}:{st.st_size}:{st.st_mtime_ns}'.encode()).hexdigest()[:12]
    dest = Path(extract_root) / f'{zip_path.stem}-{tag}'
    marker = dest / '.extracted.json'
    if marker.is_file():
        try:
            info = json.loads(marker.read_text(encoding='utf-8'))
            if info.get('size') == st.st_size and info.get('mtime_ns') == st.st_mtime_ns:
                mod_root = dest / info['mod_root'] if info.get('mod_root') else dest
                if (mod_root / 'mod.json').is_file():
                    return mod_root
        except (OSError, ValueError, KeyError):
            pass

    log(f'Built-in content: extracting {zip_path.name} (once)...')
    tmp = Path(extract_root) / f'.extracting-{zip_path.stem}-{tag}'
    if tmp.exists():
        shutil.rmtree(tmp, ignore_errors=True)
    tmp.mkdir(parents=True, exist_ok=True)
    with zipfile.ZipFile(zip_path) as z:
        candidates = [i for i in z.infolist() if Path(i.filename).name == 'mod.json']
        if len(candidates) != 1:
            raise ValueError(f'{zip_path.name}: expected one mod.json')
        manifest_rel = candidates[0].filename
        prefix = Path(manifest_rel).parent.as_posix()
        prefix = '' if prefix == '.' else prefix
        for item in z.infolist():
            if item.is_dir():
                continue
            rel = item.filename.rstrip('/')
            safe_path(rel)
            out_file = under(tmp, rel)
            out_file.parent.mkdir(parents=True, exist_ok=True)
            with z.open(item, 'r') as src, open(out_file, 'wb') as dst:
                while True:
                    chunk = src.read(1 << 20)
                    if not chunk:
                        break
                    dst.write(chunk)
    marker_tmp = tmp / '.extracted.json'
    marker_tmp.write_text(json.dumps({
        'size': st.st_size,
        'mtime_ns': st.st_mtime_ns,
        'mod_root': prefix,
    }), encoding='utf-8')
    if dest.exists():
        shutil.rmtree(dest, ignore_errors=True)
    os.replace(tmp, dest)
    mod_root = dest / prefix if prefix else dest
    log(f'Built-in content: extracted {zip_path.name}')
    return mod_root


def _write_file_map(target, replacements):
    records = []
    seen = set()
    for relative, source in replacements:
        key = relative.casefold()
        if key in seen:
            raise ValueError(f'Duplicate file map entry: {relative}')
        seen.add(key)
        a = relative.encode('utf-8')
        b = str(source).encode('utf-8')
        if not 0 < len(a) < 1024 or not 0 < len(b) < 4096 or b'\0' in a + b:
            raise ValueError(f'Mod file path exceeds engine limits: {relative}')
        records.append(struct.pack('<II', len(a), len(b)) + a + b)
    replace_bytes(target, b'BBFILE01' + struct.pack('<I', len(records)) + b''.join(records))


def load_pack(data, title_id, env, log=print):
    """If the built-in content pack is downloaded and enabled, extract and parse its operations.

    Returns None when disabled/missing, else a dict with zip_path, mod_root, manifest, file_ops,
    archive_groups.
    """
    if env.get('BB_BUILTIN_CONTENT', '1') == '0':
        return None
    name = PACKAGES.get(title_id)
    if not name or not components.present(name, root(data)):
        return None

    rel, _size, _sha = components.COMPONENTS[name][0]
    zip_path = root(data) / rel
    mod_root = extract_pack(zip_path, root(data) / 'content' / 'packs' / 'extracted', log=log)
    manifest = json.loads((mod_root / 'mod.json').read_text(encoding='utf-8'))
    ops = list(manifest.get('operations', []))
    if not ops and manifest.get('variants'):
        ops = list(manifest['variants'][0].get('operations', []))

    file_ops = []
    archive_groups = {}
    for op in ops:
        kind = op.get('kind')
        if kind == 'game_file':
            target = op['target']
            safe_path(target)
            src = under(mod_root, op['payload'])
            if not src.is_file():
                raise ValueError(f'Built-in content missing payload {op["payload"]}')
            file_ops.append((target, src.resolve()))
        elif kind == 'archive_asset':
            archive_groups.setdefault(op['archive'], []).append(op)

    return {
        'zip_path': zip_path,
        'mod_root': mod_root,
        'manifest': manifest,
        'file_ops': file_ops,
        'archive_groups': archive_groups,
    }


def prepare_file_map(pack, out, log=print):
    """Write BBFILE01 file map (and archive plan for track_content) before archive builders run."""
    if not pack:
        return None, None
    out_dir = Path(out) / 'builtin_content'
    out_dir.mkdir(parents=True, exist_ok=True)
    file_map_path = None
    if pack['file_ops']:
        file_map_path = out_dir / 'file_map.bin'
        _write_file_map(file_map_path, pack['file_ops'])
        log(f'Built-in content: mapped {len(pack["file_ops"])} file(s) from '
            f'{pack["manifest"].get("name", pack["zip_path"].name)}')
    plan_path = None
    if pack['archive_groups']:
        records = [
            {'folder': str(pack['mod_root']), 'operation': op}
            for items in pack['archive_groups'].values()
            for op in items
        ]
        plan_path = out_dir / 'archive_plan.json'
        plan_path.write_text(json.dumps(records), encoding='utf-8')
    return file_map_path, plan_path


def prepare_archive_patches(pack, game, out, base_patches, log=print):
    """Compose archive_asset patches onto base_patches."""
    made = dict(base_patches)
    if not pack or not pack['archive_groups']:
        return made
    out_dir = Path(out) / 'builtin_content'
    out_dir.mkdir(parents=True, exist_ok=True)
    for arc_name, items in pack['archive_groups'].items():
        path = Path(game) / 'archives' / arc_name
        if not path.is_file():
            continue
        guest = f'/app0/archives/{arc_name}'
        base_patch = made.get(guest)
        target = out_dir / (sha_bytes(guest.encode()) + '.bbpatch')
        stamp_file = out_dir / (sha_bytes(guest.encode()) + '.stamp.json')
        st = path.stat()
        stamp = {
            'pack': pack['zip_path'].name,
            'archive': [st.st_size, st.st_mtime_ns],
            'base': hashlib.sha256(Path(base_patch).read_bytes()).hexdigest() if base_patch else None,
            'count': len(items),
        }
        try:
            if target.is_file() and json.loads(stamp_file.read_text(encoding='utf-8')) == stamp:
                made[guest] = target
                continue
        except (OSError, ValueError):
            pass
        archive = Archive(path)
        entries = {}
        try:
            for op in items:
                entry = archive.files[op['index']]
                if entry['path'] != op['asset']:
                    raise ValueError(f'Built-in content archive asset mismatch: {op["asset"]}')
                entries[op['index']] = payload_bytes(op, pack['mod_root'], archive.extract(entry))
        finally:
            archive.data.close()
            archive._file.close()
        archive_patch.write_entries_patch(target, path, guest, entries, base_patch)
        stamp_file.write_text(json.dumps(stamp), encoding='utf-8')
        made[guest] = target
        log(f'Built-in content: patched {len(entries)} entry/entries in {arc_name}')
    return made


def prepare_for_launch(game, out, data, title_id, env, base_patches, log=print):
    """Convenience wrapper combining load_pack, prepare_file_map, and prepare_archive_patches."""
    pack = load_pack(data, title_id, env, log=log)
    if not pack:
        return None, dict(base_patches)
    file_map_path, _plan_path = prepare_file_map(pack, out, log=log)
    made = prepare_archive_patches(pack, game, out, base_patches, log=log)
    return file_map_path, made
