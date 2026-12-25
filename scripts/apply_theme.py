"""Inject the P4CAN-Fusion theme layer + brand/nav labels into the base dashboards (idempotent)."""
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
CSS = Path(__file__).resolve().parent / 'fusion-theme.css'
OPEN = '<style id="fusionTheme">'
CLOSE = '</style>'

TARGETS = [
    ROOT / 'zh-CN/dashboard_source.zh-CN.html',
    ROOT / 'zh-CN/dashboard_demo.zh-CN.html',
    ROOT / 'dashboard_source.html',
    ROOT / 'dashboard_demo.html',
]


def inject(path: Path):
    s = path.read_text(encoding='utf-8')
    css = CSS.read_text(encoding='utf-8')
    block = OPEN + '\n' + css + '\n' + CLOSE
    if OPEN in s:
        a = s.index(OPEN)
        b = s.index(CLOSE, a) + len(CLOSE)
        s = s[:a] + block + s[b:]
    else:
        idx = s.rfind('</head>')
        if idx < 0:
            raise SystemExit(f'no </head> in {path}')
        s = s[:idx] + block + '\n' + s[idx:]
    # brand wordmark (no external references)
    s = s.replace('<div class="logo">P4-CAN</div>', '<div class="logo">P4CAN</div>')
    # nav labels closer to the new visual language
    s = s.replace('<button class="navbtn active" data-page="home">状态</button>', '<button class="navbtn active" data-page="home">首页</button>')
    s = s.replace('<button class="navbtn" data-page="settings">系统</button>', '<button class="navbtn" data-page="settings">设置</button>')
    s = s.replace('<button class="navbtn active" data-page="home">Status</button>', '<button class="navbtn active" data-page="home">Home</button>')
    s = s.replace('<button class="navbtn" data-page="settings">System</button>', '<button class="navbtn" data-page="settings">Settings</button>')
    s = s.replace('<title>P4-CAN</title>', '<title>P4CAN-Fusion</title>')
    s = s.replace('<meta name="apple-mobile-web-app-title" content="P4-CAN"/>', '<meta name="apple-mobile-web-app-title" content="P4CAN-Fusion"/>')
    path.write_text(s, encoding='utf-8', newline='\n')
    print('themed', path.name, len(s))


if __name__ == '__main__':
    for t in TARGETS:
        inject(t)
