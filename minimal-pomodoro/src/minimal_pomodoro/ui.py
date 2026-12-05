"""GTK 4 + Libadwaita user interface for Minimal Pomodoro."""

from __future__ import annotations

import math
from typing import Optional

import cairo
import gi

gi.require_version("Gtk", "4.0")
gi.require_version("Adw", "1")

from gi.repository import Adw, Gdk, Gio, GLib, Gtk  # noqa: E402

from . import __app_id__, __app_name__, __version__  # noqa: E402
from .audio import play_chime  # noqa: E402
from .core import Phase, PomodoroConfig, PomodoroEngine, TimerState, TimerStatus  # noqa: E402
from .settings import SettingsStore  # noqa: E402


PHASE_COLORS: dict[Phase, tuple[float, float, float]] = {
    Phase.FOCUS: (0.88, 0.36, 0.27),        # Warm terracotta
    Phase.SHORT_BREAK: (0.18, 0.62, 0.45),  # Sage green
    Phase.LONG_BREAK: (0.29, 0.50, 0.83),   # Calm slate blue
}

APP_CSS = """
.timer-display {
    font-size: 46px;
    font-weight: 300;
    font-feature-settings: "tnum";
    letter-spacing: 1px;
}

.phase-label {
    font-size: 13px;
    font-weight: 600;
    letter-spacing: 1.2px;
    opacity: 0.72;
}

.cycle-dot {
    min-width: 7px;
    min-height: 7px;
    border-radius: 999px;
    background-color: alpha(currentColor, 0.2);
    transition: background-color 200ms ease;
}

.cycle-dot-active {
    background-color: alpha(currentColor, 0.82);
}

.play-button {
    min-width: 56px;
    min-height: 56px;
    border-radius: 999px;
}

.secondary-control {
    min-width: 40px;
    min-height: 40px;
    border-radius: 999px;
}

.settings-box {
    padding: 8px;
}

.settings-title {
    font-weight: 600;
    font-size: 13px;
    opacity: 0.8;
}
"""


class RingProgressWidget(Gtk.DrawingArea):
    """Minimalist circular progress ring drawn with Cairo."""

    def __init__(self) -> None:
        super().__init__()
        self._progress: float = 0.0
        self._phase: Phase = Phase.FOCUS
        self.set_content_width(236)
        self.set_content_height(236)
        self.set_draw_func(self._on_draw)

    def update_state(self, progress: float, phase: Phase) -> None:
        clamped = max(0.0, min(1.0, progress))
        if abs(clamped - self._progress) > 0.0005 or phase is not self._phase:
            self._progress = clamped
            self._phase = phase
            self.queue_draw()

    def _on_draw(
        self,
        _area: Gtk.DrawingArea,
        ctx: cairo.Context,
        width: int,
        height: int,
    ) -> None:
        cx = width / 2.0
        cy = height / 2.0
        stroke_width = 5.0
        radius = min(cx, cy) - stroke_width - 4.0
        if radius <= 0:
            return

        style_ctx = self.get_style_context()
        fg = style_ctx.get_color()

        # Subtle background track
        ctx.set_line_width(stroke_width)
        ctx.set_line_cap(cairo.LINE_CAP_ROUND)
        ctx.set_source_rgba(fg.red, fg.green, fg.blue, 0.10)
        ctx.arc(cx, cy, radius, 0, 2.0 * math.pi)
        ctx.stroke()

        # Remaining arc (full circle at 0 progress, shrinks clockwise as time elapses)
        remaining_fraction = max(0.0, 1.0 - self._progress)
        if remaining_fraction > 0.001:
            r, g, b = PHASE_COLORS[self._phase]
            start_angle = -math.pi / 2.0
            end_angle = start_angle + (2.0 * math.pi * remaining_fraction)
            ctx.set_source_rgba(r, g, b, 0.92)
            ctx.arc(cx, cy, radius, start_angle, end_angle)
            ctx.stroke()


