#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""SacredFire on Windows and macOS: the counterpart of run.sh. Prepares the game image and starts
sacredfire / sacredfire.exe.

Same environment variables as run.sh (BB_GAME_DIR, BB_DATA_DIR, BB_USER_DIR, BB_CONFIG, BB_NEO,
BB_FPS, BB_MODS_*, BB_PATCHES_*, BB_CLEAR_SHADER_CACHE, BB_SAVE_LOG, ...). Extra arguments go to
sacredfire. The in-game restart ends the game with RESTART_CODE and this script starts it
again (BB_RESTART_EXIT_CODE); `--after PID` (the older BB_RESTART_COMMAND way) waits for the
previous process to end first.
Works from the MSYS2 CLANG64 Python, a python.org Python, or macOS Python 3.
"""
import ctypes
import hashlib
import hmac
import json
import os
from pathlib import Path
import re
import secrets
import shutil
import subprocess
import sys
import threading
import time

PORT = Path(__file__).resolve().parent
TITLE_ID = 'CUSA13795'
APP_VERSION = '01.21'
RESTART_CODE = 75  # the game asks to be started again (in-game "Apply and restart")
LOG = None  # last_run.log (or BB_SAVE_LOG's file): everything this launch prints
IS_WINDOWS = sys.platform == 'win32'
IS_MACOS = sys.platform == 'darwin'


def fail(message, code=1):
    print(message, file=sys.stderr)
    if LOG:
        LOG.write(message + '\n')
        LOG.flush()
    sys.exit(code)


def wait_for(pid):
    if IS_WINDOWS:
        kernel32 = ctypes.windll.kernel32
        SYNCHRONIZE = 0x00100000
        handle = kernel32.OpenProcess(SYNCHRONIZE, False, pid)
        if handle:
            kernel32.WaitForSingleObject(handle, 30000)
            kernel32.CloseHandle(handle)
    else:
        deadline = time.monotonic() + 30.0
        while time.monotonic() < deadline:
            try:
                os.kill(pid, 0)
            except OSError:
                break
            time.sleep(0.05)


def no_console():
    """Started without a console: console programs must not open their own window on Windows."""
    if not IS_WINDOWS:
        return 0
    return 0 if ctypes.windll.kernel32.GetConsoleWindow() else subprocess.CREATE_NO_WINDOW


def parse_cpu_features(output):
    """Instruction sets `sacredfire.exe --cpu-features` reports missing ([] when complete)."""
    for line in output.splitlines():
        if line.startswith('CPU: missing '):
            return [name.strip() for name in line[len('CPU: missing '):].split(',') if name.strip()]
    return []


def isa_rewrite_wanted(missing, env):
    """BB_ISA_REWRITE=1 forces the ISA rewrite table, 0 disables it; otherwise the CPU decides."""
    policy = env.get('BB_ISA_REWRITE')
    if policy in ('0', '1'):
        return policy == '1'
    return bool(missing)


def emit(text):
    sys.stdout.write(text)
    sys.stdout.flush()
    if LOG:
        LOG.write(text)
        LOG.flush()


def say(message):
    emit(message + '\n')


def run_python(script, *args, capture=False, check=True):
    # -B: never write __pycache__ into read-only/signed .app bundles.
    # -X utf8: the embeddable Python of the portable package ignores PYTHONUTF8, and the scripts
    # print the game's title (with its trademark sign) to a pipe.
    command = [sys.executable, '-B', '-X', 'utf8', str(PORT / script), *map(str, args)]
    result = subprocess.run(command, stdin=subprocess.DEVNULL, stdout=subprocess.PIPE,
                            stderr=None if capture else subprocess.STDOUT, text=True,
                            encoding='utf-8', errors='replace', creationflags=no_console())
    if not capture and result.stdout:
        emit(result.stdout)
    if check and result.returncode:
        sys.exit(result.returncode)
    return result if capture else None


def is_arm64_macho(path):
    try:
        hdr = Path(path).read_bytes()[:8]
        if len(hdr) >= 8 and hdr[:4] == b'\xcf\xfa\xed\xfe':
            return int.from_bytes(hdr[4:8], 'little') == 0x0100000c
    except OSError:
        pass
    return False


def is_rosetta_translated():
    if not IS_MACOS:
        return False
    try:
        res = subprocess.run(['/usr/sbin/sysctl', '-n', 'sysctl.proc_translated'],
                             stdin=subprocess.DEVNULL, stdout=subprocess.PIPE,
                             stderr=subprocess.DEVNULL, text=True)
        return res.returncode == 0 and res.stdout.strip() == '1'
    except OSError:
        return False


def find_executable(name):
    """Locate native executable: arm64-only on macOS (zero Rosetta 2), bin/ or out/ on Windows."""
    names = (name,) if IS_WINDOWS else (name.removesuffix('.exe'), name)
    for n in names:
        if IS_MACOS:
            dirs = (
                PORT / 'out' / 'arm64' / n,
                PORT / 'bin' / 'arm64' / n,
                PORT / 'bin' / f'{n}-arm64',
                PORT / 'bin' / n,
                PORT / 'out' / n,
            )
            for candidate in dirs:
                if candidate.is_file() and is_arm64_macho(candidate):
                    return candidate
        else:
            for candidate in (PORT / 'bin' / n, PORT / 'out' / n):
                if candidate.is_file():
                    return candidate
    return None


def ini_has(path, line):
    try:
        return any(l.strip() == line for l in Path(path).read_text(encoding='utf-8', errors='replace').splitlines())
    except OSError:
        return False


def ini_value(path, key):
    try:
        for line in Path(path).read_text(encoding='utf-8', errors='replace').splitlines():
            name, sep, value = line.partition('=')
            if sep and not line.lstrip().startswith('#') and name.strip() == key:
                return value.strip()
    except OSError:
        pass
    return None


# bbport.ini render_res (or a DLSS quality with temporal=dlss) picks the game's rendering path
# (scripts/patches.py render_plan, docs/sacredfire/13-resolution.md): above 1080 and below it the
# PS4 Pro path; the larger GPU heap of native 4K also takes more than the Pro's 5568 MiB of direct
# memory.
def apply_render_res(env, config):
    sys.path.insert(0, str(PORT / 'scripts'))
    try:
        from patches import read_settings, render_plan
    finally:
        sys.path.pop(0)
    plan = render_plan(read_settings(Path(config)))
    if plan is None:
        return
    env['BB_NEO'] = '1' if plan['pro'] else '0'
    if plan['heap'] and int(env.get('BB_DMEM_MB') or 0) < 7168:
        env['BB_DMEM_MB'] = '7168'
    path = 'PS4 Pro' if plan['pro'] else 'base PS4'
    say(f'Internal resolution: {plan["label"]} ({path} rendering path)')


def uw_disabled(game, config):
    """Fallback when the ultrawide helpers are absent: 16:9, nothing to do."""
    from types import SimpleNamespace
    return SimpleNamespace(enabled=False, game=Path(game), config=str(config),
                           render_config=str(config))


def uw_aspect(config):
    """bbport.ini aspect_ratio ('16:9' when unset)."""
    try:
        for line in Path(config).read_text(encoding='utf-8', errors='replace').splitlines():
            key, sep, value = line.partition('=')
            if sep and key.strip() == 'aspect_ratio':
                return value.strip()
    except OSError:
        pass
    return '16:9'


def uw_prepare_native(port, data, env, game, config):
    """v0.3 native ultrawide dispatch (Settings > Display > Aspect ratio).

    bbport.ini aspect_ratio=16:9|21:9|32:9 drives scripts/ultrawide_dispatch.py;
    a legacy patches.json toggle still applies when the aspect is 16:9/unset.
    Missing helpers mean 16:9 (never a fatal error for normal launches).
    """
    sys.path.insert(0, str(Path(port) / 'scripts'))
    try:
        from ultrawide_dispatch import prepare as dispatch_prepare
    except Exception as error:
        print(f'Ultrawide: helpers not available ({error}); running 16:9', flush=True)
        return uw_disabled(game, config)
    try:
        return dispatch_prepare(Path(port), Path(data), env, Path(game), str(config))
    finally:
        try:
            sys.path.remove(str(Path(port) / 'scripts'))
        except ValueError:
            pass


def uw_refresh_native(mode, env, config):
    try:
        sys.path.insert(0, str(PORT / 'scripts'))
        from ultrawide_dispatch import refresh as dispatch_refresh
        return dispatch_refresh(mode, env, config)
    except Exception as error:
        if getattr(mode, 'enabled', False):
            raise
        print(f'Ultrawide refresh skipped: {error}', flush=True)
    finally:
        try:
            sys.path.remove(str(PORT / 'scripts'))
        except ValueError:
            pass


def uw_shaders_native(mode, user_dir, out):
    try:
        sys.path.insert(0, str(PORT / 'scripts'))
        from ultrawide_dispatch import shaders as dispatch_shaders
        return dispatch_shaders(mode, user_dir, out)
    except Exception as error:
        if getattr(mode, 'enabled', False):
            raise
        print(f'Ultrawide shaders skipped: {error}', flush=True)
    finally:
        try:
            sys.path.remove(str(PORT / 'scripts'))
        except ValueError:
            pass


# Short names match the v1.0 external installer hook so its rewrite() can still
# strip and re-apply cleanly on a v0.3 tree (backward compatibility).
uw_prepare = uw_prepare_native
uw_refresh = uw_refresh_native
uw_shaders = uw_shaders_native


# RyuNET online play (ported from Ryu7w7/OCTR-NitroFueled-PC): connects to octr.ryu7w7.xyz
# (or a custom RyuNET server), registers/proves the player's nickname key, syncs clock offset
# and server settings, and writes host_overrides.json for the C runtime.
OCTR_CLIENT_VERSION = '0.9.7'
RESERVED_NICKS = {'ryupc', 'ryunet', 'player', 'jugador', 'guest'}
OFFLINE_NAME = 'Player'
SERVER_CLOCK_OFFSET = 0
CLOCK = threading.local()
SERVER_STAMPS = False
HTTPS_PORT = 443
HTTPS_FAILED = set()
MACHINE = None


def nick_ok(name):
    return (3 <= len(name) <= 16 and all(c.isascii() and (c.isalnum() or c in '_-') for c in name)
            and name.lower() not in RESERVED_NICKS)


def key_store():
    # Under RecompLauncher, keep all online identity files strictly inside {data}
    # (never write outside {install} and {data}).
    if os.environ.get('RECOMPLAUNCHER') == '1' or os.environ.get('RECOMPLAUNCHER_DATA'):
        return None
    if os.name == 'nt':
        base = os.environ.get('APPDATA')
        return Path(base) / 'CTR-NitroFueled-PC' if base else None
    if IS_MACOS:
        home = os.environ.get('HOME') or os.path.expanduser('~')
        return Path(home) / 'Library' / 'Application Support' / 'CTR-NitroFueled-Mac' if home else None
    base = os.environ.get('XDG_DATA_HOME') or (os.path.join(os.path.expanduser('~'), '.local', 'share')
                                               if os.environ.get('HOME') else None)
    return Path(base) / 'CTR-NitroFueled-PC' if base else None


def valid_key(k):
    return len(k) == 64 and all(c in '0123456789abcdef' for c in k)


def known_keys():
    store = key_store()
    try:
        lines = (store / 'ryunet_online_keys.txt').read_text(encoding='ascii', errors='replace').split()
    except (OSError, TypeError):
        return []
    keys = []
    for k in (line.strip().lower() for line in lines):
        if valid_key(k) and k not in keys:
            keys.append(k)
    return keys


def remember_key(key):
    store = key_store()
    if not store or not valid_key(key) or key in known_keys():
        return
    try:
        store.mkdir(parents=True, exist_ok=True)
        with open(store / 'ryunet_online_keys.txt', 'a', encoding='ascii') as f:
            f.write(key + '\n')
    except OSError:
        pass


def use_key(data, key):
    """Switch this installation's ryunet_online.key to an already-known valid key."""
    key = (key or '').strip().lower()
    if not valid_key(key):
        return False
    path = Path(data) / 'ryunet_online.key'
    store = key_store()
    backup = store / 'ryunet_online.key' if store else None
    try:
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_text(key + '\n', encoding='ascii')
        if backup and backup.resolve() != path.resolve():
            backup.parent.mkdir(parents=True, exist_ok=True)
            backup.write_text(key + '\n', encoding='ascii')
        remember_key(key)
        return True
    except OSError:
        return False


