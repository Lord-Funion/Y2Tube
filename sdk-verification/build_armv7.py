#!/usr/bin/env python3
"""Build Reborn and its dependencies with the upstream Y2Linux Buildroot SDK."""

import argparse
import os
from pathlib import Path
import shutil
import subprocess
import sys

LINUX = "d2f9fb12513d6e45cc64334dd773a5c73effab1f"


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('linux_checkout', type=Path)
    parser.add_argument('reborn_checkout', type=Path)
    parser.add_argument('output', type=Path)
    args = parser.parse_args()
    linux = args.linux_checkout.resolve()
    reborn = args.reborn_checkout.resolve()
    output = args.output.resolve()
    commit = subprocess.check_output(['git', '-C', str(linux), 'rev-parse', 'HEAD'], text=True).strip()
    if commit != LINUX:
        raise SystemExit(f'Check out Y2Linux {LINUX}')
    if not (reborn / 'crates/reborn-platform/src/media_sdk.rs').is_file():
        raise SystemExit('Apply the media SDK patch first')
    cargo = shutil.which('cargo')
    if not cargo:
        raise SystemExit('Rust 1.99.0 with the armv7-unknown-linux-gnueabihf target is required')
    sys.path.insert(0, str(linux))
    from tools.production.prepare import buildroot_source
    from tools.production.modernize_buildroot import apply as modernize
    from tools.production.ffmpeg9 import apply as ffmpeg9

    source, lock = buildroot_source(linux)
    download_dir = linux / '.cache/buildroot-dl'
    modernize(source)
    ffmpeg9(source, download_dir)
    env = dict(os.environ, Y2_REBORN_SOURCE=str(reborn), REBORN_CARGO=cargo,
               BR2_DL_DIR=str(download_dir), Y2_ARTIFACT_DIR=str(output),
               SOURCE_DATE_EPOCH=str(lock['source_date_epoch']), LC_ALL='C', TZ='UTC')
    env.pop('Y2_OWNER_FIRMWARE', None)
    env.pop('Y2_PUBLIC_KEY_FILE', None)
    output.mkdir(parents=True, exist_ok=True)
    br = ['make', '-C', str(source), f'O={output}', f'BR2_EXTERNAL={linux / "buildroot"}']
    subprocess.run(br + ['y2_production_defconfig'], env=env, check=True)
    subprocess.run([str(source / 'utils/config'), '--file', str(output / '.config'),
                    '--disable', 'BR2_PACKAGE_Y2_CODEC_APTX', '--disable', 'BR2_PACKAGE_LIBFREEAPTX'],
                   check=True)
    subprocess.run(br + ['olddefconfig'], env=env, check=True)
    subprocess.run(br + [f'-j{os.cpu_count() or 2}', 'reborn'], env=env, check=True)
    binary = output / 'per-package/reborn/target/usr/bin/reborn'
    result = subprocess.check_output(['readelf', '-h', '-A', str(binary)], text=True)
    if not all(marker in result for marker in ('ELF32', 'Machine:                           ARM', 'hard-float')):
        raise SystemExit('Reborn artifact is not the expected ARM hard-float ELF')
    print(result)
    # Link the standalone Rust example with the same target sysroot and compiler.
    linker = next((output / 'per-package/reborn/host/bin').glob('arm-*-linux-gnueabihf-gcc'))
    platform = linux / 'platform'
    env['CARGO_TARGET_ARMV7_UNKNOWN_LINUX_GNUEABIHF_LINKER'] = str(linker)
    target = 'armv7-unknown-linux-gnueabihf'
    subprocess.run([cargo, 'build', '--offline', '--locked', '--release', '--target', target,
                    '-p', 'y2-media-import-example'], cwd=platform, env=env, check=True)
    executable = platform / 'target' / target / 'release/y2-media-import-example'
    example = subprocess.check_output(['readelf', '-h', '-A', str(executable)], text=True)
    if not all(marker in example for marker in ('ELF32', 'Machine:                           ARM', 'hard-float')):
        raise SystemExit('Example is not ARM hard-float')
    print(example)


if __name__ == '__main__':
    main()
