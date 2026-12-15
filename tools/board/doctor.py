#!/usr/bin/env python3
"""bin/figos doctor: is this computer ready for figOS, and the exact command for each thing that isn't.

  figos doctor [--board] [--port PORT] [--probe] [--json]

Two parts: the simulator (Python, a C compiler, zlib, SDL2 …) and the board (ESP-IDF 5.5.2, esptool, pyserial, the
port). The simulator needs no ESP-IDF. Without --board it exits 1 only when the simulator isn't ready, and the board's
missing things are listed with their fixes; with --board it exits 1 when either part isn't ready. Optional things are
listed with what they're for. It never opens the board's serial port unless --probe asks: then it reads the running
firmware's version through the serial reader."""
import importlib.util, json, os, re, shutil, stat, subprocess, sys

HERE = os.path.dirname(os.path.abspath(__file__))
FIGOS = os.path.dirname(os.path.dirname(HERE))
_spec = importlib.util.spec_from_file_location('figos_boards', os.path.join(HERE, 'boards.py'))
boards = importlib.util.module_from_spec(_spec)
_spec.loader.exec_module(boards)

IDF_PIN = '5.5.2'            # the ESP-IDF version figOS is built and tested with; dependencies.lock was solved with it
OK, FAIL, WARN = 'ok', 'FAIL', 'warn'
MAC = sys.platform == 'darwin'
WIN = sys.platform == 'win32'
MSYS2 = os.environ.get('MSYS2_ROOT') or r'C:\msys64'
# the simulator's tools on Windows: MSYS2's clang64 packages (bin/figos runs make there)
MSYS2_PACKAGES = ('make vim mingw-w64-clang-x86_64-clang mingw-w64-clang-x86_64-SDL2 mingw-w64-clang-x86_64-zlib '
                  'mingw-w64-clang-x86_64-curl mingw-w64-clang-x86_64-ffmpeg mingw-w64-clang-x86_64-resvg')


def fix(mac, linux, win):
    return mac if MAC else win if WIN else linux


def run(*cmd, env=None):
    """A tool's first line of output, or None. Run from / with -I where it's Python: tools/board/serial.py must never be
    the `serial` a Python here imports."""
    try:
        r = subprocess.run(cmd, capture_output=True, text=True, timeout=20, cwd='/', env=env)
    except (OSError, subprocess.TimeoutExpired):
        return None
    out = (r.stdout + r.stderr).strip()
    return out.splitlines()[0] if r.returncode == 0 and out else None


def version_tuple(s):
    m = re.search(r'(\d+)\.(\d+)(?:\.(\d+))?', s or '')
    return tuple(int(x or 0) for x in m.groups()) if m else None


def idf_path(): return boards.idf_path()


def idf_version(path):
    try: return open(os.path.join(path, 'version.txt')).read().strip().lstrip('v')
    except OSError: pass
    try:
        t = open(os.path.join(path, 'tools/cmake/version.cmake')).read()
        return '.'.join(re.search(rf'IDF_VERSION_{k} (\d+)', t).group(1) for k in ('MAJOR', 'MINOR', 'PATCH'))
    except (OSError, AttributeError):
        return None


def idf_python(): return boards.idf_python()