def online_key(data):
    path = Path(data) / 'ryunet_online.key'
    store = key_store()
    backup = store / 'ryunet_online.key' if store else None

    def read(p):
        try:
            k = p.read_text(encoding='ascii', errors='replace').strip().lower() if p else ''
        except OSError:
            return ''
        return k if valid_key(k) else ''

    key = read(path) or read(backup) or secrets.token_hex(32)
    if read(path) != key:
        try:
            path.parent.mkdir(parents=True, exist_ok=True)
            path.write_text(key + '\n', encoding='ascii')
        except OSError as e:
            say(f'Could not save the online key ({e}): the nickname cannot be kept for this installation.')
            return ''
    if backup and backup.resolve() != path.resolve() and not read(backup):
        try:
            backup.parent.mkdir(parents=True, exist_ok=True)
            backup.write_text(key + '\n', encoding='ascii')
        except OSError:
            pass
    remember_key(read(backup))
    remember_key(key)
    return key


def server_key(key, host):
    return hmac.new(bytes.fromhex(key), host.strip().lower().encode('utf-8'), hashlib.sha256).hexdigest()


def key_hash(skey):
    return hashlib.sha256(skey.strip().lower().encode('ascii')).hexdigest()


def clock_headers():
    CLOCK.token = secrets.token_hex(8)
    return {'X-RyuNET-Clock': CLOCK.token, 'Cache-Control': 'no-cache'}


