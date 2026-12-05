"""Comprehensive unit tests for minimal_pomodoro.core."""

from __future__ import annotations

from pathlib import Path
import sys
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "src"))

from minimal_pomodoro.core import (  # noqa: E402
    Phase,
    PomodoroConfig,
    PomodoroEngine,
    TimerState,
    TimerStatus,
)


class FakeClock:
    """Deterministic monotonic clock for testing."""

    def __init__(self, initial: float = 1000.0) -> None:
        self.now = initial

    def __call__(self) -> float:
        return self.now

    def advance(self, seconds: float) -> None:
        self.now += seconds


class TestPomodoroConfig(unittest.TestCase):
    def test_defaults(self) -> None:
        cfg = PomodoroConfig()
        self.assertEqual(cfg.focus_minutes, 25)
        self.assertEqual(cfg.short_break_minutes, 5)
        self.assertEqual(cfg.long_break_minutes, 15)
        self.assertEqual(cfg.cycles_before_long_break, 4)
        self.assertFalse(cfg.auto_start_breaks)
        self.assertFalse(cfg.auto_start_focus)
        self.assertTrue(cfg.sound_enabled)
        self.assertTrue(cfg.notifications_enabled)

    def test_duration_seconds(self) -> None:
        cfg = PomodoroConfig(focus_minutes=10, short_break_minutes=2, long_break_minutes=20)
        self.assertEqual(cfg.duration_seconds(Phase.FOCUS), 600)
        self.assertEqual(cfg.duration_seconds(Phase.SHORT_BREAK), 120)
        self.assertEqual(cfg.duration_seconds(Phase.LONG_BREAK), 1200)

    def test_validation_rejects_invalid_ranges(self) -> None:
        with self.assertRaises(ValueError):
            PomodoroConfig(focus_minutes=0)
        with self.assertRaises(ValueError):
            PomodoroConfig(focus_minutes=181)
        with self.assertRaises(ValueError):
            PomodoroConfig(short_break_minutes=0)
        with self.assertRaises(ValueError):
            PomodoroConfig(short_break_minutes=61)
        with self.assertRaises(ValueError):
            PomodoroConfig(long_break_minutes=0)
        with self.assertRaises(ValueError):
            PomodoroConfig(long_break_minutes=91)
        with self.assertRaises(ValueError):
            PomodoroConfig(cycles_before_long_break=0)
        with self.assertRaises(ValueError):
            PomodoroConfig(cycles_before_long_break=13)
        with self.assertRaises(ValueError):
            PomodoroConfig(focus_minutes=True)  # type: ignore[arg-type]

    def test_from_dict_clamps_and_recovers(self) -> None:
        cfg = PomodoroConfig.from_dict(
            {
                "focus_minutes": 999,
                "short_break_minutes": -5,
                "long_break_minutes": "bad",
                "cycles_before_long_break": True,
                "auto_start_breaks": True,
                "sound_enabled": "yes",
            }
        )
        self.assertEqual(cfg.focus_minutes, 180)
        self.assertEqual(cfg.short_break_minutes, 1)
        self.assertEqual(cfg.long_break_minutes, 15)
        self.assertEqual(cfg.cycles_before_long_break, 4)
        self.assertTrue(cfg.auto_start_breaks)
        self.assertTrue(cfg.sound_enabled)


class TestTimerState(unittest.TestCase):
    def test_formatted_time(self) -> None:
        state = TimerState(
            phase=Phase.FOCUS,
            status=TimerStatus.IDLE,
            remaining_seconds=65,
            total_seconds=1500,
            progress=0.5,
            completed_focus_cycles=0,
            cycles_in_round=0,
            cycles_before_long_break=4,
        )
        self.assertEqual(state.formatted_time, "01:05")

        zero_state = TimerState(
            phase=Phase.FOCUS,
            status=TimerStatus.IDLE,
            remaining_seconds=-3,
            total_seconds=60,
            progress=1.0,
            completed_focus_cycles=0,
            cycles_in_round=0,
            cycles_before_long_break=4,
        )
        self.assertEqual(zero_state.formatted_time, "00:00")