def check_idf(add):
    path = idf_path()
    # (Windows: PowerShell, from a plain PowerShell window: ESP-IDF's install.ps1 refuses to run inside MSYS or Git Bash)
    inst = f'{os.path.join(path, "install.ps1")} esp32s3' if WIN else f'{path}/install.sh esp32s3'
    clone = f'git clone -b v{IDF_PIN} --recursive --depth 1 --shallow-submodules https://github.com/espressif/esp-idf.git {path}'
    install = (f'New-Item -ItemType Directory -Force {os.path.dirname(path)}; {clone}; {inst}' if WIN
               else f'mkdir -p {os.path.dirname(path)} && {clone} && {inst}')
    v = idf_version(path)
    if v is None:
        add('ESP-IDF', FAIL, f'none at {path} (IDF_PATH to use another folder)', install); return
    if v != IDF_PIN:
        sep = '; ' if WIN else ' && '
        add('ESP-IDF', FAIL, f'{v} at {path}; figOS is pinned to {IDF_PIN}',
            sep.join([f'git -C {path} fetch --depth 1 origin tag v{IDF_PIN}', f'git -C {path} checkout v{IDF_PIN}',
                      f'git -C {path} submodule update --init --recursive --depth 1', inst]))
        return
    add('ESP-IDF', OK, f'{v} at {path}')
    py = idf_python()
    tools = os.path.join(os.environ.get('IDF_TOOLS_PATH') or os.path.expanduser(os.path.join('~', '.espressif')), 'tools', 'xtensa-esp-elf')
    if not py or not os.path.exists(py) or not os.path.isdir(tools):
        add('ESP-IDF tools', FAIL, 'its Python environment or the ESP32-S3 compiler is not installed', inst); return
    add('ESP-IDF tools', OK, 'the ESP32-S3 compiler and Python environment')
    et = run(py, '-I', '-m', 'esptool', 'version')
    add('esptool', OK if et else FAIL, et or 'ESP-IDF\'s Python has no esptool', None if et else inst)
    ser = run(py, '-I', '-c', 'import serial; print(serial.__version__)')
    add('pyserial', OK if ser else FAIL, ser or 'ESP-IDF\'s Python has no pyserial', None if ser else f'{py} -m pip install pyserial')


def check_python(add):
    v = sys.version_info
    good = v >= (3, 9)
    add('Python', OK if good else FAIL, f'{v.major}.{v.minor}.{v.micro}', None if good else
        fix('brew install python', 'sudo apt install python3', 'winget install -e --id Python.Python.3.13'))


def check_node(add):
    want = json.load(open(os.path.join(FIGOS, 'link/js/package.json')))['engines']['node'].lstrip('>=')
    fix_ = fix('brew install node', 'https://nodejs.org: install the current release', 'winget install -e --id OpenJS.NodeJS')
    v = run('node', '--version')
    if not v: add('Node.js', WARN, f'not found; figOS Link hosts need {want} or newer', fix_); return
    if version_tuple(v) < version_tuple(want): add('Node.js', WARN, f'{v}; figOS Link hosts need {want} or newer', fix_); return
    add('Node.js', OK, v)
    if not os.path.isdir(os.path.join(FIGOS, 'link/js/node_modules/@noble')):
        add('Link libraries', WARN, 'link/js has no dependencies installed', f'cd {FIGOS}/link/js && npm ci')
    else: add('Link libraries', OK, 'link/js/node_modules')


def check_tools(add):
    add('git', OK if shutil.which('git') else FAIL, shutil.which('git') or 'not found', None if shutil.which('git') else
        fix('xcode-select --install', 'sudo apt install git', 'winget install -e --id Git.Git'))
    if WIN: check_msys2(add); return
    cc, mk = shutil.which('clang'), shutil.which('make')
    missing = [n for n, p in (('clang', cc), ('make', mk)) if not p]
    add('clang, make', FAIL if missing else OK, f'not found: {", ".join(missing)}' if missing else cc,
        fix('xcode-select --install', linux_install('clang make'), None) if missing else None)
    if cc:     # tools/host links -lz (the PNG writer); macOS's SDK has it, Linux needs its headers
        try:
            r = subprocess.run([cc, '-x', 'c', '-', '-o', os.devnull, '-lz'], input='#include <zlib.h>\nint main(void){return !zlibVersion();}\n',
                               capture_output=True, text=True, timeout=60)
            z = r.returncode == 0
        except (OSError, subprocess.TimeoutExpired):
            z = False
        add('zlib', OK if z else FAIL, 'zlib.h and -lz' if z else 'clang can\'t build against zlib (zlib.h, -lz)',
            None if z else fix('xcode-select --install', linux_install('zlib'), None))
    add('xxd', OK if shutil.which('xxd') else FAIL, shutil.which('xxd') or 'not found: the build embeds the fonts with it',
        None if shutil.which('xxd') else fix('xcode-select --install', linux_install('xxd'), None))
    for tool, what, pkg in (('sdl2-config', 'the simulator\'s window', 'sdl2'), ('ffmpeg', 'GIFs and films', 'ffmpeg'),
                            ('resvg', 'app icons (tools/gen-app-icons.py)', 'resvg')):
        add(tool, OK if shutil.which(tool) else WARN, shutil.which(tool) or f'not found: {what} need it',
            None if shutil.which(tool) else fix(f'brew install {pkg}', linux_install(pkg), None))


