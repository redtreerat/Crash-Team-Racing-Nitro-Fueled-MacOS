"""Online item-box rules from the RyuNET server: the power-up odds and cooldowns, applied to a copy
of the game's looseData/systemData.igz (the newest copy is in update2.pak and any mod updateN.pak).
"""
import hashlib
import json
import re
import struct
from pathlib import Path

import archive_patch
from archive_reader import Archive
from igz_file import Igz
from mod_file_paths import resolve, file_stamp

ARCHIVE = 'update2.pak'
ENTRY = 'loosedata/systemdata.igz'
OFFLINE, ONLINE, COOLDOWNS, NAMES = 0x10, 0x18, 0x20, 0x88
SINGLE_RACE, STEAL_THE_BACON, BATTLE = 1, 12, 9
POSITIONS = 8
EMPTY = 0xFFFFFFFF


class Tables:
    """The power-up tables of one systemData.igz (its data section, read in place)."""

    def __init__(self, blob):
        self.igz = Igz(blob)
        self.base = self.igz.sections[1][1]
        found = [off for off, kind in self.igz.objects() if kind == 'CPowerUpData']
        if len(found) != 1:
            raise ValueError('systemData.igz: no single CPowerUpData')
        self.data = found[0]
        self.pointers = set(self.igz.sites['ROFS'])
        self.text = set(self.igz.sites['RSTT'])
        names = self.hash_table(self.ref(self.data + NAMES), 8)
        self.names = {key: self.igz.strings[self.igz.u64(at)] for key, at in names.items() if at in self.text}
        self.keys = {name: key for key, name in self.names.items()}

    def ref(self, at):
        if at not in self.pointers:
            raise ValueError(f'systemData.igz: no reference at {at:#x}')
        return self.igz.u64(at)

    def hash_table(self, table, step=None):
        values, keys = self.ref(table + 0x18), self.ref(table + 0x28)
        count = self.igz.u32(table + 0x20) // 4
        step = step or self.igz.u32(table + 0x10) // count
        out = {}
        for i in range(count):
            key = self.igz.u32(keys + 4 * i)
            if key != EMPTY:
                out[key] = values + step * i
        return out

    def weight_lists(self):
        out = {}
        for mode, at in self.hash_table(self.ref(self.data + ONLINE), 8).items():
            if at not in self.pointers:
                continue
            lst = self.igz.u64(at)
            items = self.ref(lst + 0x20)
            out[mode] = [self.ref(items + 8 * i) for i in range(self.igz.u32(lst + 0x10))]
        return out

    def weights(self, table):
        return {self.names.get(k, str(k)): at for k, at in self.hash_table(table, 4).items()}

    def free_slot(self, table, taken=()):
        values, keys = self.ref(table + 0x18), self.ref(table + 0x28)
        for i in range(self.igz.u32(table + 0x20) // 4):
            if self.igz.u32(keys + 4 * i) == EMPTY and keys + 4 * i not in taken:
                return keys + 4 * i, values + 4 * i
        return None

    def cooldowns(self):
        return {self.names.get(k, str(k)): at for k, at in self.hash_table(self.ref(self.data + COOLDOWNS), 4).items()}

    def f32(self, at):
        return struct.unpack_from('<f', self.igz.data, at)[0]

    def sections(self):
        lists = self.weight_lists()
        if len(lists.get(SINGLE_RACE, [])) != POSITIONS:
            raise ValueError('systemData.igz: the online race has no table per position')
        return {'race': lists[SINGLE_RACE], 'battle': lists.get(BATTLE, [])[:1],
                'bacon': lists.get(STEAL_THE_BACON, [])[:1]}


def entry_of(archive):
    entry = next((f for f in archive.files if f['path'].lower() == ENTRY), None)
    if entry is None:
        raise ValueError(f'{ARCHIVE} has no {ENTRY}')
    return entry


def read_rules(blob):
    t = Tables(blob)
    rules = {}
    for section, tables in t.sections().items():
        values = [{name: round(t.f32(at), 4) for name, at in sorted(t.weights(table).items())} for table in tables]
        rules[section] = values if section == 'race' else (values[0] if values else {})
    rules['cooldowns'] = {name: round(t.f32(at), 4) for name, at in sorted(t.cooldowns().items())}
    rules['sha256'] = hashlib.sha256(blob).hexdigest()
    return rules


def number(value):
    value = float(value)
    if not value == value or value < 0 or value > 1e6:
        raise ValueError(f'{value} is not a weight')
    return value


def apply(blob, rules):
    t = Tables(blob)
    data = bytearray(blob)
    notes = []

    def put(at, value, fmt='<f'):
        struct.pack_into(fmt, data, t.base + at, value)

    for section, tables in t.sections().items():
        wanted = rules.get(section)
        if wanted is None:
            continue
        wanted = wanted if section == 'race' else [wanted]
        if not isinstance(wanted, list) or len(wanted) > len(tables):
            raise ValueError(f'items: "{section}" has {len(wanted)} tables, the game {len(tables)}')
        for position, (table, values) in enumerate(zip(tables, wanted), 1):
            slots = t.weights(table)
            where = f'position {position}' if section == 'race' else section
            added = []
            for name, value in (values or {}).items():
                if name in slots:
                    put(slots[name], number(value))
                    continue
                weight = number(value)
                if weight == 0:
                    continue
                slot = t.free_slot(table, added) if name in t.keys else None
                if slot is None:
                    notes.append(f'{name} cannot be added to the {where} table')
                    continue
                key_at, value_at = slot
                put(key_at, t.keys[name], '<I')
                put(value_at, weight)
                added.append(key_at)
            if added:
                count = t.igz.u32(table + 0x30) + len(added)
                put(table + 0x30, count, '<I')
                notes.append(f'{len(added)} item(s) added to the {where} table (experimental)')
    slots = t.cooldowns()
    for name, value in (rules.get('cooldowns') or {}).items():
        if name in slots:
            put(slots[name], number(value))
        else:
            notes.append(f'{name} has no cooldown in this game')
    writes = rules.get('writes') or []
    if writes:
        digest = hashlib.sha256(blob).hexdigest()
        size = len(t.igz.data)
        for write in writes:
            if write.get('sha256') != digest:
                notes.append(f'write at {write.get("offset")} made for another systemData.igz: skipped')
                continue
            offset = int(write['offset'])
            if not 0 <= offset <= size - 4 or offset % 4:
                raise ValueError(f'items: write offset {offset} outside the data')
            if 'f32' in write:
                put(offset, float(write['f32']))
            else:
                put(offset, int(write['u32']) & 0xFFFFFFFF, '<I')
    return bytes(data), notes


UPDATE = re.compile(r'update(\d*)\.pak\Z', re.I)


def loaded_copies(game):
    from mod_file_paths import records
    found = {}
    for path in sorted((Path(game) / 'archives').glob('*.pak')):
        m = UPDATE.match(path.name)
        if m and int(m.group(1) or 1) >= 2:
            found[path.name] = resolve(path)
    source, files = records()
    if source is not None:
        for relative, host in files.items():
            name = relative.split('/', 1)[1] if relative.lower().startswith('archives/') else ''
            m = UPDATE.match(name)
            if m and '/' not in name and int(m.group(1) or 1) >= 2:
                found = {k: v for k, v in found.items() if k.lower() != name.lower()}
                found[name] = Path(host)
    return found


def current(archive, path, entry, base_patch):
    replaced = archive_patch.replaced_entry(path, len(archive.files), entry['index'], base_patch)
    return replaced if replaced is not None else bytes(archive.extract(entry))


def prepare(game, out, rules, base, log=print):
    folder = Path(out) / 'item_rules'
    if not rules:
        from cache_cleanup import discard_files
        discard_files(folder, [*folder.glob('*.bbpatch'), *folder.glob('*.stamp.json')], log)
        return {}
    made = {}
    digest = hashlib.sha256(json.dumps(rules, sort_keys=True).encode()).hexdigest()
    for name, path in loaded_copies(game).items():
        if not path.is_file():
            continue
        guest = f'/app0/archives/{name}'
        target = folder / (Path(name).stem.lower() + '.bbpatch')
        base_patch = base.get(guest)
        stamp = {'code': hashlib.sha256(Path(__file__).read_bytes()).hexdigest(),
                 'archive': file_stamp(path), 'rules': digest,
                 'base': hashlib.sha256(Path(base_patch).read_bytes()).hexdigest() if base_patch else None}
        stamp_file = folder / (Path(name).stem.lower() + '.stamp.json')
        try:
            if json.loads(stamp_file.read_text(encoding='utf-8')) == stamp and target.is_file():
                made[guest] = target
                continue
        except (OSError, ValueError):
            pass
        archive = Archive(path)
        try:
            entry = next((f for f in archive.files if f['path'].lower() == ENTRY), None)
            if entry is None:
                continue
            changed, notes = apply(current(archive, path, entry, base_patch), rules)
            index = entry['index']
        finally:
            archive.data.close()
            archive._file.close()
        for note in notes:
            log(f'Item rules: {note}')
        if name.lower() != ARCHIVE:
            log(f"Item rules: also in {name} (a mod's copy of systemData.igz)")
        folder.mkdir(parents=True, exist_ok=True)
        archive_patch.write_entries_patch(target, path, guest, {index: changed}, base_patch, override={index})
        stamp_file.write_text(json.dumps(stamp), encoding='utf-8')
        made[guest] = target
    from cache_cleanup import discard_files
    active = set(made.values())
    stale = [p for p in folder.glob('*.bbpatch') if p not in active]
    discard_files(folder, [*stale, *(p.with_suffix('.stamp.json') for p in stale)], log)
    return made


def with_rules(game, out, rules, archives, log=print):
    base = {archive_patch.read(p)[1]: Path(p) for p in archives.split('|') if p}
    base.update(prepare(game, out, rules, base, log=log))
    return '|'.join(str(p) for p in base.values())


def main():
    import argparse
    import sys
    p = argparse.ArgumentParser(description='Print the game\'s item rules, or apply rules and print BB_ARCHIVE_PATCHES.')
    p.add_argument('game')
    p.add_argument('--apply', type=Path, metavar='RULES_JSON')
    p.add_argument('--out', type=Path)
    p.add_argument('--archive-patches', default='')
    args = p.parse_args()
    if args.apply:
        rules = json.loads(args.apply.read_text(encoding='utf-8'))
        print(with_rules(args.game, args.out, rules, args.archive_patches,
                         log=lambda m: print(m, file=sys.stderr)))
        return
    archive = Archive(resolve(Path(args.game) / 'archives' / ARCHIVE))
    try:
        json.dump(read_rules(bytes(archive.extract(entry_of(archive)))), sys.stdout, indent=1, ensure_ascii=False)
    finally:
        archive.data.close()
        archive._file.close()


if __name__ == '__main__':
    main()
