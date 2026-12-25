"""Build all P4CAN-Fusion release variants (C6/C5 x zh-CN/en) with arduino-cli.

Usage (from anywhere):
    python tools/build_release.py [--cli path/to/arduino-cli] [--out build_variants]
Outputs are copied into Final-Build/ as:
    P4CAN-Fusion.<C6|C5>.<zh-CN|en>.OTA.REV3.X.bin
    P4CAN-Fusion.<C6|C5>.<zh-CN|en>.FULLFLASH.REV3.X.merged.bin
"""
from __future__ import annotations

import argparse
import hashlib
import json
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
FQBN = ('esp32:esp32:esp32p4:ChipVariant=postv3,FlashSize=32M,'
        'PartitionScheme=app5M_fat24M_32MB,PSRAM=enabled,USBMode=hwcdc,'
        'CDCOnBoot=cdc,FlashMode=qio')
REVISION = 'v2.0.0'


def run(cmd, cwd=None):
    print('+', ' '.join(str(c) for c in cmd[:6]), '...' if len(cmd) > 6 else '')
    proc = subprocess.run([str(c) for c in cmd], cwd=cwd)
    if proc.returncode != 0:
        raise SystemExit(f'command failed ({proc.returncode}): {cmd[0]}')


def prepare_sketch(cli: Path, language: str, work_root: Path) -> Path:
    """Return a private sketch copy with the requested dashboard embedded."""
    out = subprocess.run(
        [sys.executable, str(ROOT / 'tools/prepare_chinese_build.py'),
         '--project', str(ROOT), '--destination', str(work_root),
         '--output-root', str(work_root), '--language', language],
        check=True, capture_output=True, text=True)
    return Path(out.stdout.strip().splitlines()[-1])


def build(cli: Path, sketch: Path, hosted: str, out_dir: Path, build_dir: Path):
    build_dir.mkdir(parents=True, exist_ok=True)
    out_dir.mkdir(parents=True, exist_ok=True)
    cmd = [cli, 'compile', '--jobs', '4', '--fqbn', FQBN,
           '--build-path', build_dir, '--output-dir', out_dir]
    if hosted == 'C5':
        patched = build_dir / 'transport_drv_c5.o'
        run([sys.executable, str(ROOT / 'tools/patch_c5_hosted.py'), '--out', patched])
        # Relative paths keep the linker flags free of spaces (Windows workspace paths contain spaces).
        cmd += [
            '--build-property', 'compiler.cpp.extra_flags=-DP4CAN_HOSTED_C5',
            '--build-property', 'compiler.c.extra_flags=-DP4CAN_HOSTED_C5',
            '--build-property',
            'compiler.c.elf.extra_flags=-Wl,-Map=firmware.map transport_drv_c5.o',
        ]
    cmd.append(sketch)
    run(cmd, cwd=build_dir if hosted == 'C5' else None)
    return out_dir


def main():
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument('--cli', default=shutil.which('arduino-cli') or 'arduino-cli')
    ap.add_argument('--out', type=Path, default=ROOT / 'build_variants')
    ap.add_argument('--hosted', choices=['C6', 'C5', 'both'], default='C6')
    ap.add_argument('--languages', nargs='+', default=['zh-CN', 'en'])
    args = ap.parse_args()
    cli = Path(args.cli)
    if not cli.is_file():
        raise SystemExit(f'arduino-cli not found: {cli}')
    out_root = args.out.resolve()
    final = ROOT / 'Final-Build'
    final.mkdir(exist_ok=True)
    hosted_list = ['C6', 'C5'] if args.hosted == 'both' else [args.hosted]
    manifest = {}
    manifest_path = final / 'manifest.json'
    if manifest_path.is_file():
        try:
            manifest = json.loads(manifest_path.read_text(encoding='utf-8'))
        except Exception:
            manifest = {}
    for language in args.languages:
        work_root = out_root / f'work-{language}'
        work_root.mkdir(parents=True, exist_ok=True)
        sketch = prepare_sketch(cli, language, work_root)
        for hosted in hosted_list:
            tag = f'{hosted}.{language}'
            build_dir = out_root / f'build-{tag}'
            out_dir = out_root / f'out-{tag}'
            print(f'\n=== P4CAN-Fusion {tag} ===')
            build(cli, sketch, hosted, out_dir, build_dir)
            ota = out_dir / 'P4CAN-Fusion.ino.bin'
            merged = out_dir / 'P4CAN-Fusion.ino.merged.bin'
            for src in (ota, merged):
                if not src.is_file() or src.stat().st_size == 0:
                    raise SystemExit(f'missing build output: {src}')
            ota_name = f'P4CAN-Fusion.{hosted}.{language}.OTA.{REVISION}.bin'
            full_name = f'P4CAN-Fusion.{hosted}.{language}.FULLFLASH.{REVISION}.merged.bin'
            shutil.copyfile(ota, final / ota_name)
            shutil.copyfile(merged, final / full_name)
            manifest[ota_name] = {'size': ota.stat().st_size, 'sha256': hashlib.sha256(ota.read_bytes()).hexdigest()}
            manifest[full_name] = {'size': merged.stat().st_size, 'sha256': hashlib.sha256(merged.read_bytes()).hexdigest()}
            print(f'OK {ota_name} ({ota.stat().st_size} bytes)')
    manifest_path.write_text(json.dumps(manifest, indent=2, sort_keys=True) + '\n', encoding='utf-8')
    print('\nAll variants built into', final)


if __name__ == '__main__':
    main()