class CycleDotsWidget(Gtk.Box):
    """Displays progress dots toward the next long break."""

    def __init__(self, count: int = 4) -> None:
        super().__init__(orientation=Gtk.Orientation.HORIZONTAL, spacing=8)
        self.set_halign(Gtk.Align.CENTER)
        self._dots: list[Gtk.Box] = []
        self._rebuild(count)

    def _rebuild(self, count: int) -> None:
        for dot in self._dots:
            self.remove(dot)
        self._dots.clear()
        for _ in range(count):
            dot = Gtk.Box()
            dot.add_css_class("cycle-dot")
            self.append(dot)
            self._dots.append(dot)

    def update_cycles(self, active_count: int, total_count: int) -> None:
        if len(self._dots) != total_count:
            self._rebuild(total_count)
        for idx, dot in enumerate(self._dots):
            if idx < active_count:
                dot.add_css_class("cycle-dot-active")
            else:
                dot.remove_css_class("cycle-dot-active")


class SettingsPopover(Gtk.Popover):
    """Compact preferences popover for timer durations and behavior."""

    def __init__(
        self,
        config: PomodoroConfig,
        on_change: callable,
    ) -> None:
        super().__init__()
        self._on_change = on_change
        self._updating = False

        container = Gtk.Box(orientation=Gtk.Orientation.VERTICAL, spacing=12)
        container.add_css_class("settings-box")
        container.set_size_request(268, -1)

        durations_title = Gtk.Label(label="Durations (minutes)", xalign=0)
        durations_title.add_css_class("settings-title")
        container.append(durations_title)

        self._focus_spin = self._make_spin(1, 180, config.focus_minutes)
        self._short_spin = self._make_spin(1, 60, config.short_break_minutes)
        self._long_spin = self._make_spin(1, 90, config.long_break_minutes)

        container.append(self._labeled_row("Focus", self._focus_spin))
        container.append(self._labeled_row("Short Break", self._short_spin))
        container.append(self._labeled_row("Long Break", self._long_spin))

        container.append(Gtk.Separator(orientation=Gtk.Orientation.HORIZONTAL))

        behavior_title = Gtk.Label(label="Behavior", xalign=0)
        behavior_title.add_css_class("settings-title")
        container.append(behavior_title)

        self._auto_break_switch = self._make_switch(config.auto_start_breaks)
        self._auto_focus_switch = self._make_switch(config.auto_start_focus)
        self._sound_switch = self._make_switch(config.sound_enabled)
        self._notif_switch = self._make_switch(config.notifications_enabled)

        container.append(self._labeled_row("Auto-start Breaks", self._auto_break_switch))
        container.append(self._labeled_row("Auto-start Focus", self._auto_focus_switch))
        container.append(self._labeled_row("Sound Chime", self._sound_switch))
        container.append(self._labeled_row("Notifications", self._notif_switch))

        self.set_child(container)
        self._cycles_before_long_break = config.cycles_before_long_break

    def _make_spin(self, lo: int, hi: int, value: int) -> Gtk.SpinButton:
        adj = Gtk.Adjustment(value=value, lower=lo, upper=hi, step_increment=1, page_increment=5)
        spin = Gtk.SpinButton(adjustment=adj, climb_rate=1, digits=0)
        spin.set_numeric(True)
        spin.connect("value-changed", self._emit_config)
        return spin

    def _make_switch(self, active: bool) -> Gtk.Switch:
        sw = Gtk.Switch()
        sw.set_active(active)
        sw.set_valign(Gtk.Align.CENTER)
        sw.connect("notify::active", self._emit_config)
        return sw

    @staticmethod
    def _labeled_row(label_text: str, widget: Gtk.Widget) -> Gtk.Box:
        row = Gtk.Box(orientation=Gtk.Orientation.HORIZONTAL, spacing=12)
        lbl = Gtk.Label(label=label_text, xalign=0, hexpand=True)
        row.append(lbl)
        row.append(widget)
        return row

    def _emit_config(self, *_args: object) -> None:
        if self._updating:
            return
        new_cfg = PomodoroConfig(
            focus_minutes=self._focus_spin.get_value_as_int(),
            short_break_minutes=self._short_spin.get_value_as_int(),
            long_break_minutes=self._long_spin.get_value_as_int(),
            cycles_before_long_break=self._cycles_before_long_break,
            auto_start_breaks=self._auto_break_switch.get_active(),
            auto_start_focus=self._auto_focus_switch.get_active(),
            sound_enabled=self._sound_switch.get_active(),
            notifications_enabled=self._notif_switch.get_active(),
        )
        self._on_change(new_cfg)


