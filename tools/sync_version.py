"""Sync a single source of truth (version.json) across firmware, App, UI, docs and CI.

Rule:
  version.json.version  -> semantic version (FW v{version}-Link, App {version}, tag v{version})
  version.json.build    -> monotonic int = major*10000+minor*100+patch
                           (versionCode, CFBundleVersion, BUILTIN_UI_VERSION, UI hot-update version)
  version.json.shell    -> native shell ABI version (SHELL_VERSION, minShell); bump only on shell changes
"""
import json
import re
import shutil
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
CFG = json.loads((ROOT / 'version.json').read_text(encoding='utf-8'))
VER = CFG['version']
BUILD = int(CFG['build'])
SHELL = int(CFG['shell'])


def sub(rel, pattern, repl, expect=None):
    p = ROOT / rel
    text = p.read_bytes().decode('utf-8')
    new, n = re.subn(pattern, repl, text, flags=re.MULTILINE)
    if n == 0:
        raise SystemExit(f'NO MATCH in {rel}: {pattern}')
    if expect is not None and n != expect:
        raise SystemExit(f'UNEXPECTED MATCH COUNT in {rel}: {n} != {expect} for {pattern}')
    p.write_bytes(new.encode('utf-8'))
    print(f'  {rel}: {n} replacement(s)')


