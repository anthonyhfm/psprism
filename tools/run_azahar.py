#!/usr/bin/env python3
"""Launch a PSPRISM .3dsx in a separate New 3DS Azahar profile on macOS."""

import argparse
import configparser
import subprocess
from pathlib import Path


def settings(path):
    ini = configparser.RawConfigParser(delimiters=('=',), strict=False)
    ini.optionxform = str  # Qt settings are case sensitive.
    ini.read(path, encoding='utf-8')
    return ini


def prepare(profile, normal, sdmc, clock):
    data = profile / 'data' / 'azahar-emu'
    config = profile / 'config' / 'azahar-emu' / 'qt-config.ini'
    for folder in (data / 'nand', config.parent, profile / 'cache' / 'azahar-emu'):
        folder.mkdir(parents=True, exist_ok=True)
    ini = settings(config)
    if not config.exists():
        # Keep the user's input mapping and screen layout on first launch.
        # Leave accounts, library paths and network settings in the main profile.
        for section in ('Controls', 'Layout', 'Audio'):
            if section in normal:
                ini[section] = dict(normal[section])
        ini['UI'] = {key: normal['UI'][key] for key in
                     ('firstStart', r'Paths\language', r'Paths\language\default')
                     if normal.has_option('UI', key)}

    def set_value(section, key, value):
        if section not in ini:
            ini.add_section(section)
        ini[section][key] = str(value)
        ini[section][key + r'\default'] = 'false'

    set_value('Core', 'cpu_clock_percentage', clock)
    set_value('System', 'is_new_3ds', 'true')
    set_value('Renderer', 'frame_limit', 100)
    set_value('Data%20Storage', 'use_custom_storage', 'true')
    set_value('Data%20Storage', 'use_virtual_sd', 'true')
    set_value('Data%20Storage', 'sdmc_directory', str(sdmc) + '/')
    set_value('Data%20Storage', 'nand_directory', str(data / 'nand') + '/')
    with config.open('w', encoding='utf-8') as output:
        ini.write(output, space_around_delimiters=False)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('game', type=Path, help='compiled .3dsx file')
    parser.add_argument('--app', type=Path, default=Path('/Applications/Azahar.app'))
    parser.add_argument('--cpu', type=int, choices=(100, 300), default=300,
                        help='emulated CPU clock percentage, separate from the speed limit')
    parser.add_argument('--sdmc', type=Path, help='override the Azahar virtual SD card')
    args = parser.parse_args()
    game = args.game.expanduser().resolve()
    app = args.app.expanduser().resolve()
    if not game.is_file() or game.suffix != '.3dsx':
        parser.error('expected a compiled .3dsx file')
    if not app.is_dir() or app.suffix != '.app':
        parser.error('pass the Azahar application with --app')
    support = Path.home() / 'Library' / 'Application Support'
    normal = settings(support / 'Azahar' / 'config' / 'qt-config.ini')
    sdmc = support / 'Azahar' / 'sdmc'
    if normal.getboolean('Data%20Storage', 'use_custom_storage', fallback=False):
        sdmc = Path(normal.get('Data%20Storage', 'sdmc_directory', fallback=str(sdmc)))
    sdmc = (args.sdmc or sdmc).expanduser().resolve()
    if not sdmc.is_dir():
        parser.error('install the game on the virtual SD card first or pass --sdmc')
    profile = support / 'PSPRISM' / 'Azahar'
    prepare(profile, normal, sdmc, args.cpu)
    command = ['open', '-n', '-a', str(app)]
    for name in ('data', 'cache', 'config'):
        command.extend(['--env', f'XDG_{name.upper()}_HOME={profile / name}'])
    subprocess.run([*command, str(game)], check=True)


if __name__ == '__main__':
    main()
