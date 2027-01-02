"""Build all P4CAN Link release variants (C6/C5 x zh-CN/en) with arduino-cli.

Usage (from anywhere):
    python tools/build_release.py [--cli path/to/arduino-cli] [--out build_variants]
Outputs are copied into Final-Build/ as:
    P4CAN-Link.<C6|C5>.<zh-CN|en>.OTA.REV3.X.bin
    P4CAN-Link.<C6|C5>.<zh-CN|en>.FULLFLASH.REV3.X.merged.bin
"""
from __future__ import annotations

import argparse
import gzip
import hashlib
import json
import re
import shutil
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
FQBN = ('esp32:esp32:esp32p4:ChipVariant=postv3,FlashSize=32M,'
        'PartitionScheme=app5M_fat24M_32MB,PSRAM=enabled,'
        'USBMode=hwcdc,CDCOnBoot=cdc,FlashMode=qio')
REVISION = 'v3.5.0'
APP_PART_BYTES = 0x480000       # 4,718,592 B (ota_0 / ota_1)
MIN_OTA_BYTES = 200 * 1024      # 200 KB sanity floor
FULL_FLASH_BYTES = 0x2000000    # 33,554,432 B (32 MB merged flash)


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
            'compiler.c.elf.extra_flags=-Wl,-Map=P4CAN-Link.ino.map transport_drv_c5.o',
        ]
    else:
        cmd += [
            '--build-property',
            'compiler.c.elf.extra_flags=-Wl,-Map=P4CAN-Link.ino.map',
        ]
    cmd.append(sketch)
    run(cmd, cwd=build_dir)
    return out_dir


def verify_ota_bin(ota_path: Path) -> bytes:
    """Hard gate: verify ESP32-P4 app image magic (0xE9) and 4.5 MB partition ceiling."""
    blob = ota_path.read_bytes()
    n = len(blob)
    if n < MIN_OTA_BYTES:
        raise SystemExit(f'[FAIL] OTA image suspiciously small: {n} B (< {MIN_OTA_BYTES} B)')
    if n > APP_PART_BYTES:
        raise SystemExit(f'[FAIL] OTA image exceeds ota_0/ota_1 partition: {n} B > {APP_PART_BYTES} B')
    if blob[0] != 0xE9:
        raise SystemExit(f'[FAIL] OTA image first byte is 0x{blob[0]:02X}, expected 0xE9')
    print(f'[OK] OTA magic=0xE9, size={n:,} B ({n * 100.0 / APP_PART_BYTES:.1f}% of 4.5 MB slot)')
    return blob


def verify_merged_bin(merged_path: Path) -> bytes:
    """Hard gate: verify 32 MB full flash layout (0x2000 bootloader, 0x8000 partitions, 0x10000 app)."""
    blob = merged_path.read_bytes()
    n = len(blob)
    if n != FULL_FLASH_BYTES:
        raise SystemExit(f'[FAIL] merged.bin size is {n:,} B, expected {FULL_FLASH_BYTES:,} B (32 MB)')
    if blob[0x2000] != 0xE9:
        raise SystemExit(f'[FAIL] merged.bin bootloader magic at 0x2000 is 0x{blob[0x2000]:02X}, expected 0xE9')
    if blob[0x8000:0x8002] != b'\xAA\x50':
        raise SystemExit(f'[FAIL] merged.bin partition magic at 0x8000 is {blob[0x8000:0x8002].hex()}, expected aa50')
    if blob[0x10000] != 0xE9:
        raise SystemExit(f'[FAIL] merged.bin app magic at 0x10000 is 0x{blob[0x10000]:02X}, expected 0xE9')
    print('[OK] FULLFLASH 32 MB layout verified (0x2000=0xE9, 0x8000=AA50, 0x10000=0xE9)')
    return blob