def main():
    print(f'Syncing version={VER} build={BUILD} shell={SHELL}')
    sub('P4CAN-Link.ino', r'#define FW_VERSION "v[^"]+-Link"',
        f'#define FW_VERSION "v{VER}-Link"', 1)
    sub('tools/build_release.py', r"REVISION = '[^']+'",
        f"REVISION = 'v{VER}'", 1)
    sub('apps/android/app/build.gradle', r'versionCode \d+', f'versionCode {BUILD}', 1)
    sub('apps/android/app/build.gradle', r'versionName "[^"]+"', f'versionName "{VER}"', 1)
    sub('apps/android/app/src/main/java/com/p4can/fusion/UiUpdater.java',
        r'public static final int SHELL_VERSION = \d+;',
        f'public static final int SHELL_VERSION = {SHELL};', 1)
    sub('apps/android/app/src/main/java/com/p4can/fusion/UiUpdater.java',
        r'public static final int BUILTIN_UI_VERSION = \d+;',
        f'public static final int BUILTIN_UI_VERSION = {BUILD};', 1)
    sub('apps/ios/P4CANFusion/Info.plist',
        r'(<key>CFBundleShortVersionString</key>\s*<string>)[^<]+(</string>)',
        f'\\g<1>{VER}\\g<2>', 1)
    sub('apps/ios/P4CANFusion/Info.plist',
        r'(<key>CFBundleVersion</key>\s*<string>)\d+(</string>)',
        f'\\g<1>{BUILD}\\g<2>', 1)
    sub('apps/ios/P4CANFusion.xcodeproj/project.pbxproj',
        r'MARKETING_VERSION = [^;]+;', f'MARKETING_VERSION = {VER};', 2)
    sub('apps/ios/P4CANFusion.xcodeproj/project.pbxproj',
        r'CURRENT_PROJECT_VERSION = \d+;', f'CURRENT_PROJECT_VERSION = {BUILD};', 2)
    sub('apps/ios/P4CANFusion/UiUpdater.swift',
        r'static let shellVersion = \d+', f'static let shellVersion = {SHELL}', 1)
    sub('apps/ios/P4CANFusion/UiUpdater.swift',
        r'static let builtinUiVersion = \d+',
        f'static let builtinUiVersion = {BUILD}', 1)

    ui = 'apps/app_ui.html'
    sub(ui, r'P4CAN Link App UI v[\d.]+（多车型通用版）',
        f'P4CAN Link App UI v{VER}（多车型通用版）', 1)
    sub(ui, r"(appVersion \|\| ')[0-9.]+(')", lambda m: m.group(1) + VER + m.group(2), 4)
    sub(ui, r'nat\.uiVersion \|\| \d+', f'nat.uiVersion || {BUILD}', 1)
    sub(ui, r'S\.native\.uiVersion \|\| \d+', f'S.native.uiVersion || {BUILD}', 1)
    sub(ui, r'st\.uiVersion \|\| \d+', f'st.uiVersion || {BUILD}', 1)
    sub(ui, r'st\.shellVersion \|\| \d+', f'st.shellVersion || {SHELL}', 1)
    src = (ROOT / ui).read_bytes()
    for dest in ['apps/android/app/src/main/assets/index.html',
                 'apps/ios/P4CANFusion/Resources/index.html']:
        (ROOT / dest).write_bytes(src)
        print(f'  synced {dest}')

    def sub_optional(rel, pattern, repl):
        p = ROOT / rel
        text = p.read_bytes().decode('utf-8')
        new, n = re.subn(pattern, repl, text, flags=re.MULTILINE)
        if n:
            p.write_bytes(new.encode('utf-8'))
            print(f'  {rel}: {n} replacement(s)')

    sub_optional('README.md', r'^\| \*\*正式版本\*\* \|.*$',
                 f'| **正式版本** | App `v{VER}`（Shell `{SHELL}` / 内置界面 `v{BUILD}` 正式版） / 固件 `v{VER}-Link` |')
    sub_optional('README.md', r'P4CAN-Link\.Android\.v[\d.]+\.apk',
                 f'P4CAN-Link.Android.v{VER}.apk')
    sub_optional('README.md', r'P4CAN-Link\.iOS\.v[\d.]+-unsigned\.ipa',
                 f'P4CAN-Link.iOS.v{VER}-unsigned.ipa')
    sub_optional('apps/README.md', r'^# P4CAN Link 手机 App（v[\d.]+ · Shell \d+）',
                 f'# P4CAN Link 手机 App（v{VER} · Shell {SHELL}）')
    sub_optional('apps/README.md',
                 r'^- 版本：Android `[\d.]+`（versionCode \d+），iOS `[\d.]+`（build \d+），Shell `SHELL_VERSION = \d+`。',
                 f'- 版本：Android `{VER}`（versionCode {BUILD}），iOS `{VER}`（build {BUILD}），Shell `SHELL_VERSION = {SHELL}`。')

    wf = ROOT / '.github/workflows/build-apps.yml'
    text = wf.read_bytes().decode('utf-8')
    if "APP_VERSION" not in text:
        text = text.replace("      - '.github/workflows/build-apps.yml'\n",
                            "      - '.github/workflows/build-apps.yml'\n      - 'version.json'\n", 1)
        read_step = ("      - name: Read version\n"
                     "        run: |\n"
                     "          APP_VERSION=$(python3 -c 'import json;print(json.load(open(\"version.json\"))[\"version\"])')\n"
                     "          echo \"APP_VERSION=$APP_VERSION\" >> $GITHUB_ENV\n")
        text = text.replace("      - name: Rename APK\n", read_step + "      - name: Rename APK\n", 1)
        text = text.replace("      - name: Package IPA\n", read_step + "      - name: Package IPA\n", 1)
        text = text.replace('P4CAN-Link.Android.v2.6.3.apk', 'P4CAN-Link.Android.v${{ env.APP_VERSION }}.apk')
        text = text.replace('P4CAN-Link.iOS.v2.6.3-unsigned.ipa', 'P4CAN-Link.iOS.v${{ env.APP_VERSION }}-unsigned.ipa')
        wf.write_bytes(text.encode('utf-8'))
        print('  .github/workflows/build-apps.yml: dynamic version')

    sub('app-update.json', r'"version": "[^"]+"', f'"version": "{VER}"', 1)
    sub('app-update.json', r'"build": \d+', f'"build": {BUILD}', 1)
    print('VERSION_SYNC_DONE')


if __name__ == '__main__':
    main()
