#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""Prepare and run inFAMOUS Second Son (CUSA00223) through the native loader.

Shared by the command line (run_infamous.sh -> `infamous_run.py [seconds]`) and the launcher
window (infamous_launcher.py), so both start the game the same way:
  1. prepare.py / link_modules.py / content_profile.py build out/boot-linked.bin from the game
     folder (eboot + the game's own libc and Fios2; no console firmware module is needed);
  2. the defaults below become ISS_* environment variables (each one validated in play);
  3. tlg-probe runs with its output in out/logs/run-<date>.log (last_run.log points to it).
"""
import datetime
import json
import os
from pathlib import Path
import re
import struct
import subprocess
import sys
import time

import addons
import backports_table
import logtail
import shader_cache
import padsettings
import savemanager
import userdata

# A packaged build (PyInstaller) keeps its folders next to the executable: scripts/, out/, user/.
FROZEN = bool(getattr(sys, 'frozen', False))
PORT_DIR = Path(sys.executable).resolve().parent if FROZEN else Path(__file__).resolve().parent.parent
REPO_DIR = PORT_DIR.parent
OUT_DIR = PORT_DIR / 'out'
BUILTIN_MODS = (PORT_DIR / 'patches' / 'iss_builtin_intro.xml',)
sys.path.insert(0, str(PORT_DIR / 'scripts'))
import mod_patches  # noqa: E402


# The games this launcher starts (2026-11-11). inFAMOUS First Light (CUSA00575 1.04, the standalone)
# runs on the same engine and the same port as Second Son: only its own game code, its "full game"
# entitlement and its own data folder (saves, tlg.ini, shader caches) differ. The Second Son-only
# features (mods, mouse camera, karma switcher, trophies) check the title and code and stay off.
GAMES = {
    'second_son': {'name': 'inFAMOUS Second Son', 'user_sub': '', 'version': '1.07'},
    'first_light': {'name': 'inFAMOUS First Light', 'user_sub': 'first-light', 'version': '1.04',
                    'titles': ('CUSA00575',), 'eboot': (0x6ffd70, 136_535_375),
                    'addcont': ('UNLOCKAPPLICATIO',), 'art_min': 500,   # 652 art files in 1.04
                    'art_required': ('cache/all_shaders.xpps', 'cache/psarc/music_a.psarc',
                                     'cache/psarc/music_b.psarc', 'ui/vshell/save_icon.png')},
}
DEFAULT_GAME = 'second_son'
_game = DEFAULT_GAME


def current_game():
    """'second_son' | 'first_light': the game the launcher starts (settings['game'])."""
    return _game


def select_game(settings):
    """Makes settings['game'] the current game (user_dir() and the checks follow it)."""
    global _game
    game = settings.get('game', DEFAULT_GAME)
    _game = game if game in GAMES else DEFAULT_GAME
    settings['game'] = _game
    # the Saves page lists, copies and finds this game's saves (CUSA00575 in first-light/ for First Light)
    userdata.set_game(GAMES[_game].get('titles', ('CUSA00223',))[0], GAMES[_game]['user_sub'])
    return _game


def guess_game_dir(game, settings):
    """A folder of `game` next to the other game's (the PS4 dump tools put every title in one folder,
    named after its serial); '' when none is found."""
    titles = GAMES[game].get('titles', ('CUSA00223', 'CUSA00004'))
    for known in (settings.get('game_dir') or '', *(settings.get('game_dirs') or {}).values()):
        if not known:
            continue
        for title in titles:
            candidate = Path(known).parent / title
            if (candidate / 'eboot.bin').is_file():
                return str(candidate)
    return ''


def switch_game(settings, game):
    """Changes the game: its folder comes back from settings['game_dirs'] (or is guessed), the
    other game's folder is kept there. The caller saves the settings."""
    if game not in GAMES or game == settings.get('game', DEFAULT_GAME):
        select_game(settings)
        return
    dirs = dict(settings.get('game_dirs') or {})
    dirs[settings.get('game', DEFAULT_GAME)] = settings.get('game_dir', '')
    settings['game_dir'] = dirs.get(game) or guess_game_dir(game, settings)
    dirs[game] = settings['game_dir']
    settings['game_dirs'] = dirs
    settings['game'] = game
    select_game(settings)


def user_dir():
    """The folder of saves, tlg.ini, backups and GPU caches: ISS_USER_DIR, else the per-user pointer
    file (survives reinstalling), else <port folder>/user (userdata.py has the rules). Always call
    this instead of caching it: the Qt launcher changes it while running. First Light keeps its own
    in <that folder>/first-light (its saves and settings never mix with Second Son's)."""
    base = userdata.user_dir(PORT_DIR)
    sub = GAMES[_game]['user_sub']
    return base / sub if sub else base



def _ensure_builtin_defaults():
    # Custom external mod paths are owned entirely by the player.
    if os.environ.get('ISS_MODS_DIR') or os.environ.get('ISS_MODS_CONFIG'):
        return
    try:
        import builtin_defaults
        builtin_defaults.seed_missing(PORT_DIR, user_dir(), first_light=bool(GAMES[_game]['user_sub']))
    except (OSError, ValueError, KeyError) as error:
        print('Built-in defaults unavailable; existing files retained: '+str(error), flush=True)


def mods_dir():
    """ISS_MODS_DIR, else user_dir()/mods (created empty on first use so the player sees where
    to drop shadPS4/GoldHEN cheat XML files). Not cached: user_dir() can change while running."""
    _ensure_builtin_defaults()
    directory = Path(os.environ.get('ISS_MODS_DIR') or user_dir() / 'mods')
    directory.mkdir(parents=True, exist_ok=True)
    return directory


def mods_config():
    _ensure_builtin_defaults()
    return Path(os.environ.get('ISS_MODS_CONFIG') or user_dir() / 'mods.json')


# Native runtime feature, stored with the existing Mods selections. This key is not
# an XML patch: the runtime allocates a guarded trampoline before guest execution.
CAMERA_MOD_KEY = 'native/camera-speed-1.5x'
CAMERA_PITCH_MOD_KEY = 'native/camera-prevent-pitch-slowdown'


def camera_mod_enabled():
    try:
        config = json.loads(mods_config().read_text())
        return (isinstance(config, dict) and
                CAMERA_MOD_KEY in config.get('enabled', []) and
                CAMERA_MOD_KEY not in config.get('disabled', []))
    except (OSError, ValueError, TypeError):
        return False


def camera_mod_environment():
    scale = '1.5' if camera_mod_enabled() else '1'
    return {'ISS_CAMERA_PAN_SCALE': scale, 'ISS_CAMERA_TILT_SCALE': scale}


def camera_pitch_mod_enabled():
    # Both runtime features follow the single saved camera selection.
    return camera_mod_enabled()


def camera_build_supported(game, app_version):
    if app_version == '01.07':
        return True  # Existing catalogue behavior; runtime still verifies title and code.
    if app_version != '01.00':
        return False
    try:
        from prepare import sfo
        from infamous_patches import read_eboot_elf
        import hashlib
        metadata = sfo((Path(game) / 'sce_sys/param.sfo').read_bytes())
        if metadata.get('TITLE_ID') != 'CUSA00004':
            return False
        elf = read_eboot_elf(game)
        # The verified 1.07 executable, identical across the tested US/EU dumps.
        return elf is not None and hashlib.sha256(elf).hexdigest() == \
            'b3afd173a379f83e1e408e71fdef22b78f93092d332b79decd48a18a08bfc605'
    except (OSError, ValueError):
        return False


def list_mods(settings):
    """[(key, name, note, enabled)] for the Mods tab: every shadPS4/GoldHEN cheat XML found in
    the mods folder for this game's version, with its current enabled state."""
    from infamous_patches import TITLE_IDS
    app_version = mod_patches.game_app_version(settings['game_dir'])
    found = mod_patches.external_patches(
        mods_dir(), app_version, TITLE_IDS, builtin_files=BUILTIN_MODS)
    selected = {key for key, _, _ in mod_patches.external_selection(found, mods_config())}
    rows = [(key, meta.get('Name'), meta.get('Note', ''), key in selected) for key, _, meta in found]
    if camera_build_supported(settings['game_dir'], app_version):
        rows.append((CAMERA_MOD_KEY, 'Camera improvements (1.5x + slowdown fix)',
                     'Raises horizontal and vertical camera speed limits by 50% and prevents '
                     'diagonal slowdown at vertical viewing limits with zoom off. '
                     'Zoomed aiming and vertical limits remain unchanged. '
                     'Requires a verified CUSA00223/CUSA00004 1.07 build. Applies on the next game launch.',
                     camera_mod_enabled()))
    return rows


def set_mod_enabled(key, enabled):
    """Updates mods.json: moves key into enabled/disabled, out of the other list."""
    path = mods_config()
    try:
        data = json.loads(path.read_text()) if path.is_file() else {}
    except (OSError, ValueError):
        data = {}
    on, off = set(data.get('enabled', [])), set(data.get('disabled', []))
    if key == CAMERA_MOD_KEY:
        on.discard(CAMERA_PITCH_MOD_KEY)
        off.discard(CAMERA_PITCH_MOD_KEY)
    (on if enabled else off).add(key)
    (off if enabled else on).discard(key)
    path.write_text(json.dumps({'enabled': sorted(on), 'disabled': sorted(off)}, indent=2))


def __getattr__(name):  # old code that still reads tlg_run.USER_DIR gets the current folder
    if name == 'USER_DIR':
        return user_dir()
    raise AttributeError(name)