def note_server_clock(reply):
    global SERVER_CLOCK_OFFSET, SERVER_STAMPS
    import email.utils
    headers = getattr(reply, 'headers', None)
    if headers is None:
        return
    stamp = (headers.get('X-RyuNET-Time') or '').split()
    if stamp:
        SERVER_STAMPS = True
        if len(stamp) != 2 or not stamp[0].isdigit() or stamp[1] != getattr(CLOCK, 'token', None):
            return
        server = int(stamp[0])
    else:
        if SERVER_STAMPS or headers.get('Age'):
            return
        try:
            server = email.utils.parsedate_to_datetime(headers.get('Date', '')).timestamp()
        except (AttributeError, TypeError, ValueError, IndexError):
            return
    offset = round(server - time.time())
    SERVER_CLOCK_OFFSET = offset if abs(offset) > 5 else 0


def proof_header(khash, method, target):
    ts, nonce = str(int(time.time()) + SERVER_CLOCK_OFFSET), secrets.token_hex(16)
    mac = hmac.new(khash.encode('ascii'), f'{ts}\n{nonce}\n{method}\n{target}'.encode('utf-8'),
                   hashlib.sha256).hexdigest()
    return f'1.{ts}.{nonce}.{mac}'


def machine_header():
    global MACHINE
    if MACHINE is None:
        try:
            scripts_dir = str(PORT / 'scripts')
            if scripts_dir not in sys.path:
                sys.path.insert(0, scripts_dir)
            import machine_id
            MACHINE = machine_id.header()
        except Exception:
            MACHINE = ''
    return MACHINE


def bridge_port(port):
    mapping = os.environ.get('BB_ONLINE_BRIDGE', '')
    if not mapping or not os.environ.get('BB_ONLINE_SERVER_IP'):
        return None
    for part in mapping.split(',')[1:]:
        server_port, _, local = part.partition(':')
        if server_port.strip() == str(port) and local.strip().isdigit():
            return int(local)
    return None


