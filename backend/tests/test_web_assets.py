from __future__ import annotations

import importlib.util
from pathlib import Path
from types import ModuleType


def load_generator() -> ModuleType:
    path = Path(__file__).resolve().parents[2] / "scripts" / "build_web_assets.py"
    spec = importlib.util.spec_from_file_location("build_web_assets", path)
    assert spec is not None and spec.loader is not None
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


def test_esp32_web_assets_are_current() -> None:
    generator = load_generator()
    assert generator.check(), "run: python scripts/build_web_assets.py"
    header = generator.TARGET.read_text(encoding="utf-8")
    assert "INDEX_HTML" in header
    assert "APP_JS" in header
    assert "STYLE_CSS" in header