LOG_DIR = Path(os.environ.get('RECOMPLAUNCHER_DATA') or OUT_DIR) / 'logs'
PROBE = OUT_DIR / ('tlg-probe.exe' if os.name == 'nt' else 'tlg-probe')
# TLG_PROBE (ISS_PROBE): another probe build next to it, e.g. tlg-probe-v2 (renderer v2).
if os.environ.get('TLG_PROBE') or os.environ.get('ISS_PROBE'):
    PROBE = OUT_DIR / Path(os.environ.get('TLG_PROBE') or os.environ['ISS_PROBE']).name
# Renderer v2 (port/gpu_v2, the launcher's "Renderer" choice): its probe and its own defaults.
V2_PROBE = OUT_DIR / ('tlg-probe-v2.exe' if os.name == 'nt' else 'tlg-probe-v2')
V2_DEFAULTS = PORT_DIR / 'gpu_v2' / 'defaults.env'
KEEP_LOGS = 30


def renderer_v2(settings):
    """True when the player chose renderer v2 and it is built (else this port's renderer)."""
    item = next(i for i in backports_table.ITEMS if i.key == 'renderer')
    return backports_table.effective(item, experimental_states(settings)) == '2' and V2_PROBE.is_file()


def renderer_v2_env(settings):
    """Its launcher's defaults (gpu_v2/defaults.env), the game folder its shader index reads, and the
    native passes and unified memory as the launcher's switches say (Windows: on and off)."""
    env = {}
    try:
        for line in V2_DEFAULTS.read_text(encoding='utf-8').splitlines():
            key, sep, value = line.strip().partition('=')
            if sep and key and not key.startswith('#'):
                env[key] = value
    except OSError:
        pass
    env['ISS_GAME_DIR'] = settings['game_dir']
    lighting_window = settings.get('v2_lighting_read_window')
    if lighting_window in ('0', '1024'):
        env['ISS_HUGE_READ_WINDOW_MB'] = lighting_window
    env['ISS_AMD_NATIVE_PASSES_COMPAT'] = '1' if settings.get('v2_amd_native_passes') is True else '0'
    # Native passes and unified memory: the launcher's switches (backports_table.py has the defaults).
    states = experimental_states(settings)
    for key, var in (('native_passes', 'ISS_NATIVE_PASSES'), ('v2_unified_memory', 'ISS_UNIFIED_MEMORY')):
        item = next(i for i in backports_table.ITEMS if i.key == key)
        env[var] = '1' if backports_table.effective(item, states) == '1' else '0'
    return env

# Game language: PS4 system language ids (sceSystemServiceParamGetInt LANG). Which of them the
# player's dump has comes from its PlayGo chunks (game_languages); each choice passes its own id.
GAME_LANGUAGES = {'en': 1, 'en_GB': 18, 'pt_BR': 17, 'pt_PT': 7, 'es_LA': 20, 'es': 3, 'fr_CA': 22, 'fr': 2,
                  'de': 4, 'it': 5, 'nl': 6, 'pl': 16, 'tr': 19, 'ru': 8, 'cs': 23, 'hu': 24, 'el': 25, 'ro': 26,
                  'fi': 12, 'sv': 13, 'da': 14, 'no': 15, 'ar': 21, 'ja': 0, 'ko': 9, 'zh_TW': 10, 'zh_CN': 11,
                  'th': 27, 'vi': 28, 'id': 29}
# Offered when the game files cannot tell (no playgo-chunk.dat, as in FTP dumps): the CUSA00223 set.
_DEFAULT_LANGUAGES = ('en', 'pt_BR', 'es_LA', 'fr_CA', 'tr', 'ru')
# The closest choice when the system's language is missing from the game files.
_LANGUAGE_SIBLING = {'en_GB': 'en', 'pt_PT': 'pt_BR', 'pt_BR': 'pt_PT', 'es': 'es_LA', 'es_LA': 'es',
                     'fr': 'fr_CA', 'fr_CA': 'fr', 'zh_TW': 'zh_CN', 'zh_CN': 'zh_TW'}
# Locale language (and region) -> choice; a language not listed here is English.
_LANGUAGE_REGION = {('en', 'gb'): 'en_GB', ('en', 'ie'): 'en_GB', ('en', 'au'): 'en_GB', ('en', 'nz'): 'en_GB',
                    ('pt', 'br'): 'pt_BR', ('pt', ''): 'pt_BR', ('es', 'es'): 'es', ('fr', 'ca'): 'fr_CA',
                    ('zh', 'tw'): 'zh_TW', ('zh', 'hk'): 'zh_TW', ('zh', 'mo'): 'zh_TW', ('zh', 'hant'): 'zh_TW'}
_LANGUAGE_PREFIX = {'en': 'en', 'pt': 'pt_BR', 'es': 'es_LA', 'fr': 'fr', 'de': 'de', 'it': 'it', 'nl': 'nl',
                    'pl': 'pl', 'tr': 'tr', 'ru': 'ru', 'cs': 'cs', 'hu': 'hu', 'el': 'el', 'ro': 'ro', 'fi': 'fi',
                    'sv': 'sv', 'da': 'da', 'no': 'no', 'nb': 'no', 'nn': 'no', 'ar': 'ar', 'ja': 'ja', 'ko': 'ko',
                    'zh': 'zh_CN', 'th': 'th', 'vi': 'vi', 'id': 'id', 'in': 'id'}


def system_game_language(environ=None):
    """The game language that follows the system one: LC_ALL, LC_MESSAGES, LANG, then the Python
    locale and, on Windows, the user's default locale name. The region picks the variant (es_ES is
    es, other Spanish is es_LA; pt_PT is pt_PT, pt_BR and a bare pt are pt_BR; fr_CA, en_GB, zh_TW);
    a language the PS4 has no id for is English."""
    environ = os.environ if environ is None else environ
    code = ''
    for name in ('LC_ALL', 'LC_MESSAGES', 'LANG'):
        if environ.get(name):
            code = environ[name]
            break
    if not code:
        try:
            import locale
            code = locale.getlocale()[0] or ''
        except Exception:
            code = ''
    if not code and os.name == 'nt':
        try:
            import ctypes
            buf = ctypes.create_unicode_buffer(85)
            if ctypes.windll.kernel32.GetUserDefaultLocaleName(buf, 85):
                code = buf.value
        except Exception:
            code = ''
    parts = re.split(r'[_\-.@]', code.strip().lower())
    language = parts[0]
    # Windows names: Portuguese_Brazil, Spanish_Spain... (locale.getlocale on Windows)
    windows = {'english': 'en', 'portuguese': 'pt', 'spanish': 'es', 'french': 'fr', 'german': 'de',
               'italian': 'it', 'dutch': 'nl', 'polish': 'pl', 'turkish': 'tr', 'russian': 'ru', 'czech': 'cs',
               'hungarian': 'hu', 'greek': 'el', 'romanian': 'ro', 'finnish': 'fi', 'swedish': 'sv',
               'danish': 'da', 'norwegian': 'no', 'arabic': 'ar', 'japanese': 'ja', 'korean': 'ko',
               'chinese': 'zh', 'thai': 'th', 'vietnamese': 'vi', 'indonesian': 'id'}
    regions = {'brazil': 'br', 'portugal': 'pt', 'spain': 'es', 'canada': 'ca', 'united kingdom': 'gb',
               'taiwan': 'tw', 'hong kong sar': 'hk'}
    language = windows.get(language, language)
    region = regions.get(parts[1], parts[1]) if len(parts) > 1 else ''
    if language == 'pt' and region == 'pt':
        return 'pt_PT'
    if language == 'pt':
        return 'pt_BR'
    if (language, region) in _LANGUAGE_REGION:
        return _LANGUAGE_REGION[(language, region)]
    if language == 'zh' and len(parts) > 2 and parts[1] == 'hant':
        return 'zh_TW'
    return _LANGUAGE_PREFIX.get(language, 'en')


def playgo_languages(path):
    """PS4 language ids the package has its own PlayGo chunks for, from sce_sys/playgo-chunk.dat
    ("plgo"; chunk count at 10, chunk attribute table offset at 192; each 32-byte attribute has a
    64-bit language mask at 16, bit 63 - id). Chunks for every language (mask 0 or all ones) say
    nothing, so a package without language chunks gives an empty set."""
    data = Path(path).read_bytes()
    if data[:4] != b'plgo' or len(data) < 200:
        raise ValueError('not a PlayGo chunk file')
    count = struct.unpack_from('<H', data, 10)[0]
    table = struct.unpack_from('<I', data, 192)[0]
    if table + count * 32 > len(data):
        raise ValueError('PlayGo chunk table out of the file')
    ids = set()
    for i in range(count):
        mask = struct.unpack_from('<Q', data, table + i * 32 + 16)[0]
        if mask & 0xffffffff and not mask >> 32:  # written big-endian: ids 0-31 are the high bits
            mask = int.from_bytes(mask.to_bytes(8, 'little'), 'big')
        if mask not in (0, (1 << 64) - 1):
            ids |= {63 - bit for bit in range(64) if mask >> bit & 1}
    return ids