def ryunet_json(host, port, target, timeout, method='GET', headers=None, body=None, session=None):
    import ipaddress
    import socket
    import urllib.error
    import urllib.request

    class NoRedirect(urllib.request.HTTPRedirectHandler):
        def redirect_request(self, *args, **kwargs):
            return None

    opener = urllib.request.build_opener(NoRedirect)

    def urls():
        local = bridge_port(port)
        if local:
            yield f'http://127.0.0.1:{local}{target}', False
            return
        try:
            ipaddress.ip_address(host)
        except ValueError:
            if host not in HTTPS_FAILED:
                yield f'https://{host}' + (f':{HTTPS_PORT}' if HTTPS_PORT != 443 else '') + target, True
        yield f'http://{host}:{port}{target}', False
        try:
            address = socket.gethostbyname(host)
            if address != host:
                yield f'http://{address}:{port}{target}', False
        except OSError:
            pass

    failure = OSError(f'{host}: no answer')
    for url, secure in urls():
        name = url.split('/')[2]
        req_headers = {
            **(headers(method, target) if headers else {}),
            **clock_headers(),
            **({'X-RyuNET-Machine': machine_header()} if machine_header() else {}),
            **({'Content-Type': 'application/json'} if body is not None else {}),
        }
        request = urllib.request.Request(
            url, method=method,
            data=body if body is not None else (b'' if method == 'POST' else None),
            headers=req_headers,
        )
        try:
            response = session.open(request, timeout, opener) if session else opener.open(request, timeout=timeout)
            with response as reply:
                if 'json' not in (reply.headers.get('Content-Type') or ''):
                    failure = OSError(f'{name}: answered by something on the way, not the server')
                    HTTPS_FAILED.update([host] if secure else [])
                    continue
                return json.loads(reply.read(1 << 16)), reply
        except urllib.error.HTTPError as error:
            if secure and 'json' not in (error.headers.get('Content-Type') or ''):
                HTTPS_FAILED.add(host)
                failure = OSError(f'{name}: HTTPS answered {error.code}')
                continue
            if 300 <= error.code < 400:
                failure = OSError(f'{name}: redirected to {error.headers.get("Location")}')
                continue
            raise
        except OSError as error:
            if not secure:
                raise
            HTTPS_FAILED.add(host)
            failure = OSError(f'{name}: HTTPS failed ({error})')
    raise failure


def claim_nick(host, port, name, khash, data=None, own_key=None, session=None):
    import urllib.parse
    q = urllib.parse.urlencode({'name': name})
    try:
        status, _ = ryunet_json(host, port, f'/ryunet/nick?{q}', 4, session=session,
                                headers=lambda m, t: {'X-RyuNET-Proof': proof_header(khash, m, t)})
        if isinstance(status, dict) and status.get('banned'):
            reason = status.get('ban_reason') or status.get('reason') or 'banned on server'
            say(f'WARNING: RyuNET server {host} reports this account/PC is banned ({reason}).')
            return khash
        state = status.get('status') if isinstance(status, dict) else None
        if state == 'yours':
            say(f'Nickname {name}: verified yours on {host}')
            return khash
        if state == 'taken':
            # Check if another saved key on this Mac already owns this nickname.
            for other in known_keys():
                if other == own_key:
                    continue
                other_khash = key_hash(server_key(other, host))
                try:
                    check, _ = ryunet_json(host, port, f'/ryunet/nick?{q}', 4, session=session,
                                           headers=lambda m, t, kh=other_khash: {'X-RyuNET-Proof': proof_header(kh, m, t)})
                    if isinstance(check, dict) and check.get('status') == 'yours':
                        if data is not None and use_key(data, other):
                            say(f'Nickname {name}: recovered from another saved key on this Mac')
                            return other_khash
                except (OSError, ValueError):
                    pass
            linked = bool(status.get('linked')) if isinstance(status, dict) else False
            hint = ('Use "Sign in / Recover Account" in the Online tab, or import your original ryunet_online.key.'
                    if linked else
                    'Choose a different nickname in the Online tab, or import your original ryunet_online.key if you own it on another PC.')
            say(f'WARNING: Nickname "{name}" is ALREADY TAKEN by another account key on {host} (linked={linked}). '
                f'RyuNET will reject login with HTTP 403 (Pit Stop & online multiplayer will not connect). {hint}')
            return khash
        if state in ('reserved', 'invalid'):
            say(f'WARNING: Nickname "{name}" was rejected by {host} (status={state}). Choose another nickname in the Online tab.')
            return khash
        if state != 'free':
            return khash
        claimed, _ = ryunet_json(host, port, f'/ryunet/nick/claim?{q}', 4, method='POST', session=session,
                                 headers=lambda m, t: {'X-RyuNET-Proof': proof_header(khash, m, t),
                                                       'X-RyuNET-Key-Hash': khash})
        say(f'Nickname {name}: {claimed.get("status")} on {host}')
    except (OSError, ValueError) as error:
        say(f'Nickname {name}: could not register it on {host} ({error})')
    return khash


def follow_rename(host, port, name, khash, session=None):
    import urllib.parse
    try:
        status, _ = ryunet_json(host, port, f'/ryunet/nick?{urllib.parse.urlencode({"name": name})}', 4, session=session,
                                headers=lambda m, t: {'X-RyuNET-Proof': proof_header(khash, m, t)})
    except (OSError, ValueError):
        return None
    new = status.get('renamed') if isinstance(status, dict) else None
    return new if isinstance(new, str) and nick_ok(new) else None


def set_ini_line(path, key, value):
    try:
        lines = Path(path).read_text(encoding='utf-8', errors='replace').splitlines()
    except OSError:
        lines = []
    out, done = [], False
    for line in lines:
        if line.partition('=')[0].strip() == key:
            if not done:
                out.append(f'{key}={value}')
                done = True
            continue
        out.append(line)
    if not done:
        out.append(f'{key}={value}')
    Path(path).write_text('\n'.join(out) + '\n', encoding='utf-8')


