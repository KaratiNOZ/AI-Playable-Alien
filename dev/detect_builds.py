"""Detect installed Alien: Isolation builds (Steam/GOG/Epic) and print their PE stamps."""
import json
import struct
import winreg
from pathlib import Path

CANDIDATES = [
    r'C:\Program Files (x86)\Steam\steamapps\common\Alien Isolation\AI.exe',
    r'C:\Games\Alien Isolation\AI.exe',
    r'C:\GOG Games\Alien Isolation\AI.exe',
    r'C:\Program Files\Epic Games\AlienIsolation\AI.exe',
    r'C:\Program Files (x86)\Epic Games\AlienIsolation\AI.exe',
]


def stamp(path):
    b = Path(path).read_bytes()
    pe = struct.unpack_from('<I', b, 0x3c)[0]
    return struct.unpack_from('<I', b, pe + 8)[0], struct.unpack_from('<I', b, pe + 24 + 56)[0]


def found():
    out = []
    for p in CANDIDATES:
        if Path(p).exists():
            out.append(p)
    # GOG registry
    try:
        key = winreg.OpenKey(winreg.HKEY_LOCAL_MACHINE, r'SOFTWARE\WOW6432Node\GOG.com\Games')
        for i in range(winreg.QueryInfoKey(key)[0]):
            sub = winreg.EnumKey(key, i)
            try:
                g = winreg.OpenKey(key, sub)
                name, _ = winreg.QueryValueEx(g, 'gameName')
                if 'alien' in str(name).lower():
                    path, _ = winreg.QueryValueEx(g, 'path')
                    exe = Path(path) / 'AI.exe'
                    if exe.exists():
                        out.append(str(exe))
            except OSError:
                pass
    except OSError:
        pass
    # Epic manifests
    manifests = Path(r'C:\ProgramData\Epic\EpicGamesLauncher\Data\Manifests')
    if manifests.exists():
        for m in manifests.glob('*.item'):
            try:
                d = json.loads(m.read_text(encoding='utf-8'))
                if 'alien' in d.get('DisplayName', '').lower():
                    exe = Path(d['InstallLocation']) / d['LaunchExecutable']
                    if exe.exists():
                        out.append(str(exe))
            except (OSError, KeyError, ValueError):
                pass
    return sorted(set(out))


if __name__ == '__main__':
    for p in found():
        s, z = stamp(p)
        print(f'{p}: stamp={s:08X} size={z:X}')