def game_languages(game_dir):
    "The GAME_LANGUAGES keys the game files have, in that order, from the PlayGo chunk languages\n    of <game>/sce_sys/playgo-chunk.dat, else from the language packs in <game>/art/cache (the 1.07\n    US and EU dumps' chunks are all for every language); the CUSA00223 set when neither can tell (FTP\n    dumps do not expose playgo-chunk.dat). param.sfo is no help: its TITLE_xx keys are store titles.\n    Self-contained (helpers inside) so the frozen launcher can take this one function as it is.\n    Pack fallback from upstream HayatoG/iss_pc PR #897 (SrCapuchino, commit 6c621b3)."
    def pack_languages(cache_dir):
        packs = {'english': 'en', 'british': 'en_GB', 'brazilian': 'pt_BR', 'portuguese': 'pt_PT',
                 'latino': 'es_LA', 'spanish': 'es', 'french': 'fr', 'german': 'de', 'italian': 'it',
                 'dutch': 'nl', 'polish': 'pl', 'turkish': 'tr', 'russian': 'ru', 'finnish': 'fi',
                 'swedish': 'sv', 'danish': 'da', 'norwegian': 'no'}
        pattern = re.compile(r'lang_([a-z]+)_text\.xpps')
        names = {m.group(1) for m in map(pattern.fullmatch, os.listdir(cache_dir)) if m}
        keys = {packs[name] for name in names if name in packs}
        if 'fr' in keys and names & {'latino', 'brazilian'}:
            keys = (keys - {'fr'}) | {'fr_CA'}
        return keys
    ids = set()
    if game_dir:
        try:
            ids = _cached(Path(game_dir) / 'sce_sys' / 'playgo-chunk.dat', 'languages', playgo_languages)
        except (OSError, ValueError, struct.error):
            pass
    keys = [key for key, code in GAME_LANGUAGES.items() if code in ids]
    if not keys and game_dir:
        try:
            packs = _cached(Path(game_dir) / 'art' / 'cache', 'language_packs', pack_languages)
            keys = [key for key in GAME_LANGUAGES if key in packs]
        except OSError:
            pass
    return keys or list(_DEFAULT_LANGUAGES)



def game_language_choices(settings):
    """The game language box of both launchers: 'auto', the languages the game files have and the
    saved choice even when they lack it (never changed behind the player's back)."""
    keys = ['auto'] + game_languages(settings.get('game_dir', ''))
    choice = settings.get('game_language', 'auto')
    return keys + [choice] if choice in GAME_LANGUAGES and choice not in keys else keys


def resolve_game_language(settings, environ=None):
    """settings['game_language'] when it is one of GAME_LANGUAGES; 'auto' (or anything unknown) follows
    the system; when the game files lack that language, its closest variant (es/es_LA, pt_PT/pt_BR...),
    else English, else the first language they have."""
    choice = settings.get('game_language', 'auto')
    if choice in GAME_LANGUAGES:
        return choice
    system, present = system_game_language(environ), game_languages(settings.get('game_dir', ''))
    for key in (system, _LANGUAGE_SIBLING.get(system), 'en', 'en_GB'):
        if key in present:
            return key
    return present[0]


# TLG core defaults (the reasons are in each comment; still to be validated on this game).
DEFAULT_ENV = {
    'ISS_PIPELINE_BINARIES': '0',  # VK_KHR_pipeline_binary crashes on the NVIDIA 595 driver
    'ISS_GC_BUDGET_MB': '3500',    # texture cache budget; 5600 exhausts 6 GB of VRAM in inFAMOUS
    'ISS_UPSCALER': 'off',         # native image: GoW3's temporal upscalers made it shake
    'ISS_JITTER': '0',
    'ISS_OBJECT_MOTION': '0',
    'ISS_FRAME_STATS': '1',        # FPS in the log every 5 s (scripts/watch_session.sh heartbeat)
}

# The game's own modules from sce_module/, linked into the image.
MODULES = ['libc.prx', 'libSceFios2.prx']

DEFAULT_SETTINGS = {
    # Source tree: the merged game view (base 1.00 + update 1.07). Package: the player picks it.
    'game_dir': '' if FROZEN else str(REPO_DIR / 'game' / 'CUSA00223'),
    'game_language': 'auto',       # auto (system language) | a key of GAME_LANGUAGES
    'ui_language': 'auto',         # auto | pt_BR | en_US
    'show_fps': False,
    'display_mode': 'Windowed',    # Windowed | Borderless | Fullscreen (tlg.ini)
    'vsync': True,
    'vram_budget_mb': 3500,  # 5600 runs out of VRAM loading the first level (RTX 2060, 6 GB)
    'vram_auto': True,       # renderer v2: ISS_GC_BUDGET_MB=auto, the texture budget follows the card live
    'stick_deadzone': 10,    # percent; runtime_pad.c ISS_STICK_DEADZONE
    'eager_readback': False,  # ISS_EAGER_READBACK: copy GPU results the game reads back at each fence
    'write_merge': True,     # ISS_WRITE_MERGE: game memcpy/memset into GPU memory without a GPU wait
    'deferred_readback': True,  # ISS_DEFERRED_READBACK: the game thread waits for its own GPU reads
    'precompile_shaders': True,  # launcher: make the shader jobs list before the game starts (precompile.py)
    'allow_hdr': True,       # BB_HDR=1 (2026-11-23): the game's own HDR option works when Windows HDR is on
    'close_on_play': True,
    'reopen_launcher': True,  # launcher closed on play: opens again when the game exits  # launcher: close about 2 s after the game starts (an open launcher cost ~30% FPS in CPU-bound scenes)
    'gpu_readbacks': '2',    # 2 precise: GPU particles (smoke to drain) need it; 0 fast skips them
}


def config_path():
    if os.environ.get('RECOMPLAUNCHER_DATA'):  # started by RecompLauncher: its data folder
        return Path(os.environ['RECOMPLAUNCHER_DATA']) / 'settings.json'
    base = Path(os.environ.get('APPDATA') or os.environ.get('XDG_CONFIG_HOME') or Path.home() / '.config')
    return base / 'infamous-launcher' / 'settings.json'


# Bumped when a default changes in a way that must reach players who already saved settings.
# rev 2: eager_readback went off by default (it made smoke and glow flicker in precise mode).
SETTINGS_REV = 2


def load_settings():
    settings = dict(DEFAULT_SETTINGS)
    saved = {}
    try:
        saved = json.loads(config_path().read_text(encoding='utf-8'))
        settings.update(saved)
    except (OSError, ValueError):
        pass
    if saved and saved.get('settings_rev', 1) < 2:
        settings['eager_readback'] = False
    settings['settings_rev'] = SETTINGS_REV
    # Display modes (2026-11-29): only Windowed and Borderless. Saved Fullscreen / Exclusive choices
    # become Borderless (also the personal preset's copy); a new installation starts Borderless.
    if not saved:
        settings['display_mode'] = 'Borderless'
    personal = settings.get('personal_graphics')
    personal = personal.get('settings') if isinstance(personal, dict) else None
    for holder in (settings, personal):
        if isinstance(holder, dict) and str(holder.get('display_mode', '')).lower().startswith(('fullscreen', 'exclusive')):
            holder['display_mode'] = 'Borderless'
    select_game(settings)
    auto_native_output(settings)
    return settings


def auto_native_output(settings=None):
    """Once per game (2026-11-23): the output resolution becomes the monitor's, whatever tlg.ini held
    before (native_resolution.auto_output, forced). settings.json then remembers it was done
    ('native_output_auto_<game>'), so a resolution the player picks later is never changed again.
    Without settings (previews) it only fills a tlg.ini that has no output yet. Never fatal."""
    try:
        import native_resolution
        flag = f'native_output_auto_{_game}'
        if settings is not None and settings.get(flag):
            return
        path = user_dir() / 'tlg.ini'
        ini = read_ini(path) if path.is_file() else {}
        path.parent.mkdir(parents=True, exist_ok=True)
        output = native_resolution.auto_output(path, ini, force=settings is not None)
        if output:
            print(f'Output resolution set to the monitor: {native_resolution.OUTPUT_LABELS[output]}', flush=True)
        if output is not None and settings is not None:   # done (0 = monitor below 1080p: left as it is)
            settings[flag] = True
            save_settings(settings)
    except Exception as error:      # noqa: BLE001
        print(f'Output resolution: not set automatically ({error})', flush=True)


def save_settings(settings):
    path = config_path()
    text = json.dumps(settings, indent=2, ensure_ascii=False) + '\n'
    try:
        if path.read_text(encoding='utf-8') == text:
            return  # only skip a file verified identical now, never an in-memory "already saved" flag
    except (OSError, UnicodeError):
        pass  # missing/unreadable/malformed file follows the original synchronous write/error path
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_text(text, encoding='utf-8')


# The supported eboot.bin (update 1.07, US): entry point and memory image size from its ELF
# headers, the same whatever tool decrypted it (base 1.00 is 0x933850 / 85,115,231 bytes).
EBOOT_107 = (0x61dfd0, 133_846_143)
# APP_VER of the update's param.sfo; mods (cheat XML) are chosen by it.
APP_VER_107 = '01.07'

# Messages about the player's game folder (en, pt); the launcher shows them in its language,
# the command line prints both. {detail} names the file.
_COPY_UPDATE = ('Copy every file of update 1.07 (CUSA00223-patch: eboot.bin, sce_module/, sce_sys/ and the rest) '
                'over the base game folder, replacing the files; see "Required game files" in the README.',
                'Copie todos os arquivos do update 1.07 (CUSA00223-patch: eboot.bin, sce_module/, sce_sys/ e o resto) por cima da pasta do jogo base, substituindo os arquivos; veja "Arquivos do jogo necess\xc3\xa1rios" no README.')
