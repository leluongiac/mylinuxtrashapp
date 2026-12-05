"""Core Pomodoro timer state machine and monotonic clock engine."""

from __future__ import annotations

from dataclasses import asdict, dataclass
from enum import Enum
import math
import time
from typing import Any, Callable, Optional


class Phase(str, Enum):
    """Pomodoro session phases."""

    FOCUS = "focus"
    SHORT_BREAK = "short_break"
    LONG_BREAK = "long_break"

    @property
    def label(self) -> str:
        if self is Phase.FOCUS:
            return "Focus"
        if self is Phase.SHORT_BREAK:
            return "Short Break"
        return "Long Break"


class TimerStatus(str, Enum):
    """Current execution state of the timer."""

    IDLE = "idle"
    RUNNING = "running"
    PAUSED = "paused"


def _is_valid_int_range(value: Any, lo: int, hi: int) -> bool:
    return isinstance(value, int) and not isinstance(value, bool) and lo <= value <= hi


@dataclass(frozen=True)
class PomodoroConfig:
    """Validated configuration for the Pomodoro timer."""

    focus_minutes: int = 25
    short_break_minutes: int = 5
    long_break_minutes: int = 15
    cycles_before_long_break: int = 4
    auto_start_breaks: bool = False
    auto_start_focus: bool = False
    sound_enabled: bool = True
    notifications_enabled: bool = True

    def __post_init__(self) -> None:
        if not _is_valid_int_range(self.focus_minutes, 1, 180):
            raise ValueError("focus_minutes must be an integer between 1 and 180")
        if not _is_valid_int_range(self.short_break_minutes, 1, 60):
            raise ValueError("short_break_minutes must be an integer between 1 and 60")
        if not _is_valid_int_range(self.long_break_minutes, 1, 90):
            raise ValueError("long_break_minutes must be an integer between 1 and 90")
        if not _is_valid_int_range(self.cycles_before_long_break, 1, 12):
            raise ValueError("cycles_before_long_break must be an integer between 1 and 12")

    def duration_seconds(self, phase: Phase) -> int:
        if phase is Phase.FOCUS:
            return self.focus_minutes * 60
        if phase is Phase.SHORT_BREAK:
            return self.short_break_minutes * 60
        return self.long_break_minutes * 60

    def to_dict(self) -> dict[str, Any]:
        return asdict(self)

    @classmethod
    def from_dict(cls, data: dict[str, Any]) -> PomodoroConfig:
        defaults = cls()

        def _int(key: str, default: int, lo: int, hi: int) -> int:
            val = data.get(key, default)
            if isinstance(val, bool) or not isinstance(val, int):
                return default
            return max(lo, min(hi, val))

        def _bool(key: str, default: bool) -> bool:
            val = data.get(key, default)
            return val if isinstance(val, bool) else default

        return cls(
            focus_minutes=_int("focus_minutes", defaults.focus_minutes, 1, 180),
            short_break_minutes=_int("short_break_minutes", defaults.short_break_minutes, 1, 60),
            long_break_minutes=_int("long_break_minutes", defaults.long_break_minutes, 1, 90),
            cycles_before_long_break=_int(
                "cycles_before_long_break", defaults.cycles_before_long_break, 1, 12
            ),
            auto_start_breaks=_bool("auto_start_breaks", defaults.auto_start_breaks),
            auto_start_focus=_bool("auto_start_focus", defaults.auto_start_focus),
            sound_enabled=_bool("sound_enabled", defaults.sound_enabled),
            notifications_enabled=_bool("notifications_enabled", defaults.notifications_enabled),
        )


@dataclass(frozen=True)
class TimerState:
    """Immutable snapshot of the timer for UI rendering."""

    phase: Phase
    status: TimerStatus
    remaining_seconds: int
    total_seconds: int
    progress: float
    completed_focus_cycles: int
    cycles_in_round: int
    cycles_before_long_break: int

    @property
    def formatted_time(self) -> str:
        minutes, seconds = divmod(max(0, self.remaining_seconds), 60)
        return f"{minutes:02d}:{seconds:02d}"