class PomodoroWindow(Adw.ApplicationWindow):
    """Main minimalist Pomodoro window."""

    def __init__(
        self,
        app: Adw.Application,
        store: Optional[SettingsStore] = None,
    ) -> None:
        super().__init__(application=app, title=__app_name__)
        self.set_default_size(340, 430)
        self.set_resizable(False)

        self._store = store or SettingsStore()
        config = self._store.load()
        self._engine = PomodoroEngine(
            config=config,
            on_phase_complete=self._on_phase_complete,
            on_state_change=self._render_state,
        )
        self._tick_source_id: Optional[int] = None

        self._build_ui(config)
        self._setup_actions()
        self._setup_shortcuts()
        self._render_state(self._engine.get_state())

        self.connect("close-request", self._on_close_request)

    def _build_ui(self, config: PomodoroConfig) -> None:
        root = Gtk.Box(orientation=Gtk.Orientation.VERTICAL, spacing=0)

        header = Adw.HeaderBar()
        header.add_css_class("flat")
        header.set_show_title(False)

        self._settings_popover = SettingsPopover(config, self._on_config_changed)
        self._settings_btn = Gtk.MenuButton(
            icon_name="emblem-system-symbolic",
            popover=self._settings_popover,
            tooltip_text="Preferences (Ctrl+,)",
        )
        header.pack_end(self._settings_btn)
        root.append(header)

        content = Gtk.Box(
            orientation=Gtk.Orientation.VERTICAL,
            spacing=24,
            vexpand=True,
            valign=Gtk.Align.CENTER,
            margin_top=8,
            margin_bottom=28,
            margin_start=24,
            margin_end=24,
        )

        # Ring + centered readout
        overlay = Gtk.Overlay()
        overlay.set_halign(Gtk.Align.CENTER)
        overlay.set_valign(Gtk.Align.CENTER)

        self._ring = RingProgressWidget()
        overlay.set_child(self._ring)

        center_box = Gtk.Box(
            orientation=Gtk.Orientation.VERTICAL,
            spacing=6,
            halign=Gtk.Align.CENTER,
            valign=Gtk.Align.CENTER,
        )
        self._phase_label = Gtk.Label(label="FOCUS")
        self._phase_label.add_css_class("phase-label")

        self._time_label = Gtk.Label(label="25:00")
        self._time_label.add_css_class("timer-display")

        self._cycle_dots = CycleDotsWidget(config.cycles_before_long_break)

        center_box.append(self._phase_label)
        center_box.append(self._time_label)
        center_box.append(self._cycle_dots)
        overlay.add_overlay(center_box)
        content.append(overlay)

        # Minimalist 3-button controls
        controls = Gtk.Box(
            orientation=Gtk.Orientation.HORIZONTAL,
            spacing=20,
            halign=Gtk.Align.CENTER,
        )

        self._reset_btn = Gtk.Button(
            icon_name="view-refresh-symbolic",
            tooltip_text="Reset (R)",
        )
        self._reset_btn.add_css_class("flat")
        self._reset_btn.add_css_class("secondary-control")
        self._reset_btn.connect("clicked", lambda *_: self._engine.reset())

        self._play_btn = Gtk.Button(
            icon_name="media-playback-start-symbolic",
            tooltip_text="Start / Pause (Space)",
        )
        self._play_btn.add_css_class("suggested-action")
        self._play_btn.add_css_class("play-button")
        self._play_btn.connect("clicked", lambda *_: self._toggle_timer())

        self._skip_btn = Gtk.Button(
            icon_name="media-skip-forward-symbolic",
            tooltip_text="Skip Phase (S)",
        )
        self._skip_btn.add_css_class("flat")
        self._skip_btn.add_css_class("secondary-control")
        self._skip_btn.connect("clicked", lambda *_: self._engine.skip())

        controls.append(self._reset_btn)
        controls.append(self._play_btn)
        controls.append(self._skip_btn)
        content.append(controls)

        root.append(content)
        self.set_content(root)

    def _setup_actions(self) -> None:
        actions = {
            "toggle": lambda *_: self._toggle_timer(),
            "reset": lambda *_: self._engine.reset(),
            "skip": lambda *_: self._engine.skip(),
            "settings": lambda *_: self._settings_btn.popup(),
        }
        for name, handler in actions.items():
            action = Gio.SimpleAction.new(name, None)
            action.connect("activate", handler)
            self.add_action(action)

    def _setup_shortcuts(self) -> None:
        controller = Gtk.ShortcutController()
        controller.set_scope(Gtk.ShortcutScope.MANAGED)
        shortcuts = (
            ("space", "win.toggle"),
            ("r", "win.reset"),
            ("s", "win.skip"),
            ("<Control>comma", "win.settings"),
            ("<Control>q", "app.quit"),
        )
        for accel, action_name in shortcuts:
            trigger = Gtk.ShortcutTrigger.parse_string(accel)
            action = Gtk.NamedAction.new(action_name)
            controller.add_shortcut(Gtk.Shortcut.new(trigger, action))
        self.add_controller(controller)

    def _toggle_timer(self) -> None:
        self._engine.toggle()
        self._sync_tick_loop()

    def start_from_notification(self) -> None:
        self._engine.start()
        self._sync_tick_loop()
        self.present()

    def _sync_tick_loop(self) -> None:
        state = self._engine.get_state()
        if state.status is TimerStatus.RUNNING:
            if self._tick_source_id is None:
                self._tick_source_id = GLib.timeout_add(100, self._on_tick)
        else:
            self._stop_tick_loop()

    def _stop_tick_loop(self) -> None:
        if self._tick_source_id is not None:
            GLib.source_remove(self._tick_source_id)
            self._tick_source_id = None

    def _on_tick(self) -> bool:
        self._engine.tick()
        state = self._engine.get_state()
        self._render_state(state)
        if state.status is not TimerStatus.RUNNING:
            self._tick_source_id = None
            return GLib.SOURCE_REMOVE
        return GLib.SOURCE_CONTINUE

    def _render_state(self, state: TimerState) -> None:
        self._phase_label.set_label(state.phase.label.upper())
        self._time_label.set_label(state.formatted_time)
        self._ring.update_state(state.progress, state.phase)
        self._cycle_dots.update_cycles(state.cycles_in_round, state.cycles_before_long_break)

        is_running = state.status is TimerStatus.RUNNING
        icon = "media-playback-pause-symbolic" if is_running else "media-playback-start-symbolic"
        self._play_btn.set_icon_name(icon)

        if state.status is TimerStatus.RUNNING:
            self._sync_tick_loop()
        else:
            self._stop_tick_loop()

    def _on_config_changed(self, new_config: PomodoroConfig) -> None:
        self._store.save(new_config)
        self._engine.apply_config(new_config)

    def _on_phase_complete(self, finished: Phase, next_phase: Phase) -> None:
        cfg = self._engine.config
        if cfg.sound_enabled:
            play_chime()
        if cfg.notifications_enabled:
            self._send_notification(finished, next_phase)

    def _send_notification(self, finished: Phase, next_phase: Phase) -> None:
        app = self.get_application()
        if app is None:
            return
        notif = Gio.Notification.new(f"{finished.label} Complete")
        notif.set_body(f"Up next: {next_phase.label}")
        notif.set_priority(Gio.NotificationPriority.HIGH)
        notif.add_button(f"Start {next_phase.label}", "app.start-next")
        app.send_notification("pomodoro-phase-complete", notif)

    def _on_close_request(self, *_args: object) -> bool:
        self._stop_tick_loop()
        return False