def verify_embedded_html(ota_blob: bytes, sketch: Path) -> str:
    """Hard gate: verify embedded gzipped HTML inside .ino.bin matches sketch/index_html.h byte-for-byte."""
    hdr = sketch / 'index_html.h'
    if not hdr.is_file():
        raise SystemExit(f'[FAIL] missing generated {hdr}')
    hdr_text = hdr.read_text(encoding='utf-8', errors='replace')
    m_arr = re.search(r'INDEX_HTML_GZ\[\][^{]*\{([\s\S]*?)\};', hdr_text)
    if not m_arr:
        raise SystemExit(f'[FAIL] could not parse INDEX_HTML_GZ array in {hdr}')
    expected_gz = bytes(int(h, 16) for h in re.findall(r'0x[0-9a-fA-F]{2}', m_arr.group(1)))
    if not expected_gz or not expected_gz.startswith(b'\x1f\x8b\x08'):
        raise SystemExit(f'[FAIL] invalid gzip header in {hdr}')
    if expected_gz not in ota_blob:
        raise SystemExit('[FAIL] embedded gzip HTML in .ino.bin does NOT match sketch/index_html.h — stale UI build!')
    html_bytes = gzip.decompress(expected_gz)
    sha = hashlib.sha256(html_bytes).hexdigest()
    print(f'[OK] Embedded UI byte-exact match ({len(expected_gz):,} B gz -> {len(html_bytes):,} B html, sha256={sha[:16]}...)')
    return sha


def verify_crypto_elf(build_dir: Path):
    """Hard gate: verify ELF/map links fixed src/p4_tinycrypt/ ECC instead of stock libbt.a."""
    verifier = ROOT / 'tools' / 'verify_p4_crypto.py'
    elf = build_dir / 'P4CAN-Link.ino.elf'
    if not verifier.is_file():
        print('[WARN] tools/verify_p4_crypto.py not found; skipping ECC link check')
        return
    if not elf.is_file():
        raise SystemExit(f'[FAIL] missing ELF for crypto verification: {elf}')
    run([sys.executable, str(verifier), '--elf', str(elf)])
    print('[OK] NimBLE TinyCrypt ECC & TWAI link ownership verified')


def main():
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument('--cli', default=shutil.which('arduino-cli') or 'arduino-cli')
    ap.add_argument('--out', type=Path, default=ROOT / 'build_variants')
    ap.add_argument('--hosted', choices=['C6', 'C5', 'both'], default='C6')
    ap.add_argument('--languages', nargs='+', default=['zh-CN', 'en'])
    ap.add_argument('--skip-verify', action='store_true', help='Skip post-build image/UI/ECC verification gates')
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
            print(f'\n=== P4CAN Link {tag} ===')
            build(cli, sketch, hosted, out_dir, build_dir)
            ota = out_dir / 'P4CAN-Link.ino.bin'
            merged = out_dir / 'P4CAN-Link.ino.merged.bin'
            for src in (ota, merged):
                if not src.is_file() or src.stat().st_size == 0:
                    raise SystemExit(f'missing build output: {src}')
            html_sha = ''
            if not args.skip_verify:
                ota_blob = verify_ota_bin(ota)
                merged_blob = verify_merged_bin(merged)
                html_sha = verify_embedded_html(ota_blob, sketch)
                verify_crypto_elf(build_dir)
            else:
                ota_blob = ota.read_bytes()
                merged_blob = merged.read_bytes()
            ota_name = f'P4CAN-Link.{hosted}.{language}.OTA.{REVISION}.bin'
            full_name = f'P4CAN-Link.{hosted}.{language}.FULLFLASH.{REVISION}.merged.bin'
            shutil.copyfile(ota, final / ota_name)
            shutil.copyfile(merged, final / full_name)
            manifest[ota_name] = {
                'size': len(ota_blob),
                'sha256': hashlib.sha256(ota_blob).hexdigest(),
                'html_sha256': html_sha,
            }
            manifest[full_name] = {
                'size': len(merged_blob),
                'sha256': hashlib.sha256(merged_blob).hexdigest(),
            }
            print(f'OK {ota_name} ({len(ota_blob)} bytes)')
    manifest_path.write_text(json.dumps(manifest, indent=2, sort_keys=True) + '\n', encoding='utf-8')
    print('\nAll variants built into', final)


if __name__ == '__main__':
    main()