class TestPomodoroEngine(unittest.TestCase):
    def setUp(self) -> None:
        self.clock = FakeClock()
        self.cfg = PomodoroConfig(
            focus_minutes=1,
            short_break_minutes=1,
            long_break_minutes=2,
            cycles_before_long_break=4,
        )

    def test_initial_state(self) -> None:
        engine = PomodoroEngine(config=self.cfg, clock=self.clock)
        state = engine.get_state()
        self.assertIs(state.phase, Phase.FOCUS)
        self.assertIs(state.status, TimerStatus.IDLE)
        self.assertEqual(state.remaining_seconds, 60)
        self.assertEqual(state.progress, 0.0)
        self.assertEqual(state.formatted_time, "01:00")

    def test_start_pause_toggle_reset_idempotency(self) -> None:
        events: list[TimerState] = []
        engine = PomodoroEngine(
            config=self.cfg,
            clock=self.clock,
            on_state_change=events.append,
        )

        # Pause while idle does nothing
        engine.pause()
        self.assertEqual(len(events), 0)

        engine.start()
        self.assertIs(engine.get_state().status, TimerStatus.RUNNING)
        # Duplicate start does nothing
        engine.start()
        self.assertEqual(len(events), 1)

        self.clock.advance(15.2)
        state = engine.get_state()
        self.assertEqual(state.remaining_seconds, 45)
        self.assertAlmostEqual(state.progress, 15.2 / 60.0, places=4)

        engine.toggle()  # -> PAUSED
        self.assertIs(engine.get_state().status, TimerStatus.PAUSED)
        # Advancing clock while paused must not change remaining time
        self.clock.advance(100.0)
        self.assertEqual(engine.get_state().remaining_seconds, 45)

        engine.toggle()  # -> RUNNING
        self.clock.advance(10.0)
        self.assertEqual(engine.get_state().remaining_seconds, 35)

        engine.reset()
        reset_state = engine.get_state()
        self.assertIs(reset_state.status, TimerStatus.IDLE)
        self.assertEqual(reset_state.remaining_seconds, 60)
        self.assertEqual(reset_state.progress, 0.0)

    def test_tick_before_and_at_completion(self) -> None:
        completed: list[tuple[Phase, Phase]] = []
        engine = PomodoroEngine(
            config=self.cfg,
            clock=self.clock,
            on_phase_complete=lambda fin, nxt: completed.append((fin, nxt)),
        )

        # Tick while idle
        self.assertFalse(engine.tick())

        engine.start()
        self.clock.advance(59.9)
        self.assertFalse(engine.tick())
        self.assertEqual(engine.get_state().remaining_seconds, 1)

        self.clock.advance(0.1)
        self.assertTrue(engine.tick())
        self.assertEqual(completed, [(Phase.FOCUS, Phase.SHORT_BREAK)])

        state = engine.get_state()
        self.assertIs(state.phase, Phase.SHORT_BREAK)
        self.assertIs(state.status, TimerStatus.IDLE)
        self.assertEqual(state.completed_focus_cycles, 1)
        self.assertEqual(state.cycles_in_round, 1)

    def test_full_four_cycle_round_to_long_break(self) -> None:
        engine = PomodoroEngine(config=self.cfg, clock=self.clock)

        for expected_round in (1, 2, 3):
            engine.start()
            self.clock.advance(60.0)
            self.assertTrue(engine.tick())
            st = engine.get_state()
            self.assertIs(st.phase, Phase.SHORT_BREAK)
            self.assertEqual(st.cycles_in_round, expected_round)

            engine.start()
            self.clock.advance(60.0)
            self.assertTrue(engine.tick())
            self.assertIs(engine.get_state().phase, Phase.FOCUS)

        # 4th focus triggers Long Break and resets cycles_in_round to 0
        engine.start()
        self.clock.advance(60.0)
        self.assertTrue(engine.tick())
        st = engine.get_state()
        self.assertIs(st.phase, Phase.LONG_BREAK)
        self.assertEqual(st.completed_focus_cycles, 4)
        self.assertEqual(st.cycles_in_round, 0)
        self.assertEqual(st.remaining_seconds, 120)

        # Completing Long Break returns to Focus
        engine.start()
        self.clock.advance(120.0)
        self.assertTrue(engine.tick())
        self.assertIs(engine.get_state().phase, Phase.FOCUS)

    def test_auto_start_flags(self) -> None:
        cfg = PomodoroConfig(
            focus_minutes=1,
            short_break_minutes=1,
            long_break_minutes=1,
            auto_start_breaks=True,
            auto_start_focus=True,
        )
        engine = PomodoroEngine(config=cfg, clock=self.clock)
        engine.start()
        self.clock.advance(60.0)
        self.assertTrue(engine.tick())
        self.assertIs(engine.get_state().phase, Phase.SHORT_BREAK)
        self.assertIs(engine.get_state().status, TimerStatus.RUNNING)

        self.clock.advance(60.0)
        self.assertTrue(engine.tick())
        self.assertIs(engine.get_state().phase, Phase.FOCUS)
        self.assertIs(engine.get_state().status, TimerStatus.RUNNING)

    def test_skip_advances_without_counting_completed(self) -> None:
        cfg = PomodoroConfig(focus_minutes=1, short_break_minutes=1, cycles_before_long_break=2)
        engine = PomodoroEngine(config=cfg, clock=self.clock)
        engine.start()
        self.clock.advance(20.0)
        engine.skip()

        st = engine.get_state()
        self.assertIs(st.phase, Phase.SHORT_BREAK)
        self.assertIs(st.status, TimerStatus.IDLE)
        self.assertEqual(st.completed_focus_cycles, 0)
        self.assertEqual(st.cycles_in_round, 1)

        engine.skip()
        self.assertIs(engine.get_state().phase, Phase.FOCUS)

        engine.skip()
        st = engine.get_state()
        self.assertIs(st.phase, Phase.LONG_BREAK)
        self.assertEqual(st.cycles_in_round, 0)

    def test_apply_config_updates_durations_and_cycles(self) -> None:
        engine = PomodoroEngine(config=self.cfg, clock=self.clock)
        engine.skip()  # Short break, cycles_in_round = 1
        engine.skip()  # Focus, cycles_in_round = 1

        new_cfg = PomodoroConfig(focus_minutes=45, cycles_before_long_break=1)
        engine.apply_config(new_cfg)
        st = engine.get_state()
        self.assertEqual(st.total_seconds, 45 * 60)
        self.assertEqual(st.cycles_in_round, 0)


if __name__ == "__main__":
    unittest.main()