class PomodoroApplication(Adw.Application):
    """Libadwaita application entry point."""

    def __init__(self) -> None:
        super().__init__(
            application_id=__app_id__,
            flags=Gio.ApplicationFlags.DEFAULT_FLAGS,
        )
        self._window: Optional[PomodoroWindow] = None

    def do_startup(self) -> None:
        Adw.Application.do_startup(self)
        provider = Gtk.CssProvider()
        provider.load_from_data(APP_CSS.encode("utf-8"))
        display = Gdk.Display.get_default()
        if display is not None:
            Gtk.StyleContext.add_provider_for_display(
                display,
                provider,
                Gtk.STYLE_PROVIDER_PRIORITY_APPLICATION,
            )

        quit_action = Gio.SimpleAction.new("quit", None)
        quit_action.connect("activate", lambda *_: self.quit())
        self.add_action(quit_action)

        start_next_action = Gio.SimpleAction.new("start-next", None)
        start_next_action.connect("activate", self._on_start_next)
        self.add_action(start_next_action)

    def do_activate(self) -> None:
        if self._window is None:
            self._window = PomodoroWindow(self)
        self._window.present()

    def _on_start_next(self, *_args: object) -> None:
        if self._window is None:
            self.do_activate()
        if self._window is not None:
            self._window.start_from_notification()


def run() -> int:
    app = PomodoroApplication()
    return app.run(None)