class PomodoroEngine:
    """Drift-free Pomodoro timer engine driven by a monotonic clock."""

    def __init__(
        self,
        config: Optional[PomodoroConfig] = None,
        clock: Callable[[], float] = time.monotonic,
        on_phase_complete: Optional[Callable[[Phase, Phase], None]] = None,
        on_state_change: Optional[Callable[[TimerState], None]] = None,
    ) -> None:
        self._config = config or PomodoroConfig()
        self._clock = clock
        self._on_phase_complete = on_phase_complete
        self._on_state_change = on_state_change

        self._phase: Phase = Phase.FOCUS
        self._status: TimerStatus = TimerStatus.IDLE
        self._completed_focus_cycles: int = 0
        self._cycles_in_round: int = 0

        self._accumulated_elapsed: float = 0.0
        self._run_started_at: Optional[float] = None

    @property
    def config(self) -> PomodoroConfig:
        return self._config

    def _current_elapsed(self) -> float:
        elapsed = self._accumulated_elapsed
        if self._status is TimerStatus.RUNNING and self._run_started_at is not None:
            elapsed += max(0.0, self._clock() - self._run_started_at)
        return elapsed

    def get_state(self) -> TimerState:
        total = self._config.duration_seconds(self._phase)
        elapsed = self._current_elapsed()
        remaining_float = max(0.0, float(total) - elapsed)
        remaining_sec = int(math.ceil(remaining_float)) if remaining_float > 0 else 0
        progress = min(1.0, max(0.0, elapsed / float(total))) if total > 0 else 1.0

        return TimerState(
            phase=self._phase,
            status=self._status,
            remaining_seconds=remaining_sec,
            total_seconds=total,
            progress=progress,
            completed_focus_cycles=self._completed_focus_cycles,
            cycles_in_round=self._cycles_in_round,
            cycles_before_long_break=self._config.cycles_before_long_break,
        )

    def _emit_state(self) -> None:
        if self._on_state_change is not None:
            self._on_state_change(self.get_state())

    def start(self) -> None:
        if self._status is TimerStatus.RUNNING:
            return
        self._run_started_at = self._clock()
        self._status = TimerStatus.RUNNING
        self._emit_state()

    def pause(self) -> None:
        if self._status is not TimerStatus.RUNNING:
            return
        self._accumulated_elapsed = self._current_elapsed()
        self._run_started_at = None
        self._status = TimerStatus.PAUSED
        self._emit_state()

    def toggle(self) -> None:
        if self._status is TimerStatus.RUNNING:
            self.pause()
        else:
            self.start()

    def reset(self) -> None:
        self._accumulated_elapsed = 0.0
        self._run_started_at = None
        self._status = TimerStatus.IDLE
        self._emit_state()

    def _next_phase_after(self, finished: Phase) -> tuple[Phase, int, int]:
        completed = self._completed_focus_cycles
        in_round = self._cycles_in_round
        if finished is Phase.FOCUS:
            completed += 1
            in_round += 1
            if in_round >= self._config.cycles_before_long_break:
                return Phase.LONG_BREAK, completed, 0
            return Phase.SHORT_BREAK, completed, in_round
        return Phase.FOCUS, completed, in_round

    def skip(self) -> None:
        """Skip the current phase immediately without counting it as completed."""
        if self._phase is Phase.FOCUS:
            next_in_round = self._cycles_in_round + 1
            if next_in_round >= self._config.cycles_before_long_break:
                self._phase = Phase.LONG_BREAK
                self._cycles_in_round = 0
            else:
                self._phase = Phase.SHORT_BREAK
                self._cycles_in_round = next_in_round
        else:
            self._phase = Phase.FOCUS

        self._accumulated_elapsed = 0.0
        self._run_started_at = None
        self._status = TimerStatus.IDLE
        self._emit_state()

    def tick(self) -> bool:
        """Advance timer check. Returns True if the current phase just completed."""
        if self._status is not TimerStatus.RUNNING:
            return False

        total = float(self._config.duration_seconds(self._phase))
        if self._current_elapsed() < total:
            return False

        finished_phase = self._phase
        next_phase, completed, in_round = self._next_phase_after(finished_phase)
        self._phase = next_phase
        self._completed_focus_cycles = completed
        self._cycles_in_round = in_round
        self._accumulated_elapsed = 0.0

        auto_start = (
            self._config.auto_start_focus
            if next_phase is Phase.FOCUS
            else self._config.auto_start_breaks
        )
        if auto_start:
            self._run_started_at = self._clock()
            self._status = TimerStatus.RUNNING
        else:
            self._run_started_at = None
            self._status = TimerStatus.IDLE

        if self._on_phase_complete is not None:
            self._on_phase_complete(finished_phase, next_phase)
        self._emit_state()
        return True

    def apply_config(self, new_config: PomodoroConfig) -> None:
        """Update configuration. Resets elapsed time if idle; clamps if active."""
        self._config = new_config
        if self._cycles_in_round >= new_config.cycles_before_long_break:
            self._cycles_in_round = 0
        if self._status is TimerStatus.IDLE:
            self._accumulated_elapsed = 0.0
            self._run_started_at = None
        self._emit_state()