# Linux: the package names on Debian and Ubuntu (apt), Fedora (dnf) and Arch (pacman); README.md, Linux
LINUX_PACKAGES = {
    'clang make': ('clang make', 'clang make', 'clang make'),
    'zlib': ('zlib1g-dev', 'zlib-devel', 'zlib'),
    'xxd': ('xxd', 'vim-common', 'vim'),
    'sdl2': ('libsdl2-dev', 'SDL2-devel', 'sdl2'),
    'ffmpeg': ('ffmpeg', 'ffmpeg-free', 'ffmpeg'),
    'resvg': (None, None, 'resvg'),
}


def linux_install(what):
    """The install command for this Linux's package manager (or all three when none is found)."""
    apt, dnf, pac = LINUX_PACKAGES[what]
    if what == 'resvg' and not shutil.which('pacman'):
        return 'cargo install resvg   # (Rust\'s cargo; Arch: sudo pacman -S resvg)'
    if shutil.which('apt-get'): return f'sudo apt install {apt}'
    if shutil.which('dnf'): return f'sudo dnf install {dnf}'
    if shutil.which('pacman'): return f'sudo pacman -S --needed {pac}'
    return f'sudo apt install {apt}   # Fedora: sudo dnf install {dnf}; Arch: sudo pacman -S {pac}'


def check_msys2(add):
    """Windows: the simulator and the tests build in MSYS2's clang64 (bin/figos finds it at C:\\msys64, or MSYS2_ROOT)."""
    pacman = os.path.join(MSYS2, 'usr', 'bin', 'pacman.exe')
    install = f'{pacman} -S --needed --noconfirm {MSYS2_PACKAGES}'
    if not os.path.isfile(pacman):
        add('MSYS2', FAIL, f'none at {MSYS2} (MSYS2_ROOT to use another folder): the simulator and tests build there',
            f'winget install -e --id MSYS2.MSYS2; {install}'); return
    add('MSYS2', OK, MSYS2)
    c64, usr = os.path.join(MSYS2, 'clang64', 'bin'), os.path.join(MSYS2, 'usr', 'bin')
    need = [('clang', c64, 'clang.exe'), ('make', usr, 'make.exe'), ('xxd', usr, 'xxd.exe')]
    missing = [n for n, d, f in need if not os.path.isfile(os.path.join(d, f))]
    add('clang, make', FAIL if missing else OK, f'missing: {", ".join(missing)}' if missing else f'{c64}, {usr}', install if missing else None)
    for tool, f, what in (('SDL2', 'sdl2-config', 'the simulator\'s window'), ('ffmpeg', 'ffmpeg.exe', 'GIFs and films'),
                          ('resvg', 'resvg.exe', 'app icons (tools/gen-app-icons.py)')):
        p = os.path.join(c64, f)
        add(tool, OK if os.path.isfile(p) else WARN, p if os.path.isfile(p) else f'not found: {what} need it', None if os.path.isfile(p) else install)