TEXT = {
    'old_module': ('{detail} is not the one from update 1.07 (it comes from the base game 1.00 or another '
                   'version) and the game cannot start with it. ' + _COPY_UPDATE[0],
                   'O {detail} n\xc3\xa3o \xc3\xa9 o do update 1.07 (\xc3\xa9 do jogo base 1.00 ou de outra vers\xc3\xa3o) e o jogo n\xc3\xa3o abre com ele. ' + _COPY_UPDATE[1]),
    'other_eboot': ('eboot.bin is not the one from update 1.07 ({detail}); the port is only tested with '
                    'CUSA00223 (US) 1.07. ' + _COPY_UPDATE[0],
                    'O eboot.bin n\xc3\xa3o \xc3\xa9 o do update 1.07 ({detail}); o port s\xc3\xb3 \xc3\xa9 testado com o CUSA00223 (EUA) 1.07. ' + _COPY_UPDATE[1]),
    'old_param': ('{detail} is not the one from update 1.07: the game starts, but cheats (mods) made for 1.07 '
                  'are not listed. Copy the 1.07 param.sfo (on the PS4: /system_data/priv/appmeta/CUSA00223/param.sfo) '
                  'into the game folder\'s sce_sys/; see "Required game files" in the README.',
                  'O {detail} n\xc3\xa3o \xc3\xa9 o do update 1.07: o jogo abre, mas os cheats (mods) feitos para o 1.07 n\xc3\xa3o aparecem. Copie o param.sfo do 1.07 (no PS4: /system_data/priv/appmeta/CUSA00223/param.sfo) para o sce_sys/ da pasta do jogo; veja "Arquivos do jogo necess\xc3\xa1rios" no README.'),
    'unreadable': ('{detail} could not be read (damaged, incomplete or still encrypted): dump it again from the PS4.',
                   'N\xc3\xa3o deu para ler o {detail} (danificado, incompleto ou ainda criptografado): fa\xc3\xa7a o dump de novo no PS4.'),
    'other_title': ('{detail}: this is not the US edition (CUSA00223). The game runs, but the mouse camera, native '
                    'rendering, trophies, the karma switcher and the other US-only features stay off.',
                    '{detail}: esta n\xe3o \xe9 a edi\xe7\xe3o americana (CUSA00223). O jogo abre, mas a c\xe2mera pelo mouse, a renderiza\xe7\xe3o nativa, os trof\xe9us, o seletor de karma e os outros recursos s\xf3 da edi\xe7\xe3o americana ficam desligados.'),
    'no_art': ('{detail} is missing: the game\'s art files (the art folder, about 27 GB) are not all there, so the '
               'game would start to a black screen. Copy the whole base game folder, then update 1.07 over it.',
               'Falta o {detail}: os arquivos de arte do jogo (a pasta art, cerca de 27 GB) n\xe3o est\xe3o completos e o jogo abriria com a tela preta. Copie a pasta inteira do jogo base e depois o update 1.07 por cima.'),
    'small_art': ('the art folder has only {detail} files; the full game has about 1,800 files (27 GB). Some may be missing '
                  'or not downloaded yet (OneDrive, an unfinished copy).',
                  'a pasta art tem s\xf3 {detail} arquivos; o jogo completo tem cerca de 1.800 arquivos (27 GB). Alguns podem estar faltando ou ainda n\xe3o baixados (OneDrive, c\xf3pia incompleta).'),
    'other_game_eboot': ('eboot.bin is not the one from inFAMOUS First Light 1.04 ({detail}); First Light is only '
                         'tested with CUSA00575 1.04. Copy every file of its latest update over the game folder.',
                         'O eboot.bin n\xe3o \xe9 o do inFAMOUS First Light 1.04 ({detail}); o First Light s\xf3 foi testado com o CUSA00575 1.04. Copie todos os arquivos do update mais recente por cima da pasta do jogo.'),
    'other_game_title': ('{detail}: this folder is not inFAMOUS First Light (CUSA00575). Choose the First Light folder, '
                         'or pick Second Son in the game list.',
                         '{detail}: esta pasta n\xe3o \xe9 do inFAMOUS First Light (CUSA00575). Escolha a pasta do First Light ou selecione o Second Son na lista de jogos.'),
}
# Problems that are reported but do not block Play.
WARNINGS = {'other_eboot', 'old_param', 'other_title', 'small_art', 'other_game_eboot'}
# The edition the port's direct mouse, native rendering, trophies and karma switcher are made for.
TITLE_US = 'CUSA00223'
# Art files the game opens at every start, the same in every edition and language (without them it
# starts to a black screen), and the least number of files a complete art folder has (1,819 in US 1.07).
ART_REQUIRED = ('cache/all_shaders.xpps', 'cache/psarc/music_a.psarc', 'cache/psarc/music_b.psarc',
                'cache/psarc/music_c.psarc', 'ui/vshell/save_icon.png')
ART_MIN_FILES = 1000


def message(key, portuguese=None, **fmt):
    """TEXT[key] in one language, or both (pt, then en) when portuguese is None."""
    en, pt = TEXT[key]
    if portuguese is None:
        return f'{pt.format(**fmt)}\n{en.format(**fmt)}'
    return (pt if portuguese else en).format(**fmt)


class GameError(RuntimeError):
    """A problem with the player's game files (TEXT key + detail); str() holds both languages."""

    def __init__(self, key, detail):
        super().__init__(message(key, detail=detail))
        self.key, self.detail = key, detail


_inspected = {}


def _scripts():
    scripts = str(PORT_DIR / 'scripts')
    if scripts not in sys.path:
        sys.path.insert(0, scripts)


def external_tls_relocations(path):
    """How many TLS relocations of this module need another module's thread-local symbol, which
    link_modules.py cannot link (the libc.prx of base 1.00, SDK 1.50, has 4; the 1.07 one has none)."""
    _scripts()
    import link_modules
    return link_modules.external_tls_relocations(link_modules.module(path))


def eboot_layout(path):
    """(entry point, memory image size) from the eboot's ELF headers."""
    _scripts()
    from prepare import parse_self, read_self
    _, header, ph, _, _ = parse_self(read_self(path))
    return header[4], max(p['vaddr'] + p['memsz'] for p in ph if p['type'] in (1, 0x61000010))


def _cached(path, kind, inspect):
    """inspect(path), remembered while the file keeps its size and time (check_game runs on
    every change in the launcher window)."""
    stat = path.stat()
    key = (str(path), kind, stat.st_size, stat.st_mtime_ns)
    if key not in _inspected:
        _inspected[key] = inspect(path)
    return _inspected[key]


def verify_list_path(title=TITLE_US):
    """The reference list of a complete 1.07 art/ folder of this edition (tools/verify), shipped with
    the package: CUSA00223 (US) or CUSA00004 (EU; same code, other language packs)."""
    return PORT_DIR / 'tools' / 'verify' / f'{title}-107-art.json'


def verify_game(game_dir, progress=None, stopped=None):
    """Full check of the game folder's art/ files against the reference list: every file's size,
    then its SHA-256. progress(done_bytes, total_bytes) is called while reading; stopped() returning
    True ends the check early. Returns {'state': 'ok'|'bad'|'stopped'|'nolist'|'other_title',
    'missing': [...], 'size': [...], 'content': [...], 'files': n, 'bytes': n, 'title': id}."""
    import hashlib
    game = Path(game_dir)
    result = {'state': 'ok', 'missing': [], 'size': [], 'content': [], 'files': 0, 'bytes': 0,
              'title': game_title(game)}
    try:
        reference = json.loads(verify_list_path(result['title'] or TITLE_US).read_text(encoding='utf-8'))
    except (OSError, ValueError):
        # No list for this edition: say so (other_title) rather than "the list is missing".
        result['state'] = 'other_title' if result['title'] and result['title'] != TITLE_US else 'nolist'
        return result
    if result['title'] and result['title'] != reference.get('title_id'):
        result['state'] = 'other_title'
        return result
    entries = reference['files']
    result['files'] = len(entries)
    total = sum(size for _, size, _ in entries)
    result['bytes'] = total
    done = 0
    to_hash = []
    for rel, size, digest in entries:      # sizes first: missing or cut-short files show at once
        path = game / rel
        try:
            actual = path.stat().st_size
        except OSError:
            result['missing'].append(rel)
            done += size
            continue
        if actual != size:
            result['size'].append(rel)
            done += size
            continue
        to_hash.append((rel, size, digest))
    for rel, size, digest in to_hash:
        h = hashlib.sha256()
        try:
            with open(game / rel, 'rb') as f:
                while True:
                    if stopped and stopped():
                        result['state'] = 'stopped'
                        return result
                    block = f.read(8 << 20)
                    if not block:
                        break
                    h.update(block)
                    done += len(block)
                    if progress:
                        progress(done, total)
        except OSError:
            result['missing'].append(rel)
            continue
        if h.hexdigest() != digest:
            result['content'].append(rel)
    if progress:
        progress(total, total)
    if result['missing'] or result['size'] or result['content']:
        result['state'] = 'bad'
    return result


US_107_ELF_SHA256 = 'b3afd173a379f83e1e408e71fdef22b78f93092d332b79decd48a18a08bfc605'


def eu_same_code(game_dir, title):
    """True for EU 1.07 (CUSA00004) whose eboot is the US 1.07 executable, byte for byte: the
    game then turns the US 1.07 features on for it too (probe.c iss_feature_title)."""
    if title != 'CUSA00004' or mod_patches.game_app_version(game_dir) != APP_VER_107:
        return False
    eboot = Path(game_dir) / 'eboot.bin'

    def digest(path):
        import hashlib
        from infamous_patches import read_eboot_elf
        elf = read_eboot_elf(path.parent)
        return hashlib.sha256(elf).hexdigest() if elf is not None else ''
    try:
        _scripts()
        return _cached(eboot, 'sha256', digest) == US_107_ELF_SHA256
    except (OSError, ValueError, ImportError):
        return False


def game_title(game_dir):
    """TITLE_ID of the game folder's param.sfo ("CUSA00223"), or None when it cannot be read."""
    try:
        _scripts()
        from prepare import sfo
        return sfo((Path(game_dir) / 'sce_sys/param.sfo').read_bytes()).get('TITLE_ID')
    except (OSError, ValueError, KeyError, ImportError):
        return None