def server_settings(host, port, session=None):
    try:
        settings, reply = ryunet_json(host, port, '/ryunet/theme', 3, session=session)
    except (OSError, ValueError):
        return {}
    note_server_clock(reply)
    return settings if isinstance(settings, dict) else {}


def setup_online(env, config, data):
    ini_values = {}
    try:
        for line in Path(config).read_text(encoding='utf-8', errors='replace').splitlines():
            k, sep, v = line.partition('=')
            if sep and not k.strip().startswith('#'):
                ini_values[k.strip()] = v.strip()
    except OSError:
        pass

    name = env.get('BB_ONLINE_NAME', ini_values.get('online_name', ini_values.get('user_name', ''))).strip()
    online = env.get('BB_ONLINE', ini_values.get('online', '1' if nick_ok(name) else '0'))
    if online == '1' and not nick_ok(name):
        fail('Online play needs your own nickname: 3 to 16 letters, digits, _ or -, and not a default '
             'name like RyuPC or Player. Set it in the launcher (Online tab) or as online_name= in bbport.ini.')
    env['BB_USER_NAME'] = name or OFFLINE_NAME

    if online != '1':
        env['BB_ONLINE'] = '0'
        return

    env['BB_ONLINE'] = '1'
    env['BB_DATA_DIR'] = str(data)
    env.setdefault('BB_OCTR_VERSION', OCTR_CLIENT_VERSION)
    env.setdefault('BB_ONLINE_CONTENT', 'clean')
    mid = machine_header()
    if mid:
        env.setdefault('BB_MACHINE_ID', mid)

    server = env.get('BB_ONLINE_SERVER', ini_values.get('online_server', 'octr.ryu7w7.xyz')).strip()
    if not server:
        server = 'octr.ryu7w7.xyz'
    host = server
    auth_port = env.get('BB_ONLINE_HTTP_PORT', ini_values.get('online_http_port', '8080')).strip() or '8080'
    if ':' in server and not server.startswith('['):
        h, _, p = server.partition(':')
        if p.isdigit():
            host = h
            auth_port = p

    env['BB_ONLINE_SERVER'] = host
    env['BB_ONLINE_HTTP_PORT'] = auth_port
    env['BB_ONLINE_NAME'] = name

    scripts_dir = str(PORT / 'scripts')
    if scripts_dir not in sys.path:
        sys.path.insert(0, scripts_dir)
    import ryunet_session

    with ryunet_session.Session() as session:
        announced = server_settings(host, auth_port, session=session)
        if SERVER_CLOCK_OFFSET:
            env['BB_ONLINE_CLOCK_OFFSET'] = str(SERVER_CLOCK_OFFSET)
            if abs(SERVER_CLOCK_OFFSET) > 60:
                minutes = round(abs(SERVER_CLOCK_OFFSET) / 60)
                say(f"This Mac's clock is {minutes} min {'behind' if SERVER_CLOCK_OFFSET > 0 else 'ahead of'} "
                    "the server's: online uses the server's time.")
        else:
            env.pop('BB_ONLINE_CLOCK_OFFSET', None)
        key = online_key(data)
        env.pop('BB_ONLINE_KEY', None)
        if key:
            env['BB_ONLINE_KEYHASH'] = key_hash(server_key(key, host))
            renamed = follow_rename(host, auth_port, name, env['BB_ONLINE_KEYHASH'], session=session)
            if renamed and renamed != name:
                say(f'Nickname: {name} is now {renamed} (changed on the site)')
                name = renamed
                env['BB_ONLINE_NAME'] = env['BB_USER_NAME'] = name
                for key_name in ('online_name', 'user_name'):
                    try:
                        set_ini_line(config, key_name, name)
                    except OSError as error:
                        say(f'Nickname: could not save the new one in bbport.ini ({error})')
            env['BB_ONLINE_KEYHASH'] = claim_nick(host, auth_port, name, env['BB_ONLINE_KEYHASH'], data=data, own_key=key, session=session)

    if env.get('BB_ONLINE_INVENTORY', ini_values.get('online_inventory', 'server')).strip().lower() == 'save':
        env['BB_ONLINE_INVENTORY'] = 'save'
    else:
        env.pop('BB_ONLINE_INVENTORY', None)

    for ini_k, env_k in (('online_account_id', 'BB_ONLINE_ACCOUNT_ID'),
                         ('online_port', 'BB_ONLINE_PORT'),
                         ('online_friends', 'BB_ONLINE_FRIENDS'),
                         ('upnp_port', 'BB_UPNP_PORT'),
                         ('party_server', 'BB_PARTY_SERVER')):
        val = env.get(env_k, ini_values.get(ini_k, '')).strip()
        if val:
            env[env_k] = val

    items_id = announced.get('items_id')
    if isinstance(items_id, str) and items_id.isalnum():
        env.setdefault('BB_ITEM_RULES_ID', items_id)

    overrides_file = Path(data) / 'host_overrides.json'
    overrides = {
        "lavender-ps4-auth3.prod.demonware.net": f"http://{host}:{auth_port}",
        "lavender-ps4-auth3.cert.demonware.net": f"http://{host}:{auth_port}",
        "lavender-ps4-auth3.dev.demonware.net":  f"http://{host}:{auth_port}",
        "prod.umbrella.demonware.net": f"http://{host}:{auth_port}",
        "cert.umbrella.demonware.net": f"http://{host}:{auth_port}",
        "dev.umbrella.demonware.net":  f"http://{host}:{auth_port}",
        "prod.uno.demonware.net": f"http://{host}:{auth_port}",
        "cert.uno.demonware.net": f"http://{host}:{auth_port}",
        "dev.uno.demonware.net":  f"http://{host}:{auth_port}",
        "lavender-ps4-lobby.prod.demonware.net": host,
        "lavender-ps4-lobby.cert.demonware.net": host,
        "lavender-ps4-lobby.dev.demonware.net":  host,
        "stun.us.demonware.net": host,
        "stun.eu.demonware.net": host,
        "stun.jp.demonware.net": host,
        "stun.au.demonware.net": host,
        "pipes-prod-glutton.public.aws.demonware.net": f"http://{host}:{auth_port}",
        "objectstore.prod.demonware.net": f"http://{host}:{auth_port}",
        "friends.dev.demonware.net": f"http://{host}:{auth_port}",
    }
    overrides_file.write_text(json.dumps(overrides, indent=2) + '\n', encoding='utf-8')
    say(f'RyuNET Online active -> server {host}:{auth_port}, user {name} (client octr/{env["BB_OCTR_VERSION"]})')


