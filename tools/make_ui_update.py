#!/usr/bin/env python3
"""生成 P4CAN-Fusion App 界面热更新文件 p4-ui-update.json。

App 安装一次后，只需替换/导入这个 JSON 文件即可更新手机端界面，无需重新编译或安装 APK/IPA。

示例：
    python tools/make_ui_update.py --version 3 --log "调整首页卡片布局" --out p4-ui-update.json
"""
from __future__ import annotations

import argparse
import base64
import hashlib
import json
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]


def main() -> None:
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument('--html', type=Path, default=ROOT / 'zh-CN/dashboard_source.zh-CN.html',
                    help='用作手机端界面的 HTML 文件（默认使用中文正式版仪表盘）')
    ap.add_argument('--version', type=int, default=None,
                    help='界面版本号（正整数，需大于手机当前版本才会提示更新；缺省自动递增）')
    ap.add_argument('--min-shell', type=int, default=2,
                    help='要求的最低原生壳版本（默认 2，即本次 v2.0 原生壳）')
    ap.add_argument('--log', '--log-title', dest='log_title', default='',
                    help='更新说明（App 弹窗中展示）')
    ap.add_argument('--out', type=Path, default=ROOT / 'p4-ui-update.json',
                    help='输出 JSON 路径（默认仓库根目录 p4-ui-update.json）')
    args = ap.parse_args()

    html_path = args.html.resolve()
    if not html_path.is_file():
        raise SystemExit(f'HTML 文件不存在: {html_path}')
    html_bytes = html_path.read_bytes()

    out_path = args.out.resolve()
    version = args.version
    if version is None:
        version = 2
        if out_path.is_file():
            try:
                prev = json.loads(out_path.read_text(encoding='utf-8'))
                version = int(prev.get('version', 1)) + 1
            except Exception:
                pass

    sha256 = hashlib.sha256(html_bytes).hexdigest()
    doc = {
        'version': version,
        'minShell': args.min_shell,
        'logTitle': args.log_title or f'P4CAN-Fusion UI v{version}',
        'html': base64.b64encode(html_bytes).decode('ascii'),
        'sha256': sha256,
    }
    out_path.parent.mkdir(parents=True, exist_ok=True)
    out_path.write_text(
        json.dumps(doc, ensure_ascii=False, indent=2) + '\n',
        encoding='utf-8',
        newline='\n',
    )
    print(f'已生成 {out_path}')
    print(f'  来源 HTML : {html_path} ({len(html_bytes)} 字节)')
    print(f'  version   : {version}, minShell: {args.min_shell}')
    print(f'  sha256    : {sha256}')
    print(f'  JSON 大小 : {out_path.stat().st_size} 字节')


if __name__ == '__main__':
    main()
