"""Lightweight native Linux notification chime playback."""

from __future__ import annotations

from pathlib import Path
import shutil
import subprocess
from typing import Optional


SOUND_CANDIDATES = (
    "/usr/share/sounds/freedesktop/stereo/complete.oga",
    "/usr/share/sounds/freedesktop/stereo/bell.oga",
    "/usr/share/sounds/freedesktop/stereo/message.oga",
)


def find_sound_command() -> Optional[list[str]]:
    """Return a non-blocking command to play a gentle chime, or None."""
    canberra = shutil.which("canberra-gtk-play")
    if canberra:
        return [canberra, "-i", "complete", "-d", "Pomodoro timer complete"]

    sound_file = next((p for p in SOUND_CANDIDATES if Path(p).is_file()), None)
    if sound_file:
        for player in ("pw-play", "paplay", "ogg123"):
            exe = shutil.which(player)
            if exe:
                return [exe, sound_file]

    return None


def play_chime() -> bool:
    """Play a completion chime asynchronously. Returns True if launched."""
    cmd = find_sound_command()
    if not cmd:
        return False
    try:
        subprocess.Popen(
            cmd,
            stdout=subprocess.DEVNULL,
            stderr=subprocess.DEVNULL,
            start_new_session=True,
        )
        return True
    except OSError:
        return False
