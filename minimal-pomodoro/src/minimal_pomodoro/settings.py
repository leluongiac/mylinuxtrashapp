"""XDG-compliant JSON persistence for PomodoroConfig."""

from __future__ import annotations

import json
import os
from pathlib import Path
import tempfile
from typing import Optional

from .core import PomodoroConfig


def default_config_path() -> Path:
    """Return XDG config file path for minimal-pomodoro."""
    xdg_config = os.environ.get("XDG_CONFIG_HOME")
    base = Path(xdg_config) if xdg_config else Path.home() / ".config"
    return base / "minimal-pomodoro" / "config.json"


class SettingsStore:
    """Loads and atomically saves PomodoroConfig to disk."""

    def __init__(self, path: Optional[Path] = None) -> None:
        self.path = path or default_config_path()

    def load(self) -> PomodoroConfig:
        if not self.path.exists():
            return PomodoroConfig()
        try:
            raw = self.path.read_text(encoding="utf-8")
            data = json.loads(raw)
            if not isinstance(data, dict):
                return PomodoroConfig()
            return PomodoroConfig.from_dict(data)
        except (OSError, json.JSONDecodeError, ValueError):
            return PomodoroConfig()

    def save(self, config: PomodoroConfig) -> None:
        self.path.parent.mkdir(parents=True, exist_ok=True)
        payload = json.dumps(config.to_dict(), indent=2, sort_keys=True) + "\n"
        fd, tmp_name = tempfile.mkstemp(
            dir=str(self.path.parent),
            prefix=".config-",
            suffix=".tmp",
        )
        try:
            with os.fdopen(fd, "w", encoding="utf-8") as handle:
                handle.write(payload)
            os.replace(tmp_name, self.path)
        except Exception:
            try:
                os.unlink(tmp_name)
            except OSError:
                pass
            raise