def check_board(add, explicit, probe, listing=None):
    fix_none = 'plug the board in with a data cable and turn it on (the bottom button)'
    found = boards.ports() if listing is None else listing
    try: port = boards.pick(explicit, found)
    except boards.BoardError as e:
        if e.code == boards.EXIT_SEVERAL:
            add('Board', FAIL, str(e), f'bin/figos doctor --port {found[0]}')
        else:
            add('Board', WARN, 'none on USB: fine for the simulator', fix_none)
        return None
    if not boards.port_exists(port):
        add('Board', FAIL, f'{port} does not exist', 'bin/figos-board ports'); return None
    if not WIN and not os.access(port, os.R_OK | os.W_OK):
        group = 'dialout'                       # the serial device's group: dialout on Debian and Fedora, uucp on Arch
        try:
            st = os.stat(port)
            if stat.S_ISCHR(st.st_mode) and st.st_gid: group = __import__('grp').getgrgid(st.st_gid).gr_name
        except (ImportError, KeyError, OSError): pass
        add('Board', FAIL, f'{port}: no permission to use it', f'sudo usermod -aG {group} "$USER"   # then log out and in again'); return None
    add('Board', OK, f'{port} (not opened)' if not probe else port)
    if probe:
        v = run(sys.executable, os.path.join(FIGOS, 'bin', 'figos-board'), '--port', port, 'version')
        add('Firmware', OK if v else WARN, v or 'no answer from the console', None if v else 'bin/figos-board log')
    return port


SECTIONS = (('simulator', 'Simulator', 'the simulator and the tests (bin/figos sim, check)'),
            ('board', 'Board', 'building for a board and flashing it (ESP-IDF)'),
            ('link', 'figOS Link hosts', 'optional: host apps on this computer'))


def main(argv):
    probe, as_json, board = '--probe' in argv, '--json' in argv, '--board' in argv
    explicit = argv[argv.index('--port') + 1] if '--port' in argv and argv.index('--port') + 1 < len(argv) else None
    res, section = [], ['simulator']
    def add(name, state, detail, fix=None):
        res.append({'section': section[0], 'name': name, 'state': state, 'detail': detail, 'fix': fix})
    check_python(add); check_tools(add)
    section[0] = 'board'; check_idf(add); check_board(add, explicit, probe)
    section[0] = 'link'; check_node(add)
    failed = lambda sec: [r for r in res if r['section'] == sec and r['state'] == FAIL]
    sim_bad, board_bad = failed('simulator'), failed('board')
    bad = sim_bad + (board_bad if board else [])
    if as_json:
        print(json.dumps({'ok': not bad, 'simulator_ok': not sim_bad, 'board_ok': not board_bad, 'idf_pin': IDF_PIN,
                          'checks': res}, indent=1))
        return 1 if bad else 0
    for sec, title, what in SECTIONS:
        print(f'{title}: {what}')
        for r in res:
            if r['section'] != sec: continue
            # a board's missing thing doesn't fail the simulator's verdict: "need" there, FAIL with --board
            state = 'need' if r['state'] == FAIL and sec == 'board' and not board else r['state']
            print(f'  {state:5} {r["name"]:15} {r["detail"]}')
            if r['fix']: print(f'        fix: {r["fix"]}')
    things = lambda n: f'{n} thing{"s" if n > 1 else ""}'
    if sim_bad:
        print(f'The simulator is not ready: {things(len(sim_bad))} to fix under Simulator.')
    else:
        print('The simulator is ready: bin/figos sim')
    idf_bad = [r for r in board_bad if r['name'] != 'Board']
    if not board_bad:
        print('The board tools are ready: bin/figos-board flash')
    elif idf_bad and not board:
        print(f'ESP-IDF {IDF_PIN} is needed only to build for a board: the fixes are under Board '
              f'(bin/figos doctor --board exits 1 until they are done).')
    else:
        print(f'The board tools are not ready: {things(len(board_bad))} to fix under Board.')
    return 1 if bad else 0


if __name__ == '__main__':
    sys.exit(main(sys.argv[1:]))
