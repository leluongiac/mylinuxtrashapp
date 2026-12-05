"""Unit tests for minimal_pomodoro.settings."""

from __future__ import annotations

import os
from pathlib import Path
import sys
import tempfile
import unittest
from unittest.mock import patch

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "src"))

from minimal_pomodoro.core import PomodoroConfig  # noqa: E402
from minimal_pomodoro.settings import SettingsStore, default_config_path  # noqa: E402


class TestSettingsStore(unittest.TestCase):
    def test_default_config_path_uses_xdg(self) -> None:
        with patch.dict(os.environ, {"XDG_CONFIG_HOME": "/tmp/custom_xdg"}):
            path = default_config_path()
            self.assertEqual(path, Path("/tmp/custom_xdg/minimal-pomodoro/config.json"))

    def test_load_missing_returns_defaults(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            store = SettingsStore(Path(tmp) / "nonexistent" / "config.json")
            cfg = store.load()
            self.assertEqual(cfg, PomodoroConfig())

    def test_save_and_load_roundtrip(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            path = Path(tmp) / "nested" / "config.json"
            store = SettingsStore(path)
            custom = PomodoroConfig(
                focus_minutes=50,
                short_break_minutes=10,
                long_break_minutes=30,
                cycles_before_long_break=3,
                auto_start_breaks=True,
                auto_start_focus=False,
                sound_enabled=False,
                notifications_enabled=True,
            )
            store.save(custom)
            self.assertTrue(path.is_file())
            self.assertEqual(store.load(), custom)

    def test_corrupted_json_falls_back_to_defaults(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            path = Path(tmp) / "config.json"
            path.write_text("{not valid json", encoding="utf-8")
            store = SettingsStore(path)
            self.assertEqual(store.load(), PomodoroConfig())

    def test_non_dict_json_falls_back_to_defaults(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            path = Path(tmp) / "config.json"
            path.write_text("[1, 2, 3]", encoding="utf-8")
            store = SettingsStore(path)
            self.assertEqual(store.load(), PomodoroConfig())


if __name__ == "__main__":
    unittest.main()