def pump(stream):
    for raw in iter(stream.readline, b''):
        # The game writes CRLF; the log is a text file that adds its own CR.
        emit(raw.decode('utf-8', errors='replace').replace('\r\n', '\n'))


def main():
    args = sys.argv[1:]
    restarted = len(args) >= 2 and args[0] == '--after'
    if restarted:
        wait_for(int(args[1]))
        args = args[2:]
    os.chdir(PORT)  # as run.sh: relative paths are from the port
    env = os.environ
    if IS_MACOS:
        import platform
        if platform.machine() != 'arm64' or is_rosetta_translated():
            fail('Crash Team Racing Nitro-Fueled on macOS requires native Apple Silicon (arm64). '
                 'Rosetta 2 / x86_64 is not supported.')
        env['BB_ARCH'] = 'arm64'
        env.setdefault('PYTHONDONTWRITEBYTECODE', '1')
        env.setdefault('PYTHONNOUSERSITE', '1')
    data = Path(env.get('BB_DATA_DIR', PORT))
    out = data / 'out'
    out.mkdir(parents=True, exist_ok=True)
    env.setdefault('BB_CONFIG', str(data / 'bbport.ini'))
    config = env['BB_CONFIG']
    # A portable package ships bbport.default.ini, so a new version unzipped over an old one keeps
    # the player's bbport.ini.
    if not Path(config).exists() and (PORT / 'bbport.default.ini').is_file():
        shutil.copyfile(PORT / 'bbport.default.ini', config)

    probe = Path(env['BB_PROBE']) if env.get('BB_PROBE') else find_executable('sacredfire.exe')
    if not probe or not probe.is_file():
        if IS_MACOS:
            fail('Native Apple Silicon (arm64) sacredfire not found: build it with ./build.sh.')
        fail('sacredfire.exe not found: build it with build.sh in the MSYS2 CLANG64 shell.')
    if IS_WINDOWS and not (probe.parent / 'SDL3.dll').is_file():
        # A source build runs with the MSYS2 CLANG64 DLLs (SDL3, FFmpeg, ...).
        clang64 = Path(env.get('MSYS2_ROOT', r'C:\msys64')) / 'clang64' / 'bin'
        if clang64.is_dir():
            env['PATH'] = f'{clang64}{os.pathsep}{env.get("PATH", "")}'
    if IS_MACOS:
        if not is_arm64_macho(probe):
            fail(f'{probe} is not a native Apple Silicon (arm64) Mach-O binary. '
                 'Rosetta 2 / x86_64 execution is not supported; build natively with ./build.sh.')
        if not env.get('VK_DRIVER_FILES') and not env.get('VK_ICD_FILENAMES'):
            arm64_icds = (
                PORT / 'out' / 'arm64' / 'icd' / 'kosmickrisp_mesa_icd.aarch64.json',
                PORT / 'out' / 'arm64' / 'icd' / 'kosmickrisp_mesa_icd.json',
                PORT / 'bin' / 'kosmickrisp_mesa_icd.aarch64.json',
                Path('/opt/homebrew/share/vulkan/icd.d/kosmickrisp_mesa_icd.aarch64.json'),
                Path('/opt/homebrew/share/vulkan/icd.d/kosmickrisp_mesa_icd.json'),
                Path('/opt/homebrew/etc/vulkan/icd.d/kosmickrisp_mesa_icd.aarch64.json'),
                PORT / 'out' / 'arm64' / 'icd' / 'MoltenVK_icd.json',
                Path('/opt/homebrew/share/vulkan/icd.d/MoltenVK_icd.json'),
                Path('/opt/homebrew/etc/vulkan/icd.d/MoltenVK_icd.json'),
            )
            for icd in arm64_icds:
                if icd.is_file():
                    env['VK_DRIVER_FILES'] = str(icd)
                    env['VK_ICD_FILENAMES'] = str(icd)
                    break
        if not env.get('MESA_SHADER_CACHE_DIR'):
            mesa_cache = data / 'user' / 'cache' / 'mesa_shader_cache'
            mesa_cache.mkdir(parents=True, exist_ok=True)
            env['MESA_SHADER_CACHE_DIR'] = str(mesa_cache)
        env.setdefault('MESA_SHADER_CACHE_DISABLE', 'false')
    # Instruction sets this CPU lacks (MOVBE, BMI1, LZCNT): the ISA rewrite covers them; exit 20
    # is a set nothing covers.
    features = subprocess.run([str(probe), '--cpu-features'], stdin=subprocess.DEVNULL, stdout=subprocess.PIPE,
                              text=True, creationflags=no_console())
    if features.returncode == 20:
        print(features.stdout, end='', flush=True)
        sys.exit(20)
    missing = parse_cpu_features(features.stdout)

    # The output of every launch also goes to last_run.log (an in-game restart appends to it);
    # BB_SAVE_LOG=1 (with frame statistics) writes logs/<time>.log instead.
    global LOG
    if env.get('BB_SAVE_LOG') == '1':
        logs = data / 'logs'
        logs.mkdir(parents=True, exist_ok=True)
        stamp = time.strftime('%Y%m%d_%H%M%S')
        env['BB_FRAME_STATS'] = '1'
        env.setdefault('BB_FRAME_LOG', str(logs / f'{stamp}.frames.csv'))
        env.setdefault('BB_READBACK_LOG', str(logs / f'{stamp}.readbacks.csv'))
        LOG = open(logs / f'{stamp}.log', 'w', encoding='utf-8', errors='replace')
        say(f'Log: {logs / (stamp + ".log")}')
    else:
        LOG = open(data / 'last_run.log', 'a' if restarted else 'w', encoding='utf-8', errors='replace')
    say(f'--- SacredFire launch {time.strftime("%Y-%m-%d %H:%M:%S")}{" (restart)" if restarted else ""}')

    # BB_GAME_DIR: the merged CTR dump (update 1.21 copied over the base game).
    game = Path(env.get('BB_GAME_DIR', PORT / 'orig' / TITLE_ID))
    if not (game / 'eboot.bin').is_file():
        if (game / 'Image0' / 'eboot.bin').is_file():
            fail(f'{game} has the PS4 PKG Tool layout (Image0 and Sc0): prepare it in the launcher first.')
        fail(f'No eboot.bin in {game} (set BB_GAME_DIR to your {TITLE_ID} folder).')
    # The game check compares the executable image with the supported one (CTR NF 1.21).
    check = subprocess.run([sys.executable, '-B', '-X', 'utf8', str(PORT / 'scripts' / 'game_check.py'), str(game)],
                           stdin=subprocess.DEVNULL, stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                           text=True, encoding='utf-8', errors='replace', creationflags=no_console())
    if check.returncode:
        fail(check.stdout.strip() or 'Game check failed.', 2)
    env['BB_GAME_PROFILE'] = check.stdout.strip() or 'ctr'
    # The game's own title ID and version: the European edition (CUSA14876) has its own patches.
    info = subprocess.run([sys.executable, '-B', '-X', 'utf8', str(PORT / 'scripts' / 'game_check.py'), '--info',
                           str(game)], stdin=subprocess.DEVNULL, stdout=subprocess.PIPE, text=True,
                          encoding='utf-8', errors='replace', creationflags=no_console()).stdout.split()
    title_id, app_version = (info + [TITLE_ID, APP_VERSION][len(info):])[:2]
    say(f'Game profile: {env["BB_GAME_PROFILE"]} ({title_id} {app_version})')

    # UltraWide v1.0 by tcosi: dispatch the selected aspect-ratio patch (Settings > Display). Made for
    # CUSA13795; the European edition uses the ported data (scripts/ultrawide_eu.py, v0.4).
    try:
        if title_id not in (TITLE_ID, 'CUSA14876'):
            if uw_aspect(config) in ('21:9', '32:9'):
                say(f'Ultrawide: made for {TITLE_ID} and CUSA14876; {title_id} runs at 16:9')
            uw_mode = uw_disabled(game, config)
        else:
            uw_mode = uw_prepare(PORT, data, env, game, config)
    except RuntimeError as error:
        fail(f'Ultrawide: {error}')
    game, config = uw_mode.game, uw_mode.config

    original_game = game.resolve()
    game = Path(run_python('scripts/mods.py', game, '--out', out,
                           '--mods-dir', env.get('BB_MODS_DIR', data / 'mods'),
                           '--config', env.get('BB_MODS_CONFIG', data / 'mods.json'),
                           '--enabled', env.get('BB_MODS_ENABLED', '1'), capture=True).stdout.strip())
    mod_view = game if game.resolve() != original_game else None
    try:
        run_python('scripts/prepare.py', game, '--out', out)
        run_python('scripts/link_libc.py', game, '--out', out)
        run_python('scripts/link_modules.py', game, '--out', out, '--modules',
                   'libc.prx', 'libSceFios2.prx', 'libSceNpToolkit2.prx')
        # A failed rewrite prints its reason and the game starts without the table.
        isa_args = []
        if isa_rewrite_wanted(missing, env):
            result = run_python('scripts/isa_rewrite.py', out / 'boot-linked.bin', '--out', out,
                                capture=True, check=False)
            emit(result.stdout)
            if result.returncode == 0:
                isa_args = ['--isa-rewrite', str(out / 'isa-rewrite.bin')]
        # Symbol names for the eboot's host-side imports (shadPS4's aerolib list, bundled or fetched once).
        aerolib_args = []
        if not env.get('BB_AEROLIB') and not (out / 'aerolib.inl').is_file():
            for bundled_aerolib in (PORT / 'out' / 'arm64' / 'aerolib.inl', PORT / 'out' / 'aerolib.inl'):
                if bundled_aerolib.is_file():
                    aerolib_args = ['--aerolib', str(bundled_aerolib)]
                    break
        run_python('tools/gen_import_names.py', '--out', out, *aerolib_args)
        # DLC (optional): the player's add-on packages in dlc\ (BB_DLC_DIR), reported installed.
        run_python('scripts/content_profile.py', game, '--out', out, '--sku', env.get('BB_CONTENT_SKU', 'full'),
                   '--dlc-dir', env.get('BB_DLC_DIR', data / 'dlc'))
        env.setdefault('BB_NEO', '0')
        apply_render_res(env, uw_mode.render_config if uw_mode.enabled else config)
        setup_online(env, config, data)
        say(f'PS4 Pro mode: {env["BB_NEO"]} (BB_NEO=1 turns it on)')
        user_dir = Path(env.get('BB_USER_DIR', data / 'user')).resolve()
        if env.get('BB_CLEAR_SHADER_CACHE', '0') == '1':
            shutil.rmtree(user_dir / 'cache' / title_id, ignore_errors=True)
            say('Shader cache: cleared for this launch (BB_CLEAR_SHADER_CACHE=1)')
        env.setdefault('BB_PREUPLOAD', '1')
        # The PC memory model (dma-buf guest memory) is Linux only: the 0.3 model on Windows/macOS.
        env['BB_GUEST_IN_PLACE'] = '0'
        env.setdefault('BB_UFFD', '0')
        env.setdefault('BB_COPY_GPU_BUFFERS', '1')
        env.setdefault('BB_GPU_WRITE_TWINS', '1')
        env.setdefault('BB_GPU_WRITE_TWINS_MAX', '65536')
        fps = env.get('BB_FPS', '30')
        user_vblank = env.get('BB_VBLANK_HZ')

        version = ''
        for candidate in (probe.parent / 'VERSION', PORT / 'VERSION'):
            if candidate.is_file():
                version = candidate.read_text().strip()
                break
        say(f'SacredFire {version or "unknown version"}')
        # The GPU library builds its path table when it loads: the user directory must exist.
        user_dir.mkdir(parents=True, exist_ok=True)
        env['BB_GPU_USER_DIR'] = str(user_dir)
        # The in-game "Apply and restart" ends the game with RESTART_CODE; it is started again
        # here, with the patches chosen in the menu, in the same console and log.
        env['BB_RESTART_EXIT_CODE'] = str(RESTART_CODE)
        env.pop('BB_RESTART_COMMAND', None)
        command = [str(probe), str(out / 'boot-linked.bin'), '--import-names', str(out / 'import_names.txt'),
                   '--content-profile', str(out / 'content.bin'), '--patches', str(out / 'patches.bin'),
                   '--app0', str(game), '--user', str(user_dir),
                   '--timeout', env.get('BB_TIMEOUT', '0'), *isa_args, *args]
        first = True
        while True:
            uw_refresh(uw_mode, env, config)
            uw_shaders(uw_mode, user_dir, out)
            if not first:  # the in-game menu may have changed render_res
                apply_render_res(env, uw_mode.render_config if uw_mode.enabled else config)
            first = False
            run_python('scripts/patches.py', '--patches-dir', env.get('BB_PATCHES_DIR', 'patches'),
                       '--patches-config', env.get('BB_PATCHES_CONFIG', data / 'patches.json'),
                       '--app-version', app_version, '--title-id', title_id, '--out', out,
                       '--settings', uw_mode.render_config if uw_mode.enabled else config)
            unlocked_mode = env.get('BB_UNLOCKED_FPS') == '1' or ini_has(config, 'unlocked_fps=1')
            if unlocked_mode:
                env['BB_UNLOCKED_FPS'] = '1'
                if sys.platform != 'darwin':
                    env['BB_PRESENT_MODE'] = 'Immediate'
            if user_vblank:
                env['BB_VBLANK_HZ'] = user_vblank
            elif unlocked_mode:
                env['BB_VBLANK_HZ'] = '480'
                mode_label = env.get('BB_PRESENT_MODE', 'Fifo') if sys.platform == 'darwin' else 'Immediate'
                say(f'Unlocked frame rate mode on: virtual vblank 480 Hz, {mode_label} present')
            elif ini_has(config, 'patch_60fps=1') or ini_has(config, 'fps_limit=0'):
                # The game's own limiter paces frames; a 60 Hz vblank would quantize late frames.
                env['BB_VBLANK_HZ'] = '480'
                say('60 FPS patch on: virtual vblank 480 Hz')
            else:
                env['BB_VBLANK_HZ'] = {'uncap': '480', '90': '90'}.get(fps, '60')
            # No stdin: an inherited pipe (Git Bash, MSYS2) cost the game its console output.
            process = subprocess.Popen(command, stdin=subprocess.DEVNULL, stdout=subprocess.PIPE,
                                       stderr=subprocess.STDOUT, creationflags=no_console())
            reader = threading.Thread(target=pump, args=(process.stdout,), daemon=True)
            reader.start()
            code = process.wait()
            reader.join(timeout=5)
            if code != RESTART_CODE:
                say(f'--- the game ended with code {code}')
                return code
            say(f'--- SacredFire launch {time.strftime("%Y-%m-%d %H:%M:%S")} (restart from the menu)')
    finally:
        if mod_view:
            shutil.rmtree(mod_view, ignore_errors=True)


if __name__ == '__main__':
    try:
        sys.exit(main())
    except KeyboardInterrupt:
        sys.exit(130)