def check_game(game_dir):
    """Problems that keep the game from starting, as (key, detail) pairs; empty means ready.
    Keys in WARNINGS are only reported."""
    game = Path(game_dir)
    problems = []
    eboot = game / 'eboot.bin'
    info = GAMES[_game]
    if not eboot.is_file():
        problems.append(('missing', 'eboot.bin'))
    elif 'eboot' in info:   # First Light: its own code (1.04); no Second Son update or mods to check
        try:
            entry, size = _cached(eboot, 'layout', eboot_layout)
            if (entry, size) != info['eboot']:
                problems.append(('other_game_eboot', f'entry={entry:#x}, image={size:,} bytes'))
        except (OSError, ValueError, KeyError, StopIteration) as error:
            problems.append(('unreadable', f'eboot.bin ({error})'))
    else:
        try:
            entry, size = _cached(eboot, 'layout', eboot_layout)
            if (entry, size) != EBOOT_107:
                problems.append(('other_eboot', f'entry={entry:#x}, image={size:,} bytes'))
            else:  # the base 1.00 param.sfo beside the 1.07 eboot: no 1.07 mods
                version = mod_patches.game_app_version(game)
                if version not in (None, APP_VER_107):
                    problems.append(('old_param', f'sce_sys/param.sfo (APP_VER {version})'))
        except (OSError, ValueError, KeyError, StopIteration) as error:
            problems.append(('unreadable', f'eboot.bin ({error})'))
    title = game_title(game)
    if 'titles' in info:
        if title and title not in info['titles']:
            problems.append(('other_game_title', title))
    elif title and title != TITLE_US and not eu_same_code(game, title):
        problems.append(('other_title', title))
    art = game / 'art'
    missing_art = next((rel for rel in info.get('art_required', ART_REQUIRED) if not (art / rel).is_file()), None)
    if missing_art:
        problems.append(('no_art', f'art/{missing_art}'))
    else:
        try:
            count = _cached(art, 'art_files', lambda path: sum(len(names) for _, _, names in os.walk(path)))
        except OSError:
            count = None
        if count is not None and count < info.get('art_min', ART_MIN_FILES):
            problems.append(('small_art', f'{count:,}'))
    for module in MODULES:
        path = game / 'sce_module' / module
        if not path.is_file():
            problems.append(('missing', f'sce_module/{module}'))
            continue
        try:
            if _cached(path, 'tls', external_tls_relocations):
                problems.append(('old_module', f'sce_module/{module}'))
        except (OSError, ValueError, KeyError, StopIteration) as error:
            problems.append(('unreadable', f'sce_module/{module} ({error})'))
    if not PROBE.is_file():
        problems.append(('not_built', str(PROBE)))
    return problems


def blocking(problems):
    return [problem for problem in problems if problem[0] not in WARNINGS]


def update_ini(path, values):
    """Sets keys in tlg.ini (the in-game menu's file), keeping every other line."""
    lines = path.read_text(encoding='utf-8').splitlines() if path.is_file() else ['# tlg settings']
    seen = set()
    for i, line in enumerate(lines):
        key = line.split('=', 1)[0].strip()
        if key in values:
            lines[i] = f'{key}={values[key]}'
            seen.add(key)
    lines += [f'{k}={v}' for k, v in values.items() if k not in seen]
    path.write_text('\n'.join(lines) + '\n', encoding='utf-8')


# The serial the GPU backend names this game's shader cache after (another region's copy: its
# param.sfo TITLE_ID, read from the game folder).
SHADER_CACHE_SERIALS = ('CUSA00223',)


def shader_cache_serials(settings):
    serial = shader_cache.title_id(settings['game_dir']) if settings.get('game_dir') else None
    return sorted({*SHADER_CACHE_SERIALS, *([serial] if serial else [])})


def gpu_user_dir():
    """Where the GPU backend keeps its caches (shaders, pipelines): the saves folder, on every OS.
    ISS_GPU_USER_DIR/TLG_GPU_USER_DIR move it (the more specific name wins)."""
    return Path(os.environ.get('ISS_GPU_USER_DIR') or os.environ.get('TLG_GPU_USER_DIR') or user_dir())


def shader_cache_size(settings):
    """Bytes of compiled shaders this game has on disk (launcher/shader_cache.py has the paths)."""
    return shader_cache.size(shader_cache_serials(settings), gpu_user_dir())


def clear_shader_cache(settings):
    """Deletes this game's compiled shaders: the next start rebuilds them (longer load, some
    stutter at first). Saves, settings and logs stay. Returns (bytes freed, [(path, error)])."""
    return shader_cache.clear(shader_cache_serials(settings), gpu_user_dir())


def python_command(script):
    """How to run one of scripts/*.py: the packaged executable runs them itself (--script)."""
    if FROZEN:
        return [sys.executable, '--script', str(script)]
    return [sys.executable, str(script)]


def attach_stdio():
    """A windowed Windows executable starts without sys.stdout; inherited pipes still exist."""
    if os.name != 'nt':
        return
    import ctypes
    import msvcrt
    for name, std in (('stdout', -11), ('stderr', -12)):
        if getattr(sys, name) is not None:
            continue
        stream = None
        handle = ctypes.windll.kernel32.GetStdHandle(std)
        if handle and handle != ctypes.c_void_p(-1).value:
            try:
                stream = open(msvcrt.open_osfhandle(handle, os.O_WRONLY), 'w', encoding='utf-8',
                              errors='replace', buffering=1)
            except OSError:
                stream = None
        setattr(sys, name, stream or open(os.devnull, 'w'))


NO_WINDOW = getattr(subprocess, 'CREATE_NO_WINDOW', 0)  # no console flashing for the scripts


def run_script(argv):
    """--script <path> [args]: runs a preparation script inside the packaged executable."""
    import runpy
    attach_stdio()
    script = Path(argv[0])
    sys.argv = [str(script), *argv[1:]]
    sys.path.insert(0, str(script.parent))
    try:
        runpy.run_path(str(script), run_name='__main__')
    except SystemExit as stop:
        if isinstance(stop.code, str):   # sys.exit('reason'): Python prints it to stderr; the packaged script role must too (the benchmark's failure text)
            print(stop.code, file=sys.stderr, flush=True)
        return stop.code if isinstance(stop.code, int) else (0 if stop.code is None else 1)
    except Exception as error:  # noqa: BLE001  never PyInstaller's "unhandled exception" dialog
        import traceback
        traceback.print_exc(file=sys.stderr)
        print(f'{script.name}: {error}', file=sys.stderr, flush=True)  # last line: the reason
        return 1
    return 0


EXTERNAL_TLS = re.compile(r'([\w.-]+\.s?prx): unsupported external TLS relocation')


def step_error(name, output):
    """The error of a failed preparation step: GameError for a known problem with the game files,
    else RuntimeError with the step's last line (its full output goes to the log)."""
    old = EXTERNAL_TLS.search(output)
    if old:
        return GameError('old_module', f'sce_module/{old.group(1)}')
    lines = [line for line in output.splitlines() if line.strip()]
    return RuntimeError(f'{name}: {lines[-1] if lines else "failed"}')


def prepare(settings, log=print):
    """Builds out/boot-linked.bin and out/content.bin; returns the module list that was linked."""
    game = settings['game_dir']
    scripts = PORT_DIR / 'scripts'
    modules = list(MODULES)
    steps = [
        [*python_command(scripts / 'prepare.py'), game, '--out', str(OUT_DIR)],
        [*python_command(scripts / 'link_modules.py'), game, '--out', str(OUT_DIR), '--modules', *modules],
        [*python_command(scripts / 'content_profile.py'), game, '--out', str(OUT_DIR)],
        [*python_command(scripts / 'infamous_patches.py'), game, '--out', str(OUT_DIR),
         '--mods-dir', str(mods_dir()), '--mods-config', str(mods_config())],
    ]
    for step in steps:
        result = subprocess.run(step, cwd=str(scripts), capture_output=True, text=True,
                                creationflags=NO_WINDOW)
        if result.returncode:
            name = next(Path(arg).name for arg in step if arg.endswith('.py'))
            output = (result.stderr or '') + (result.stdout or '')
            for line in output.splitlines():
                log(line)
            raise step_error(name, output)
        for line in result.stdout.splitlines():
            log(line)
    isa_table(log)
    return modules


ISA_TABLE = OUT_DIR / 'isa-rewrite.bin'


def probe_env():
    """The environment tlg-probe needs to start: on Linux the libraries packaged with the port
    (SDL3, FFmpeg, ...) live in out/lib, and the frozen launcher's own LD_LIBRARY_PATH (PyInstaller's
    _internal) is replaced by the one it had at start."""
    env = os.environ.copy()
    if os.name == 'nt' and not (OUT_DIR / 'libZydis.dll').is_file():
        # a development build: its DLLs (Zydis, SDL3, FFmpeg, ...) are on the MSYS2 CLANG64 PATH, as
        # run.py sets for the game; without it `tlg-probe --gamepad` did not start (0xC0000135) and
        # the launcher said no controller was connected
        msys = Path(env.get('MSYS2_ROOT') or r'C:\msys64') / 'clang64' / 'bin'
        if msys.is_dir():
            env['PATH'] = str(msys) + os.pathsep + env.get('PATH', '')
    if os.name != 'nt':
        original = env.pop('LD_LIBRARY_PATH_ORIG', None) if FROZEN else env.get('LD_LIBRARY_PATH')
        bundled = OUT_DIR / 'lib'
        paths = [str(bundled)] if bundled.is_dir() else []
        if original:
            paths.append(original)
        if paths:
            env['LD_LIBRARY_PATH'] = os.pathsep.join(paths)
        else:
            env.pop('LD_LIBRARY_PATH', None)
    return env


