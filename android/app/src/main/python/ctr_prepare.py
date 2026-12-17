# SPDX-License-Identifier: GPL-2.0-or-later
"""What run.py does before it starts the game, inside the Android app: one Python process, no
subprocesses. The engine's own scripts (assets/engine, unpacked by the launcher) do the work.

prepare() checks and links the game once per dump; launch_environment() compiles the patches chosen
in the settings and returns the environment and arguments for the game process.
"""
import contextlib
import importlib
import io
import json
import os
from pathlib import Path
import sys

MODULES = ['libc.prx', 'libSceFios2.prx', 'libSceNpToolkit2.prx']
PREPARED_VERSION = 1  # raised when an app update needs the game linked again


class PrepareError(Exception):
    """A message for the player."""


def _engine(engine):
    """The engine's modules, imported from the unpacked assets."""
    engine = Path(engine)
    for folder in (engine, engine / 'scripts', engine / 'tools'):
        if str(folder) not in sys.path:
            sys.path.insert(0, str(folder))
    return engine


def _module(name):
    return importlib.import_module(name)


def _fingerprint(game, engine):
    """Changes with the game's executables and the app's scripts."""
    parts = [str(PREPARED_VERSION), str(game)]
    for name in ('eboot.bin', 'sce_sys/param.sfo', *(f'sce_module/{m}' for m in MODULES)):
        path = game / name
        if path.is_file():
            info = path.stat()
            parts.append(f'{name}:{info.st_size}:{int(info.st_mtime)}')
    parts.append((engine / '.version').read_text() if (engine / '.version').is_file() else '')
    return '|'.join(parts)


def find_game(folder):
    """The folder with eboot.bin: the chosen one, or the only CUSA folder inside it."""
    folder = Path(folder)
    if (folder / 'eboot.bin').is_file():
        return str(folder)
    try:
        inside = [p for p in sorted(folder.iterdir()) if p.is_dir() and (p / 'eboot.bin').is_file()]
    except OSError:
        inside = []
    return str(inside[0]) if len(inside) == 1 else ''


def describe(engine, folder):
    """'TITLE_ID version' of a game folder, '' when it is not one."""
    _engine(engine)
    try:
        info = _module('game_check').sfo_info(Path(folder))
    except (OSError, ValueError, KeyError, IndexError):
        return ''
    return f"{info.get('TITLE_ID', '')} {info.get('APP_VER', '')}".strip()


def prepare(engine, data, work, game, report=None):
    """Checks the dump and links the game's modules into work/boot-linked.bin. Returns the log."""
    engine, data, work, game = _engine(engine), Path(data), Path(work), Path(game)
    say = report.say if report is not None else (lambda text: None)  # Launch.Reporter
    if not (game / 'eboot.bin').is_file():
        raise PrepareError('There is no eboot.bin in this folder. Choose the folder of your decrypted game dump.')
    work.mkdir(parents=True, exist_ok=True)
    stamp = work / 'prepared.json'
    wanted = _fingerprint(game, engine)
    try:
        if json.loads(stamp.read_text())['fingerprint'] == wanted and (work / 'boot-linked.bin').is_file():
            return 'Already prepared.'
    except (OSError, ValueError, KeyError):
        pass
    stamp.unlink(missing_ok=True)
    log = io.StringIO()
    with contextlib.redirect_stdout(log), contextlib.redirect_stderr(log):
        try:
            check = _module('game_check')
            say('Checking the game files')
            found = check.problem(game)
            if found:
                raise PrepareError('These game files cannot be used: ' + check.explain(*found))
            say('Reading the game')
            _module('prepare').prepare(game, work)
            say('Linking the system libraries')
            _module('link_libc').link(game, work)
            _module('link_modules').link(game, work, MODULES)
            say('Naming the imports')
            names = _module('gen_import_names')
            link = json.loads((work / 'link.json').read_text())
            known = names.aerolib_names(engine / 'out' / 'aerolib.inl')
            lines = names.generate(link['unresolved_imports'], known)
            (work / 'import_names.txt').write_text('# NID library symbol\n' + '\n'.join(lines) + '\n')
        except PrepareError:
            raise
        except SystemExit as error:
            raise PrepareError(f'Preparing the game failed: {error.code}\n{log.getvalue()[-1500:]}') from error
        except Exception as error:  # the scripts' errors name the file and the reason
            raise PrepareError(f'Preparing the game failed: {error}\n{log.getvalue()[-1500:]}') from error
    stamp.write_text(json.dumps({'fingerprint': wanted}))
    return log.getvalue()


def launch_environment(engine, data, work, game, app_version):
    """JSON {'env': {...}, 'args': [...]} for GameActivity, with the settings' patches compiled."""
    engine, data, work, game = _engine(engine), Path(data), Path(work), Path(game)
    config = data / 'bbport.ini'
    run = _module('run')
    log = io.StringIO()
    env = {}
    with contextlib.redirect_stdout(log), contextlib.redirect_stderr(log):
        try:
            os.environ.setdefault('BB_NEO', '0')
            _module('content_profile').prepare(game, work, 'full', data / 'dlc')
            env['BB_NEO'] = '0'
            run.apply_render_res(env, config)
            patches = _module('patches')
            title_id, _, version = (describe(engine, game) or 'CUSA13795 01.21').partition(' ')
            settings = patches.read_settings(config)
            elf = (work / 'eboot.elf').read_bytes()
            found = patches.external_patches(engine / 'patches', version, title_id)
            writes = patches.compile_external(
                patches.external_selection(found, data / 'patches.json', settings) + patches.render_patches(settings),
                patches.eboot_segments(elf), elf)
            patches.write_blob(work, writes)
        except SystemExit as error:
            raise PrepareError(f'Applying the settings failed: {error.code}\n{log.getvalue()[-1500:]}') from error
        except Exception as error:
            raise PrepareError(f'Applying the settings failed: {error}\n{log.getvalue()[-1500:]}') from error
    user = data / 'user'
    user.mkdir(parents=True, exist_ok=True)
    fast = run.ini_has(config, 'patch_60fps=1') or run.ini_has(config, 'fps_limit=0')
    env.update({
        'BB_CONFIG': str(config),
        'BB_DATA_DIR': str(data),
        'BB_GPU_USER_DIR': str(user),
        'BB_PRESENT_MODE': run.ini_value(config, 'present_mode') or 'Mailbox',
        # The game's own limiter paces frames with the 60 FPS patch (run.py).
        'BB_VBLANK_HZ': '480' if fast else '60',
        'BB_FULLSCREEN': '1',
        # The memory model run.py uses on macOS and Windows.
        'BB_PREUPLOAD': '1', 'BB_GUEST_IN_PLACE': '0', 'BB_UFFD': '0', 'BB_COPY_GPU_BUFFERS': '1',
        'BB_GPU_WRITE_TWINS': '1', 'BB_GPU_WRITE_TWINS_MAX': '65536',
        'BB_ONLINE': '0', 'BB_USER_NAME': run.ini_value(config, 'user_name') or run.OFFLINE_NAME,
        'TMPDIR': str(work),
    })
    args = [str(work / 'boot-linked.bin'), '--import-names', str(work / 'import_names.txt'),
            '--content-profile', str(work / 'content.bin'), '--patches', str(work / 'patches.bin'),
            '--app0', str(game), '--user', str(user), '--timeout', '0']
    return json.dumps({'env': {k: str(v) for k, v in env.items()}, 'args': args,
                       'log': f'CTR Nitro-Fueled for Android {app_version}\n{log.getvalue()}'})
