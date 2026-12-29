"""Wrapper that delegates to tools/build_dashboard.py (unified Web/App UI)."""
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
subprocess.run([sys.executable, str(ROOT / 'tools' / 'build_dashboard.py')], check=True)
