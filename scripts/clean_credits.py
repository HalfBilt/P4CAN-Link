"""Replace the upstream About block with a clean P4CAN-Fusion credit card (idempotent)."""
import re
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
TARGETS = [
    (ROOT / 'zh-CN/dashboard_source.zh-CN.html', True),
    (ROOT / 'zh-CN/dashboard_demo.zh-CN.html', True),
    (ROOT / 'dashboard_source.html', False),
    (ROOT / 'dashboard_demo.html', False),
]

ZH_BODY = (
    '<div class="body" style="padding:20px">'
    '<div class="sectiontitle">固件版本</div>'
    '<div id="aboutFirmwareVersion" style="font-size:28px;font-weight:800;margin-top:10px;letter-spacing:-.02em"></div>'
    '<div class="sectiontitle" style="margin-top:24px">项目与致谢</div>'
    '<div class="softNote" style="font-size:14px;line-height:1.7">P4CAN-Fusion 基于开源社区成果构建，感谢以下原作者与贡献者：</div>'
    '<div class="softNote" style="font-size:13px;line-height:1.8;margin-top:10px">'
    '· 核心固件功能：P4can-universal-noreboot-plus（VictorHall6055）及上游贡献者 一缕微光、LP_YL、XBmod、Frizull、3dfx、SupXL、CARyanChan 等<br/>'
    '· 网页视觉风格参考：Tesla-P4CAN-Ultra（lipanlp）<br/>'
    '· 蓝牙连接与 App 界面 JSON 更新思路参考：P4can-No-Reboot / P4can-Bluetooth（baicyber）'
    '</div>'
    '<div class="sectiontitle" style="margin-top:22px">固件上游项目</div>'
    '<a href="https://github.com/VictorHall6055/P4can-universal-noreboot-plus" target="_blank" rel="noopener noreferrer" style="display:block;margin-top:8px;overflow-wrap:anywhere;color:var(--accent);font-size:13px">github.com/VictorHall6055/P4can-universal-noreboot-plus</a>'
    '</div>'
)

EN_BODY = (
    '<div class="body" style="padding:20px">'
    '<div class="sectiontitle">Firmware Version</div>'
    '<div id="aboutFirmwareVersion" style="font-size:28px;font-weight:800;margin-top:10px;letter-spacing:-.02em"></div>'
    '<div class="sectiontitle" style="margin-top:24px">Credits</div>'
    '<div class="softNote" style="font-size:14px;line-height:1.7">P4CAN-Fusion builds on open-source work. Thanks to the original authors:</div>'
    '<div class="softNote" style="font-size:13px;line-height:1.8;margin-top:10px">'
    '· Core firmware: P4can-universal-noreboot-plus (VictorHall6055) and upstream contributors Yilu Weiguang, LP_YL, XBmod, Frizull, 3dfx, SupXL, CARyanChan<br/>'
    '· Web UI visual style reference: Tesla-P4CAN-Ultra (lipanlp)<br/>'
    '· BLE bridge &amp; JSON UI update concept: P4can-No-Reboot / P4can-Bluetooth (baicyber)'
    '</div>'
    '<div class="sectiontitle" style="margin-top:22px">Upstream Firmware</div>'
    '<a href="https://github.com/VictorHall6055/P4can-universal-noreboot-plus" target="_blank" rel="noopener noreferrer" style="display:block;margin-top:8px;overflow-wrap:anywhere;color:var(--accent);font-size:13px">github.com/VictorHall6055/P4can-universal-noreboot-plus</a>'
    '</div>'
)


def clean(path: Path, zh: bool):
    s = path.read_text(encoding='utf-8')
    m = re.search(r'<section class="panel" id="panelAbout">.*?<div class="body" style="padding:20px">.*?</section>', s, re.S)
    if not m:
        raise SystemExit(f'panelAbout body not found in {path}')
    body = ZH_BODY if zh else EN_BODY
    replacement = m.group(0).replace(
        m.group(0)[m.group(0).index('<div class="body"'):m.group(0).rindex('</section>')],
        body,
    )
    s = s[:m.start()] + replacement + s[m.end():]
    path.write_text(s, encoding='utf-8', newline='\n')
    print('credits cleaned:', path.name)


if __name__ == '__main__':
    for p, zh in TARGETS:
        clean(p, zh)