def cpu_missing_sets(log=print):
    """Instruction sets `tlg-probe --cpu-features` reports missing ([] when complete); None when the
    probe could not tell (it did not start: the table is then built anyway, see isa_table). A CPU
    that lacks a set nothing can rewrite (AVX and older) stops here (exit 20) with the probe's reason."""
    try:
        result = subprocess.run([str(PROBE), '--cpu-features'], stdin=subprocess.DEVNULL, capture_output=True,
                                text=True, timeout=120, creationflags=NO_WINDOW, env=probe_env())
    except subprocess.SubprocessError as error:
        # Windows players with Intel CPUs met this: the first --cpu-features run went past the
        # timeout (the antivirus scanning the new exe), no table was built and the game stopped on
        # the first SSE4A instruction (exception 0xc000001d). Unknown: build the table anyway.
        log(f'CPU check failed ({error.__class__.__name__}); building the instruction rewrite table anyway')
        return None
    except OSError as error:
        if not PROBE.is_file():
            return []  # no probe yet: check_game reports it
        log(f'CPU check failed ({error}); building the instruction rewrite table anyway')
        return None
    if result.returncode == 20:
        raise RuntimeError(result.stdout.strip() or 'this CPU cannot run the game')
    for line in result.stdout.splitlines():
        if line.startswith('CPU: missing '):
            return [name.strip() for name in line[len('CPU: missing '):].split(',') if name.strip()]
        if line.startswith('CPU: complete'):
            return []
    # Linux players with Intel CPUs met this: the probe could not load its libraries, so the CPU
    # looked complete, no table was built and the game stopped ("no rewrite table matches").
    detail = (result.stderr or result.stdout).strip().splitlines()
    log(f'CPU check failed (exit {result.returncode}): {detail[-1] if detail else "no output"}; '
        'building the instruction rewrite table anyway')
    return None


def red_zone_wanted(env=None):
    """Windows red-zone protection (scripts/red_zone.py, iss_pc #29/#41): on by default on Windows,
    ISS_RED_ZONE_REWRITE=0 turns it off; on Linux only ISS_RED_ZONE_REWRITE=1 (tests) turns it on."""
    env = os.environ if env is None else env
    policy = env.get('ISS_RED_ZONE_REWRITE') or env.get('TLG_RED_ZONE_REWRITE') or ''
    return policy != '0' if os.name == 'nt' else policy == '1'


def isa_table(log=print):
    """ps4_core ISA rewrite (upstream gow3_pc #129): on a CPU without MOVBE, BMI1, LZCNT, F16C or
    SSE4A (SSE4A: every Intel CPU; F16C: Sandy Bridge, #51) the probe replaces those instructions in
    the image, from the table scripts/isa_rewrite.py writes (iced-x86). ISS_ISA_REWRITE=1 (every set)
    or a list such as ISS_ISA_REWRITE=sse4a or =f16c builds it on any CPU (testing), =0 never. The same table carries the
    red-zone protection (red_zone_wanted), so on Windows it is always built; the script keeps a
    table that already matches the image. A failed table is reported and the probe then explains
    what is missing."""
    policy = os.environ.get('ISS_ISA_REWRITE') or os.environ.get('TLG_ISA_REWRITE') or ''
    red_zone = red_zone_wanted()
    if not red_zone:
        ISA_TABLE.unlink(missing_ok=True)  # always matches the boot-linked.bin just written
    missing = cpu_missing_sets(log)
    # None (unknown) builds it too: the probe only rewrites the sets this CPU really lacks.
    if not ((policy and policy != '0') or (policy != '0' and (missing is None or missing)) or red_zone):
        return
    scripts = PORT_DIR / 'scripts'
    result = subprocess.run([*python_command(scripts / 'isa_rewrite.py'), str(OUT_DIR / 'boot-linked.bin'),
                             '--out', str(OUT_DIR), *(['--red-zone'] if red_zone else [])], cwd=str(scripts),
                            capture_output=True, text=True, creationflags=NO_WINDOW)
    if result.returncode:
        ISA_TABLE.unlink(missing_ok=True)
    for line in (result.stdout + result.stderr).splitlines():
        log(line)


def window_icon(settings):
    """The game's own icon0.png converted to BMP (SDL's built-in format) in out/; None if absent."""
    source = Path(settings['game_dir']) / 'sce_sys' / 'icon0.png'
    target = OUT_DIR / 'window_icon.bmp'
    try:
        # Stamped with the source's time: a different dump (or a copy keeping old times) redoes it.
        if source.is_file() and (not target.is_file() or target.stat().st_mtime != source.stat().st_mtime):
            from PIL import Image  # optional: without Pillow the window keeps the default icon
            OUT_DIR.mkdir(parents=True, exist_ok=True)
            Image.open(source).convert('RGB').resize((128, 128)).save(target)
            os.utime(target, (source.stat().st_atime, source.stat().st_mtime))
        return target if target.is_file() else None
    except Exception:
        return None


def pad_glyphs(*, report=None):
    """ISS_GLYPHS for the in-game menu (xbox or nintendo button names) from the first controller
    `tlg-probe --gamepad` finds; None for PlayStation pads, none attached or when it fails.
    ISS_GLYPHS in the environment (playstation, xbox, nintendo) skips the question."""
    if os.environ.get('ISS_GLYPHS'):
        return None
    if report is None:
        try:
            report = subprocess.run([str(PROBE), '--gamepad'], stdin=subprocess.DEVNULL, capture_output=True,
                                    text=True, timeout=10, creationflags=NO_WINDOW, env=probe_env()).stdout
        except (OSError, subprocess.SubprocessError):
            return None
    out = report
    for line in out.splitlines():
        if line.startswith('Gamepad: type='):
            kind = line.split()[1][len('type='):]
            return 'xbox' if kind.startswith('xbox') else 'nintendo' if kind.startswith(('switch', 'joycon')) else None
    return None


def _startup_ini_lines(path):
    """A launch-local input snapshot, never retained between Play requests."""
    try:
        return tuple(Path(path).read_text(encoding='utf-8').splitlines())
    except OSError:
        return ()


def read_ini(path, *, lines=None):
    """The keys of tlg.ini (name -> text); {} when it does not exist."""
    values = {}
    if lines is None:
        lines = _startup_ini_lines(path)
    for line in lines:
        if '=' in line and not line.lstrip().startswith('#'):
            key, value = line.split('=', 1)
            values[key.strip()] = value.strip()
    return values


def experimental_states(settings, *, ini_lines=None):
    """The player's choices of the launcher's "Experimental fixes" window (tlg.ini + settings)."""
    return backports_table.read_states(read_ini(user_dir() / 'tlg.ini', lines=ini_lines), settings)


def save_experimental(settings, states):
    """Writes the choices of the "Experimental fixes" window: tlg.ini keys (the game's own file)
    and the switches kept in settings.json. Shared by the Tk and Qt launchers."""
    user_dir().mkdir(parents=True, exist_ok=True)
    ini_path = user_dir() / 'tlg.ini'
    updates = backports_table.ini_updates(states)
    # A temporal mode renders below the output, so it needs a native output preset (the game ignores it
    # otherwise): choosing a mode with the output off starts at 1080p, the player can change it under Output.
    by_id = {i.id: i for i in backports_table.ITEMS}
    mode = backports_table.effective(by_id['menu:iss_temporal_mode'], states)
    if (backports_table.effective(by_id['menu:iss_temporal'], states) == '1' and mode != '0'
            and read_ini(ini_path).get('iss_native_output', '0').strip() == '0'):
        updates['iss_native_output'] = '1'
    backports_table.write_ini(ini_path, updates)
    for item in backports_table.ITEMS:
        if item.store == 'launcher':  # already handled by build_env (settings.json)
            value = backports_table.effective(item, states)
            settings[item.key] = value != '0'
    save_settings(settings)


# GPU switches fixed on 2026-11-23 (removed from both launchers): read GPU results ahead off (made
# smoke and glow flicker), write without waiting on, deferred readbacks on, stale readbacks off
# (one-frame-old data), command thread sleeps while waiting on (frees a core on small CPUs).
# Environment beats tlg.ini, so a key an older version left there cannot change them either.
# Also fixed (2026-11-23): asynchronous shader compile off (skipped draws make objects flash) and
# loading cached pipelines in the background on. Both are read by this port's renderer only;
# renderer v2 never skips draws and always preloads in the background.
LOCKED_GPU_ENV = {'ISS_EAGER_READBACK': '0', 'ISS_WRITE_MERGE': '1', 'ISS_DEFERRED_READBACK': '1',
                  'ISS_STALE_READBACK': '0', 'ISS_DRAIN_SLEEP': '1',
                  'ISS_ASYNC_SHADERS': '0', 'ISS_BACKGROUND_WARMUP': '1'}


