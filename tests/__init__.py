"""Host-side test suites, separated by execution environment."""

import sys
from pathlib import Path

_ROOT = Path(__file__).resolve().parents[1]
for _path in (_ROOT / "lib" / "python",
              _ROOT / "kernel" / "xlcan" / "test" / "hardware"):
    _entry = str(_path)
    if _entry not in sys.path:
        sys.path.insert(0, _entry)
