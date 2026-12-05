"""Unit tests for minimal_pomodoro.audio."""

from __future__ import annotations

from pathlib import Path
import sys
import unittest
from unittest.mock import patch

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "src"))

from minimal_pomodoro import audio  # noqa: E402


class TestAudio(unittest.TestCase):
    def test_prefers_canberra_when_available(self) -> None:
        with patch("shutil.which", side_effect=lambda name: "/usr/bin/canberra-gtk-play" if name == "canberra-gtk-play" else None):
            cmd = audio.find_sound_command()
            self.assertIsNotNone(cmd)
            self.assertEqual(cmd[0], "/usr/bin/canberra-gtk-play")

    def test_falls_back_to_pw_play_with_sound_file(self) -> None:
        def fake_which(name: str) -> str | None:
            return "/usr/bin/pw-play" if name == "pw-play" else None

        with (
            patch("shutil.which", side_effect=fake_which),
            patch.object(Path, "is_file", return_value=True),
        ):
            cmd = audio.find_sound_command()
            self.assertEqual(cmd, ["/usr/bin/pw-play", audio.SOUND_CANDIDATES[0]])

    def test_returns_none_when_no_player_available(self) -> None:
        with (
            patch("shutil.which", return_value=None),
            patch.object(Path, "is_file", return_value=False),
        ):
            self.assertIsNone(audio.find_sound_command())

    def test_play_chime_launches_subprocess(self) -> None:
        with (
            patch("minimal_pomodoro.audio.find_sound_command", return_value=["/usr/bin/pw-play", "bell.oga"]),
            patch("subprocess.Popen") as mock_popen,
        ):
            self.assertTrue(audio.play_chime())
            mock_popen.assert_called_once()

    def test_play_chime_handles_os_error(self) -> None:
        with (
            patch("minimal_pomodoro.audio.find_sound_command", return_value=["/usr/bin/pw-play", "bell.oga"]),
            patch("subprocess.Popen", side_effect=OSError("spawn failed")),
        ):
            self.assertFalse(audio.play_chime())


if __name__ == "__main__":
    unittest.main()