def build_env(settings, extra=None, *, resolved_language=None, ini_lines=None, pad_report=None):
    env = dict(os.environ)
    for key, value in DEFAULT_ENV.items():
        env.setdefault(key, value)  # explicit ISS_* in the environment always win
    # Renderer v2 computes the texture budget itself (what the card leaves after everything else);
    # this port's renderer always takes the number.
    budget = 'auto' if settings.get('vram_auto', True) and renderer_v2(settings) else str(int(settings['vram_budget_mb']))
    env['ISS_GC_BUDGET_MB'] = os.environ.get('ISS_GC_BUDGET_MB', budget)
    env['ISS_READBACKS'] = os.environ.get('ISS_READBACKS', str(settings.get('gpu_readbacks', '2')))
    # 2026-11-23: these GPU switches are fixed (no longer in the launchers); saved older choices are
    # ignored. Only ISS_/TLG_ set outside the launcher (test scripts) still change them; see LOCKED_GPU_ENV.
    for key, value in LOCKED_GPU_ENV.items():
        env[key] = os.environ.get(key, value)
    # HDR (2026-11-23): renderer v2 offers the game's HDR10 option only with BB_HDR=1 (and Windows HDR on).
    # It was only ever set in a test copy's defaults.env; the Graphics screen's "Allow HDR" switch sets it now.
    env['BB_HDR'] = os.environ.get('BB_HDR', '1' if settings.get('allow_hdr', True) else '0')
    env['ISS_STICK_DEADZONE'] = os.environ.get('ISS_STICK_DEADZONE', f"{int(settings.get('stick_deadzone', 10)) / 100:.2f}")
    for name, value in padsettings.environment(settings).items():   # mouse touchpad mode, TLG_KEY_MAP
        env.setdefault(name, value)
    env['ISS_LANGUAGE'] = os.environ.get('ISS_LANGUAGE', str(GAME_LANGUAGES[resolve_game_language(settings) if resolved_language is None else resolved_language]))
    if settings.get('ui_language', 'auto') != 'auto':
        env['ISS_UI_LANG'] = settings['ui_language']
    env['ISS_CONFIG'] = str(user_dir() / 'tlg.ini')
    dlc = addons.labels(user_dir() / 'dlc')
    # First Light asks for its "full game" entitlement at every start (an error screen without it);
    # the port answers it offline, as for the player's own add-ons.
    dlc = [*dlc, *(label for label in GAMES[_game].get('addcont', ()) if label not in dlc)]
    if dlc:
        env.setdefault('ISS_ADDCONT_LABELS', ','.join(dlc))
        env.setdefault('TLG_ADDCONT_LABELS', env['ISS_ADDCONT_LABELS'])
    # Window name, app id (matches infamous-pc.desktop for Alt+Tab and the dock) and icon.
    env.setdefault('ISS_APP_NAME', GAMES[_game]['name'])
    env.setdefault('ISS_APP_ID', 'infamous-pc')
    icon = window_icon(settings)
    if icon:
        env.setdefault('ISS_WINDOW_ICON', str(icon))
    glyphs = pad_glyphs(report=pad_report)
    if glyphs:
        env.setdefault('ISS_GLYPHS', glyphs)
    restart = f'"{sys.executable}" --play' if FROZEN else f'"{sys.executable}" "{Path(__file__).resolve()}"'
    env.setdefault('ISS_RESTART_COMMAND', restart)
    # Linux package: the libraries built with the port (SDL3, FFmpeg, ...) are in out/lib.
    if os.name != 'nt':
        libraries = probe_env().get('LD_LIBRARY_PATH')
        if libraries:
            env['LD_LIBRARY_PATH'] = libraries
        else:
            env.pop('LD_LIBRARY_PATH', None)
    # Shaders and pipelines beside the saves (the GPU reads it when it starts; before, Linux used
    # shadPS4's ~/.local/share/shadPS4 and Windows <saves>/user).
    env['TLG_GPU_USER_DIR'] = str(gpu_user_dir())
    # Experimental fixes (BPnn) and A/B switches the player changed: ISS_<name>=0/1 (the probe
    # copies them to TLG_). Untouched ones add nothing; ISS_/TLG_ set outside the launcher win.
    env.update(backports_table.environment(experimental_states(settings, ini_lines=ini_lines), os.environ))
    for key, value in LOCKED_GPU_ENV.items():   # an old saved stale/drain choice must not undo the lock
        tlg = 'TLG_' + key[len('ISS_'):]
        value = os.environ.get(key, os.environ.get(tlg, value))
        env[key] = env[tlg] = value              # both names, so whichever the game reads agrees
    if renderer_v2(settings):
        for key, value in renderer_v2_env(settings).items():
            if key not in os.environ:
                env[key] = value
    if extra:
        env.update(extra)
    # The Mods checkbox is authoritative, including when an older session script
    # leaves scale variables in the launcher's inherited environment.
    env.update(camera_mod_environment())
    env['ISS_CAMERA_PREVENT_PITCH_SLOWDOWN'] = '1' if camera_pitch_mod_enabled() else '0'
    return env


def new_log():
    LOG_DIR.mkdir(parents=True, exist_ok=True)
    log = LOG_DIR / f'run-{datetime.datetime.now():%Y%m%d-%H%M%S}.log'
    latest = LOG_DIR.parent / 'last_run.log'
    try:
        if latest.is_symlink() or latest.exists():
            latest.unlink()
        latest.symlink_to(log)
    except OSError:
        pass
    for old in sorted(LOG_DIR.glob('run-*.log'), reverse=True)[KEEP_LOGS:]:
        old.unlink(missing_ok=True)
    return log


def desktop_env():
    """Environment for the programs the launcher opens for the player (browser, file manager).
    The frozen launcher runs with PyInstaller's LD_LIBRARY_PATH (its _internal folder); a browser
    started with it loads the launcher's libraries instead of the system's and dies silently
    (Linux package: the YouTube, Discord and sponsor links did nothing)."""
    env = os.environ.copy()
    if os.name != 'nt' and FROZEN:
        original = env.pop('LD_LIBRARY_PATH_ORIG', None)
        if original:
            env['LD_LIBRARY_PATH'] = original
        else:
            env.pop('LD_LIBRARY_PATH', None)
    return env


def open_external(target):
    """Opens a URL or a local path with the system's handler, detached from the launcher.
    Returns True when a handler was started."""
    target = str(target)
    try:
        if os.name == 'nt':
            os.startfile(target)  # noqa: S606 (the player's own link or folder)
            return True
        opener = 'open' if sys.platform == 'darwin' else 'xdg-open'
        subprocess.Popen([opener, target], env=desktop_env(), stdin=subprocess.DEVNULL,
                         stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL, start_new_session=True)
        return True
    except OSError:
        try:
            import webbrowser
            return bool(webbrowser.open(target))
        except Exception:
            return False


def detach_options():
    """Popen options that make the game an independent process: closing the launcher (or its
    terminal) does not reach it. Linux: its own session. Windows: its own process group and no
    console at all (stdout/stderr go to the log file, so nothing needs one)."""
    if os.name == 'nt':
        return {'creationflags': subprocess.CREATE_NEW_PROCESS_GROUP | subprocess.DETACHED_PROCESS}
    return {'start_new_session': True}


def wait_for_exit(pid):
    """Blocks until process pid ends (no window, no Qt: a closed launcher's watcher)."""
    if os.name == 'nt':
        import ctypes
        kernel = ctypes.windll.kernel32
        handle = kernel.OpenProcess(0x00100000, False, int(pid))   # SYNCHRONIZE
        if handle:
            kernel.WaitForSingleObject(handle, 0xFFFFFFFF)
            kernel.CloseHandle(handle)
        return
    while True:
        try:
            os.kill(int(pid), 0)
        except ProcessLookupError:
            return
        except PermissionError:
            pass
        try:   # a zombie (exited, not yet reaped) counts as ended
            if Path(f'/proc/{int(pid)}/stat').read_text().split(') ', 1)[1][:1] == 'Z':
                return
        except (OSError, IndexError):
            pass
        time.sleep(1.0)


def reopen_after(pid):
    """Starts a detached watcher that opens the launcher again once the game (pid) exits."""
    if FROZEN:
        cmd = [sys.executable, '--reopen-after', str(pid)]
    else:
        cmd = [sys.executable, str(Path(__file__).resolve().parent / 'infamous_launcher_qt.py'),
               '--reopen-after', str(pid)]
    try:
        subprocess.Popen(cmd, env=desktop_env(), stdin=subprocess.DEVNULL, stdout=subprocess.DEVNULL,
                         stderr=subprocess.DEVNULL, **detach_options())
        return True
    except OSError:
        return False


GPU_PREFERENCE_KEY = r'Software\Microsoft\DirectX\UserGpuPreferences'


def gpu_preference_text(current):
    """The registry text with GpuPreference=2 (high performance), other fields kept."""
    fields = [f for f in (current or '').split(';') if f and not f.startswith('GpuPreference=')]
    return ';'.join(fields + ['GpuPreference=2']) + ';'


def prefer_dedicated_gpu(exe):
    """Windows only (2026-11-23): marks the game's exe "High performance" in Windows' per-app
    graphics settings (Settings > System > Display > Graphics; the same registry value that page
    writes, in the player's own HKEY_CURRENT_USER). On a PC with built-in graphics and a graphics
    card, Windows and the NVIDIA/AMD hybrid drivers then give the game the card. The game itself
    also picks a dedicated card first whenever Vulkan lists one. Never fatal."""
    if os.name != 'nt':
        return
    try:
        import winreg
        name = str(Path(exe).resolve())
        with winreg.CreateKeyEx(winreg.HKEY_CURRENT_USER, GPU_PREFERENCE_KEY, 0,
                                winreg.KEY_READ | winreg.KEY_WRITE) as key:
            try:
                current = winreg.QueryValueEx(key, name)[0]
            except FileNotFoundError:
                current = ''
            wanted = gpu_preference_text(current)
            if current != wanted:
                winreg.SetValueEx(key, name, 0, winreg.REG_SZ, wanted)
                print(f'Graphics preference: {Path(exe).name} set to High performance (was {current or "not set"})',
                      flush=True)
    except Exception as error:      # noqa: BLE001
        print(f'Graphics preference: not set ({error})', flush=True)


def raise_open_file_limit():
    """Linux: lifts the open-file limit to its hard maximum; the game inherits it. A desktop session
    starts programs with a soft limit of 1024 (systemd DefaultLimitNOFILESoft), and renderer v2
    goes past it while it preloads the pipelines: SDL then fails to create the window's buffer
    file ("Too many open files") and the game crashes before its window opens."""
    if os.name == 'nt':
        return
    try:
        import resource
        soft, hard = resource.getrlimit(resource.RLIMIT_NOFILE)
        if hard != resource.RLIM_INFINITY and soft < hard:
            resource.setrlimit(resource.RLIMIT_NOFILE, (hard, hard))
    except (ImportError, OSError, ValueError):
        pass


def launch(settings, seconds=0, extra_env=None):
    """Writes the in-game settings, starts the game; returns (process, log path).
    The game writes stdout and stderr straight into the log file (no pipe, nobody reads it while
    the game runs), and runs detached from the launcher; the caller may follow the file with
    logtail.LogTail and wait() for the exit code."""
    data = user_dir()
    data.mkdir(parents=True, exist_ok=True)
    # The in-game overlay's Mods page reads this game's mod list from overlay-mods.json (2026-11-23).
    from publish_mod_catalogue import publish_mod_catalogue
    publish_mod_catalogue(sys.modules[__name__], settings)
    update_ini(data / 'tlg.ini', {
        'display_mode': str(settings['display_mode']).lower(),  # the game's keys: windowed|borderless|fullscreen
        'vsync': int(bool(settings['vsync'])),
        'show_fps': int(bool(settings['show_fps'])),
    })
    log = new_log()
    note = savemanager.backup_before_play(data)   # saves copied aside before every start (and to the extra folder)
    if note:
        print(note, flush=True)
    probe = V2_PROBE if renderer_v2(settings) else PROBE
    if probe == V2_PROBE:
        print('Renderer v2 (port/gpu_v2)', flush=True)
    cmd = [str(probe), str(OUT_DIR / 'boot-linked.bin'), '--app0', settings['game_dir'],
           '--user', str(data), '--content-profile', str(OUT_DIR / 'content.bin'),
           '--patches', str(OUT_DIR / 'patches.bin'), '--timeout', str(int(seconds))]
    extra_env = dict(extra_env or {})
    concrete_bank = extra_env.pop(iss_controller_feedback.BANK_MOUNT_KEY, None)
    if concrete_bank:
        for root in ('/app0', '/hostapp'):
            cmd += ['--mount', f'{root}/art/cache/common_sound.sprig.xpps={concrete_bank}']
    from touchpad_prompts import prepare_launch
    # Take inputs after update_ini; share only within this launch. Each consumer
    # keeps its original parsing rules. No persistent metadata validity shortcut.
    ini_lines = _startup_ini_lines(data / 'tlg.ini')
    language = resolve_game_language(settings)
    discovery = {}  # output of this launch's probe only; no cross-launch cache
    cmd += prepare_launch(settings, data, PROBE, probe_env(), NO_WINDOW,
                          ini_lines=ini_lines, resolved_language=language, discovery=discovery)
    if ISA_TABLE.is_file():
        cmd += ['--isa-rewrite', str(ISA_TABLE)]
    prefer_dedicated_gpu(probe)
    raise_open_file_limit()
    env = build_env(settings, extra_env, resolved_language=language, ini_lines=ini_lines,
                    pad_report=discovery.get('pad_report'))
    if probe == V2_PROBE:
        # Lighting performance (Revision 2): the lighting shader ce1675e0 rebuilt once from the player's own translated
        # module with the pinned tools in tools/shader-local, before the game starts (shader_local.py). Any failure, or
        # ISS_LIGHTING_LOCAL=0, keeps the original shader; nothing derived from the game ships with the port.
        try:   # never keeps the game from starting, even with a partial install (module or tools missing)
            import shader_local
            env.update(shader_local.prepare(data, PORT_DIR, environ=env, log=lambda line: print(line, flush=True),
                                            log_dir=LOG_DIR, title=game_title(settings['game_dir'])))
        except Exception as error:
            print(f'Local lighting shader: unavailable ({type(error).__name__}); original shader', flush=True)
    with open(log, 'wb') as out:   # the child keeps its own copy of the descriptor
        # First lines of every log: this PC's hardware and the launcher benchmark's latest result (bench_results.py), so a
        # log attached to a problem report tells what the PC does. Never keeps the game from starting.
        try:
            import bench_results
            out.write(('\n'.join(bench_results.header_lines(userdata.user_dir(PORT_DIR))) + '\n').encode('utf-8'))
            out.flush()
        except Exception as error:
            out.write(f'Hardware: unknown ({error})\n'.encode('utf-8', 'replace'))
            out.flush()
        process = subprocess.Popen(cmd, cwd=str(data), env=env,
                                   stdin=subprocess.DEVNULL, stdout=out, stderr=subprocess.STDOUT,
                                   **detach_options())
    return process, log





def main(argv=None):
    argv = sys.argv[1:] if argv is None else argv
    game_option, argv = take_game_option(argv)
    attach_stdio()
    seconds = int(argv[0]) if argv and argv[0].isdigit() else 0
    settings = load_settings()
    if game_option:
        select_game_for_folder(settings, game_option)
        os.environ['ISS_RESTART_COMMAND'] = restart_command(game_option)
    if os.environ.get('ISS_GAME_DIR'):
        settings['game_dir'] = os.environ['ISS_GAME_DIR']
    if game_option:
        settings['game_dir'] = game_option
    if argv[:1] == ['--clear-shader-cache']:
        freed, failures = clear_shader_cache(settings)
        print(f'Cache de shaders: {shader_cache.human_size(freed)} liberados', flush=True)
        for path, error in failures:
            print(f'NÃ£o apagado (em uso? feche o jogo): {path}: {error}', file=sys.stderr)
        return 1 if failures else 0
    problems = check_game(settings['game_dir'])
    for kind, detail in problems:
        if kind in TEXT:
            print(message(kind, detail=detail), file=sys.stderr)
        else:
            print(f'{"Compile primeiro / Build first" if kind == "not_built" else "Faltando / Missing"}: {detail}',
                  file=sys.stderr)
    if blocking(problems):
        return 1
    try:
        prepare(settings, log=lambda line: None)
        # Import here: precompile itself imports this module. The direct --play path
        # must use the same first-start job generation as the Qt/Tk interfaces.
        import precompile
        outcome = precompile.prepare_jobs(settings)
        print(f'Precompile jobs: {outcome}', flush=True)
        if outcome == 'cancelled':
            return 1
    except RuntimeError as error:  # GameError included: a message, never a traceback
        print(error, file=sys.stderr)
        return 1
    application = qt_application()
    process, log = launch(settings, seconds)
    if application is not None:
        application.shutdown()   # no event loop runs while the game does
    print(f'Rodando (log: {log})', flush=True)
    tail = logtail.LogTail(log, max_lines=1)
    try:
        while process.poll() is None:      # echo the log file to the terminal, once a second
            for line in tail.poll():
                sys.stdout.write(line + '\n')
            sys.stdout.flush()
            time.sleep(1)
    except KeyboardInterrupt:              # the game is detached: Ctrl+C in the terminal stops it here
        process.terminate()
    for line in tail.poll(final=True):
        sys.stdout.write(line + '\n')
    sys.stdout.flush()
    return process.wait()


# DualSense controller output (2026-11-06): lightbar, controller-speaker routing/gain and the added
# Concrete cue. Wraps launch() for Renderer v2 on Windows; see iss_controller_feedback.py.
import iss_controller_feedback
iss_controller_feedback.install(globals())



def take_game_option(argv):
    """Splits `--game PATH` (or `--game=PATH`) off argv: returns (path or None, the other arguments).
    Lets a launcher or a shortcut name the game folder without touching the saved settings."""
    rest = []
    path = None
    items = iter(argv)
    for item in items:
        if item == '--game':
            path = next(items, None)
        elif item.startswith('--game='):
            path = item[len('--game='):]
        else:
            rest.append(item)
    return path or None, rest

def select_game_for_folder(settings, path):
    """With --game, in builds that have both games (they define select_game): the profile and the
    game checks follow the folder's own title ID. The saved game choice is not changed."""
    select = globals().get('select_game')
    if select is None:
        return
    title = game_title(path)
    if not title:
        return
    game = 'first_light' if title in GAMES['first_light']['titles'] else 'second_son'
    if game == current_game():
        return
    saved = settings.get('game', 'second_son')
    settings['game'] = game
    select(settings)
    settings['game'] = saved
    auto_native_output(settings)  # first run of this game; it saves the settings, with the saved choice
    settings['game'] = game

def restart_command(game_option):
    """The in-game "apply and restart" command line (Windows) that keeps --game."""
    script = [] if FROZEN else [str(Path(__file__).resolve())]
    play = ['--play'] if FROZEN else []
    return subprocess.list2cmdline([sys.executable, *script, *play, '--game', game_option])

def qt_application():
    """The launcher window's Qt application, without a window (--play): preparing the custom button
    prompts needs one, and without it the game starts with the original prompts. None without PySide6,
    or on Linux without a display (Qt would abort the process there)."""
    if os.name != 'nt' and not (os.environ.get('DISPLAY') or os.environ.get('WAYLAND_DISPLAY')):
        return None
    try:
        from PySide6.QtGui import QGuiApplication
    except ImportError:
        return None
    return QGuiApplication.instance() or QGuiApplication(sys.argv[:1])

if __name__ == '__main__':
    sys.exit(main())
