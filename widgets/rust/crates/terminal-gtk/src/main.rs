//! GTK4 frontend for the terminal widget.
//!
//! The process is a normal Wayland client: it only reads `/proc` or a job state
//! file, renders a card with GTK widgets and CSS, and polls the data source every
//! 500 ms. Hovering grows the window and reveals the job detail block.

mod job;
mod placeholder;
mod shell;
mod style;

use std::cell::{Cell, RefCell};
use std::fs;
use std::path::PathBuf;
use std::rc::Rc;
use std::time::Duration;

use gtk::prelude::*;
use gtk::{gdk, glib, pango};
use gtk4 as gtk;

use widget_core::{format_duration, run_cli, Options, Provider, ViewModel};
use widget_design::{
    accent, branch_color_for, job_mark, palette, program_mark, Metrics, Theme as DesignTheme,
};
use widget_gtk::{clip, fit};

use job::{JobCard, JobContent};
use placeholder::PlaceholderCard;
use shell::ShellCard;
use style::Theme;

const APP_ID: &str = "org.ultrabolic.TerminalWidget";
const DEFAULT_WIDTH: i32 = 480;
const DEFAULT_HEIGHT: i32 = 300;
const MIN_WIDTH: i32 = 96;
const MIN_HEIGHT: i32 = 110;
const TICK_MS: u64 = 2000;
/// Hover grows the card by the details it actually shows, not by a fixed
/// multiplier; the headline area keeps its compact height.
const HOVER_WIDTH_FACTOR: f64 = 1.5;

#[derive(Clone, Copy, PartialEq, Eq)]
enum CardKind {
    Job,
    Shell,
    Placeholder,
}

enum Card {
    Job(JobCard),
    Shell(ShellCard),
    Placeholder(PlaceholderCard),
}

impl Card {
    fn kind(&self) -> CardKind {
        match self {
            Self::Job(_) => CardKind::Job,
            Self::Shell(_) => CardKind::Shell,
            Self::Placeholder(_) => CardKind::Placeholder,
        }
    }

    fn root(&self) -> &gtk::Box {
        match self {
            Self::Job(card) => card.root(),
            Self::Shell(card) => card.root(),
            Self::Placeholder(card) => card.root(),
        }
    }

    fn band_height(&self, width: i32, details_visible: bool) -> i32 {
        match self {
            Self::Job(card) => card.band_height(width, details_visible),
            _ => 0,
        }
    }

    fn set_dynamic(&self, view: &ViewModel) {
        if let (Self::Job(card), ViewModel::Job(job)) = (self, view) {
            card.set_dynamic(&format_duration(job.elapsed), &job.progress);
        }
    }

    fn set_detail_opacity(&self, opacity: f64) {
        if let Self::Job(card) = self {
            card.set_detail_opacity(opacity);
        }
    }

    #[allow(clippy::too_many_arguments)]
    fn update(
        &self,
        context: &pango::Context,
        content: Option<&JobContent>,
        view: &ViewModel,
        theme: &Theme,
        metrics: Metrics,
        hovered: bool,
        detail_fade: f64,
    ) {
        match (self, view) {
            (Self::Job(card), ViewModel::Job(_) | ViewModel::Editor(_)) => {
                if let Some(content) = content {
                    card.update(context, content, theme, metrics, hovered, detail_fade);
                }
            }
            (Self::Shell(card), ViewModel::Shell(shell)) => {
                card.update(shell, theme, metrics, hovered)
            }
            (Self::Placeholder(card), ViewModel::Placeholder(placeholder)) => {
                card.update(&placeholder.message, theme)
            }
            _ => {}
        }
    }
}

impl CardKind {
    fn of(view: &ViewModel) -> Self {
        match view {
            ViewModel::Job(_) | ViewModel::Editor(_) => Self::Job,
            ViewModel::Shell(_) => Self::Shell,
            ViewModel::Placeholder(_) => Self::Placeholder,
        }
    }
}

struct App {
    window: gtk::Window,
    main_loop: glib::MainLoop,
    provider: Provider,
    css: gtk::CssProvider,
    view: RefCell<ViewModel>,
    card: RefCell<Option<Card>>,
    hovered: Cell<bool>,
    /// True when a Nerd Font is installed; otherwise program marks fall back
    /// to monograms instead of private-use boxes.
    glyphs: bool,
    /// Set after the card has been on screen for a moment. A card that maps
    /// under the cursor that created it must not treat the drag's leftover
    /// motion events as a hover.
    hover_ready: Cell<bool>,
    base: Cell<(f64, f64)>,
    desired: Cell<(f64, f64)>,
    last_expanded: Cell<(f64, f64)>,
    last_alloc: Cell<(i32, i32)>,
    shrink_pending: Cell<bool>,
    /// True from the moment the pointer leaves an expanded card until the
    /// surface is back at its compact size (or a short settle timeout fires).
    /// While settling, the detail block is gone but the type scale stays on
    /// the expanded metrics, so the collapse is one size change instead of a
    /// compact reflow at the expanded size followed by a second reflow.
    settling: Cell<bool>,
    /// Detail-block opacity during the hover fade. The block stays allocated
    /// until the fade reaches zero, so the card shrinks once at the end.
    detail_fade: Cell<f64>,
    /// Cancels an in-flight fade when a new one starts.
    fade_serial: Cell<u64>,
    /// Cancels an in-flight size animation.
    size_serial: Cell<u64>,
    /// The pending collapse fallback, cancelled when the pointer returns.
    leave_fallback: RefCell<Option<glib::SourceId>>,
    last_title: RefCell<String>,
    last_css: RefCell<String>,
    system_theme: Cell<DesignTheme>,
    /// The terminal client this card stands in for; exit when it disappears.
    target: Option<i32>,
    /// Per-target lock file so only the newest card for a terminal survives.
    instance_lock: Option<PathBuf>,
    poll_count: Cell<u64>,
}

fn initial_size() -> (f64, f64) {
    let env_size = |name: &str, fallback: i32| {
        std::env::var(name)
            .ok()
            .and_then(|value| value.parse::<f64>().ok())
            .filter(|value| *value >= 32.0)
            .unwrap_or(f64::from(fallback))
    };
    (
        env_size("ULTRABOLIC_WIDGET_WIDTH", DEFAULT_WIDTH),
        env_size("ULTRABOLIC_WIDGET_HEIGHT", DEFAULT_HEIGHT),
    )
}

impl App {
    fn new(
        window: gtk::Window,
        main_loop: glib::MainLoop,
        provider: Provider,
        css: gtk::CssProvider,
        view: ViewModel,
        system_theme: DesignTheme,
        target: Option<i32>,
    ) -> Self {
        let instance_lock = target.and_then(Self::lock_path);
        let initial = initial_size();
        let glyphs = window
            .pango_context()
            .list_families()
            .iter()
            .any(|family| family.name().as_str().contains("Nerd Font"));
        Self {
            window,
            main_loop,
            provider,
            css,
            view: RefCell::new(view),
            card: RefCell::new(None),
            hovered: Cell::new(false),
            glyphs,
            hover_ready: Cell::new(false),
            base: Cell::new(initial),
            desired: Cell::new(initial),
            last_expanded: Cell::new((0.0, 0.0)),
            last_alloc: Cell::new((0, 0)),
            shrink_pending: Cell::new(false),
            settling: Cell::new(false),
            detail_fade: Cell::new(0.0),
            fade_serial: Cell::new(0),
            size_serial: Cell::new(0),
            leave_fallback: RefCell::new(None),
            last_title: RefCell::new(String::new()),
            last_css: RefCell::new(String::new()),
            system_theme: Cell::new(system_theme),
            target,
            instance_lock,
            poll_count: Cell::new(0),
        }
    }

    fn lock_path(target: i32) -> Option<PathBuf> {
        let dir = std::env::var_os("XDG_RUNTIME_DIR")
            .map(PathBuf::from)
            .unwrap_or_else(std::env::temp_dir);
        let dir = dir.join("ultrabolic");
        fs::create_dir_all(&dir).ok()?;
        Some(dir.join(format!("terminal-widget-{target}.pid")))
    }

    fn actual_size(&self) -> Option<(f64, f64)> {
        let width = self.window.width();
        let height = self.window.height();
        if width > 32 && height > 32 {
            Some((f64::from(width), f64::from(height)))
        } else {
            None
        }
    }

    fn metrics_size(&self) -> (f64, f64) {
        let actual = self.actual_size().unwrap_or_else(|| self.desired.get());
        if self.hovered.get() {
            // During hover, keep the type hierarchy tied to the requested
            // expanded size. The window may grow further to fit the detail
            // block, but that extra height must not enlarge the type again.
            let desired = self.desired.get();
            (actual.0.max(desired.0), desired.1)
        } else {
            actual
        }
    }

    fn compact_base(&self) -> (f64, f64) {
        if self.shrink_pending.get() {
            return self.base.get();
        }
        match self.actual_size() {
            Some(actual) if !approx(actual, self.last_expanded.get()) => actual,
            _ => self.base.get(),
        }
    }

    fn set_hovered(self: &Rc<Self>, hovered: bool) {
        if hovered
            && !matches!(
                &*self.view.borrow(),
                ViewModel::Job(_) | ViewModel::Editor(_)
            )
        {
            // The shell and placeholder cards have no expanded detail block.
            return;
        }
        if hovered {
            if self.hovered.get() && self.detail_fade.get() > 0.99 {
                return;
            }
            let was_hovered = self.hovered.get();
            let base = if was_hovered {
                self.base.get()
            } else {
                self.compact_base()
            };
            self.base.set(base);
            self.shrink_pending.set(false);
            self.settling.set(false);
            let target_width = base.0 * HOVER_WIDTH_FACTOR;
            let compact_band = self
                .card
                .borrow()
                .as_ref()
                .map(|card| card.band_height(base.0 as i32, false))
                .unwrap_or(0) as f64;
            self.last_expanded.set((target_width, base.1));
            self.hovered.set(true);
            self.desired.set((target_width, base.1));
            self.cancel_leave_fallback();
            // Lay the details out at the target width before measuring them.
            self.render();
            let details_band = self
                .card
                .borrow()
                .as_ref()
                .map(|card| card.band_height(target_width as i32, true))
                .unwrap_or(0) as f64;
            let expanded_height = (base.1 - compact_band + details_band).max(base.1 + 8.0);
            let expanded = (target_width, expanded_height);
            self.last_expanded.set(expanded);
            self.desired.set(expanded);
            let from = self.actual_size().unwrap_or(base);
            self.render();
            self.fade_details(1.0, 140);
            self.animate_size(from, expanded, 150, false);
        } else {
            if !self.hovered.get() && !self.settling.get() && self.detail_fade.get() <= 0.0 {
                return;
            }
            self.hovered.set(false);
            self.settling.set(true);
            self.shrink_pending.set(true);
            let base = self.base.get();
            self.desired.set(base);
            let from = self.actual_size().unwrap_or(base);
            // Change the text to the compact layout while the card is still
            // wide, then let the surface shrink around it.
            self.render();
            self.fade_details(0.0, 110);
            self.animate_size(from, base, 150, true);
        }
    }

    /// Animate the surface between two slot sizes. The compositor sees a
    /// sequence of configure requests, so the card grows or shrinks instead of
    /// jumping; the details fade at the same time.
    fn animate_size(
        self: &Rc<Self>,
        from: (f64, f64),
        to: (f64, f64),
        duration_ms: u64,
        collapse: bool,
    ) {
        let serial = self.size_serial.get() + 1;
        self.size_serial.set(serial);
        let steps = duration_ms.div_ceil(16).max(2);
        let step = Cell::new(0u64);
        let app = Rc::downgrade(self);
        glib::timeout_add_local(Duration::from_millis(16), move || {
            let Some(app) = app.upgrade() else {
                return glib::ControlFlow::Break;
            };
            if app.size_serial.get() != serial {
                return glib::ControlFlow::Break;
            }
            let done = step.get() + 1;
            step.set(done);
            let t = (done as f64 / steps as f64).clamp(0.0, 1.0);
            let eased = t * t * (3.0 - 2.0 * t);
            let target = (
                from.0 + (to.0 - from.0) * eased,
                from.1 + (to.1 - from.1) * eased,
            );
            app.request_size(target);
            app.render();
            if t >= 1.0 {
                if collapse {
                    // Keep `settling` until the presented size is the base;
                    // clearing it here lets the next frame adopt a lagging
                    // intermediate size as the new base, which compounds on
                    // repeated hover cycles.
                    app.detail_fade.set(0.0);
                }
                app.render();
                glib::ControlFlow::Break
            } else {
                glib::ControlFlow::Continue
            }
        });
    }

    fn fade_details(self: &Rc<Self>, to: f64, duration_ms: u64) {
        let serial = self.fade_serial.get() + 1;
        self.fade_serial.set(serial);
        let from = self.detail_fade.get();
        let steps = duration_ms.div_ceil(16).max(1);
        let step = Cell::new(0u64);
        let app = Rc::downgrade(self);
        glib::timeout_add_local(Duration::from_millis(16), move || {
            let Some(app) = app.upgrade() else {
                return glib::ControlFlow::Break;
            };
            if app.fade_serial.get() != serial {
                return glib::ControlFlow::Break;
            }
            let done = step.get() + 1;
            step.set(done);
            let t = (done as f64 / steps as f64).clamp(0.0, 1.0);
            let eased = t * t * (3.0 - 2.0 * t);
            app.detail_fade.set(from + (to - from) * eased);
            app.apply_detail_opacity();
            if t >= 1.0 {
                app.detail_fade.set(to);
                app.render();
                glib::ControlFlow::Break
            } else {
                glib::ControlFlow::Continue
            }
        });
    }

    fn apply_detail_opacity(&self) {
        if let Some(card) = self.card.borrow().as_ref() {
            card.set_detail_opacity(self.detail_fade.get());
        }
    }

    fn cancel_leave_fallback(&self) {
        if let Some(source) = self.leave_fallback.borrow_mut().take() {
            source.remove();
        }
    }

    /// Drop hover state immediately, for a view change that has no expanded
    /// card (job -> shell/placeholder while hovered).
    fn collapse_immediately(&self) {
        self.size_serial.set(self.size_serial.get() + 1);
        self.fade_serial.set(self.fade_serial.get() + 1);
        self.cancel_leave_fallback();
        self.hovered.set(false);
        self.detail_fade.set(0.0);
        self.settling.set(true);
        self.shrink_pending.set(true);
        let base = self.base.get();
        self.desired.set(base);
        self.last_expanded.set((0.0, 0.0));
        self.request_size(base);
    }

    /// Request the compact size now, cancelling any fade/size animation.
    fn collapse_now(&self) {
        self.size_serial.set(self.size_serial.get() + 1);
        self.fade_serial.set(self.fade_serial.get() + 1);
        self.hovered.set(false);
        self.detail_fade.set(0.0);
        self.shrink_pending.set(true);
        self.settling.set(true);
        let base = self.base.get();
        self.desired.set(base);
        self.request_size(base);
        self.render();
    }

    /// End a collapse even if the compositor did not deliver the expected
    /// resize, so the card can never stay stuck on expanded metrics.
    fn finish_collapse(&self) {
        if !self.settling.get() || self.hovered.get() {
            return;
        }
        let Some(actual) = self.actual_size() else {
            return;
        };
        if !approx(actual, self.base.get()) {
            return;
        }
        self.settling.set(false);
        self.shrink_pending.set(false);
        self.last_expanded.set((0.0, 0.0));
        self.window.set_size_request(MIN_WIDTH, MIN_HEIGHT);
        self.render();
    }

    /// Show the card only once the compositor has settled the slot, then fade
    /// it in. The window maps at its default size and the rule resizes it a
    /// frame or two later; presenting those intermediate layouts is the
    /// creation jitter this avoids.
    fn reveal(self: &Rc<Self>) {
        self.window.set_opacity(0.0);
        // A compositor-managed widget maps at its default size and is resized
        // to the rule slot a frame or two later. Hold the card invisible until
        // that size arrives so the user never sees the default-size layout.
        let managed = std::env::var_os("ULTRABOLIC_WIDGET_PID").is_some();
        let app = Rc::downgrade(self);
        let first = Cell::new((self.window.width(), self.window.height()));
        let changed = Cell::new(!managed);
        let stable = Cell::new(0u32);
        let waited = Cell::new(0u32);
        glib::timeout_add_local(Duration::from_millis(16), move || {
            let Some(app) = app.upgrade() else {
                return glib::ControlFlow::Break;
            };
            let size = (app.window.width(), app.window.height());
            waited.set(waited.get() + 1);
            if size != first.get() {
                changed.set(true);
                first.set(size);
                stable.set(0);
                return glib::ControlFlow::Continue;
            }
            if changed.get() {
                stable.set(stable.get() + 1);
            }
            if (!changed.get() && waited.get() < 20)
                || (changed.get() && stable.get() < 2 && waited.get() < 60)
            {
                return glib::ControlFlow::Continue;
            }
            let window = app.window.clone();
            let app = Rc::downgrade(&app);
            let step = Cell::new(0u32);
            glib::timeout_add_local(Duration::from_millis(16), move || {
                let Some(_) = app.upgrade() else {
                    return glib::ControlFlow::Break;
                };
                let done = step.get() + 1;
                step.set(done);
                let t = (done as f64 / 6.0).clamp(0.0, 1.0);
                window.set_opacity(t * t * (3.0 - 2.0 * t));
                if t >= 1.0 {
                    glib::ControlFlow::Break
                } else {
                    glib::ControlFlow::Continue
                }
            });
            glib::ControlFlow::Break
        });
    }

    fn request_size(&self, size: (f64, f64)) {
        let width = size.0.round().clamp(f64::from(MIN_WIDTH), 8192.0) as i32;
        let height = size.1.round().clamp(f64::from(MIN_HEIGHT), 8192.0) as i32;
        // `set_default_size` is the initial/restored size; `set_size_request`
        // raises the current minimum, which is what makes a mapped Wayland
        // surface grow. Both are updated so the smaller of the two paths works.
        self.window.set_default_size(width, height);
        self.window.set_size_request(width, height);
        self.window.queue_resize();
    }

    fn close(&self) {
        if let Some(path) = self.instance_lock.as_ref() {
            let own = std::process::id().to_string();
            if fs::read_to_string(path).is_ok_and(|pid| pid.trim() == own) {
                let _ = fs::remove_file(path);
            }
        }
        self.window.destroy();
        self.main_loop.quit();
    }

    fn check_life(&self) -> bool {
        let Some(target) = self.target else {
            return true;
        };
        if !PathBuf::from(format!("/proc/{target}")).exists() {
            self.close();
            return false;
        }
        if let Some(path) = self.instance_lock.as_ref() {
            let own = std::process::id().to_string();
            match fs::read_to_string(path) {
                Ok(pid) if pid.trim() == own => {}
                Ok(pid) if PathBuf::from(format!("/proc/{}", pid.trim())).exists() => {
                    self.close();
                    return false;
                }
                _ => {
                    let _ = fs::write(path, own);
                }
            }
        }
        true
    }

    fn check_size(&self) {
        let actual = (self.window.width(), self.window.height());
        let changed = actual != self.last_alloc.get();
        if changed {
            self.last_alloc.set(actual);
        }
        if self.settling.get() {
            let presented = (f64::from(actual.0), f64::from(actual.1));
            if changed && approx(presented, self.base.get()) {
                self.settling.set(false);
                self.shrink_pending.set(false);
                self.last_expanded.set((0.0, 0.0));
                self.window.set_size_request(MIN_WIDTH, MIN_HEIGHT);
                self.render();
            }
            return;
        }
        let presented = (f64::from(actual.0), f64::from(actual.1));
        if !self.hovered.get() {
            if approx(presented, self.base.get()) {
                self.shrink_pending.set(false);
            } else if !self.shrink_pending.get() {
                // The presented slot is authoritative. Adopt it before the
                // render so the header and band are sized for the same slot.
                self.base.set(presented);
                self.last_expanded.set((0.0, 0.0));
                self.render();
                return;
            }
        }
        if changed {
            self.render();
        }
    }

    fn reload(&self) {
        let view = self.provider.snapshot();
        let refresh_only = {
            let current = self.view.borrow();
            if *current == view {
                return;
            }
            same_except_clock(&current, &view)
        };
        if refresh_only {
            if let Some(card) = self.card.borrow().as_ref() {
                card.set_dynamic(&view);
            }
            *self.view.borrow_mut() = view;
            return;
        }
        *self.view.borrow_mut() = view;
        self.render();
    }

    fn render(&self) {
        let (width, height) = self.metrics_size();
        // Adopt an idle size before fitting anything. Doing this after the
        // layout would leave the header and band sized for the previous slot
        // until some later event forced another render.
        if !self.hovered.get() && !self.settling.get() && !self.shrink_pending.get() {
            if let Some(actual) = self.actual_size() {
                if !approx(actual, self.base.get()) {
                    self.base.set(actual);
                    self.last_expanded.set((0.0, 0.0));
                }
            }
        }
        let metrics = Metrics::for_size(width, height);
        // The band, details and shell footer keep the compact type scale when
        // the card expands. Hovering grows the card to make room for more
        // information; it does not inflate an 11px label into a 40px block.
        // During collapse the same rule holds until the surface is back at the
        // compact size, so the type does not jump to the expanded-height scale
        // for a frame.
        let type_metrics = if self.hovered.get() || self.settling.get() {
            let base = self.base.get();
            Metrics::for_size(base.0, base.1)
        } else {
            metrics
        };
        let context = self.window.pango_context();
        let view = self.view.borrow();

        let accent_color = accent(&view);
        let branch_name = match &*view {
            ViewModel::Job(job) => job.details.branch.as_str(),
            ViewModel::Editor(editor) => editor.branch.as_str(),
            ViewModel::Shell(shell) => shell.branch.as_str(),
            ViewModel::Placeholder(_) => "",
        };
        let content = match &*view {
            ViewModel::Job(job) => Some(JobContent {
                name: job.process.clone(),
                subtitle: Some(job.details.path.clone()),
                mark: job_mark(job, self.glyphs),
                status: job.status_label(),
                right: format_duration(job.elapsed),
                details: job.details.clone(),
                output: job.output.clone(),
                progress: job.progress.clone(),
            }),
            ViewModel::Editor(editor) => Some(JobContent {
                name: editor.file.clone(),
                subtitle: Some(editor.directory.clone()),
                mark: program_mark(&editor.process, self.glyphs),
                status: editor.editor.label().to_string(),
                right: String::new(),
                details: editor.details.clone(),
                output: editor.output.clone(),
                progress: None,
            }),
            _ => None,
        };
        let system_theme = self.system_theme.get();
        let current_palette = palette(system_theme);
        let branch_tint = if branch_name.is_empty() {
            current_palette.band_muted
        } else {
            branch_color_for(system_theme, branch_name)
        };

        let pad = type_metrics.pad();
        let text_width = (width - pad * 2.0).max(24.0);
        // The headline width follows the presented card so hover re-splits
        // long text. The height budget stays tied to the compact slot, and the
        // type sizes of the band stay compact; only the details grow.
        let base = self.base.get();
        let base_metrics = Metrics::for_size(base.0, base.1);
        let base_text_width = (base.0 - base_metrics.pad() * 2.0).max(24.0).floor();
        // On leave, lay the headline out for the compact slot before the
        // surface starts shrinking. Shrinking first re-splits the text on every
        // frame, which reads as a late relayout after the card has settled.
        let headline_width = if self.settling.get() {
            base_text_width
        } else if self.hovered.get() && self.last_expanded.get().0 > base.0 {
            // Fit once at the hover target, not at each interpolated frame:
            // re-fitting while the card grows makes the directory temporarily
            // taller and pushes the name under the band.
            (self.last_expanded.get().0 - type_metrics.pad() * 2.0)
                .max(24.0)
                .floor()
        } else {
            (width - type_metrics.pad() * 2.0).max(24.0).floor()
        };
        let branch_text = match &*view {
            ViewModel::Shell(shell) => shell.branch.as_str(),
            _ => "",
        };
        let branch_size = if branch_text.is_empty() {
            type_metrics.shell_branch()
        } else {
            fit::fit_to_box(
                &context,
                branch_text,
                text_width - type_metrics.shell_branch() * 0.8,
                type_metrics.shell_branch() * 2.0,
                1,
                type_metrics.shell_branch(),
                (type_metrics.shell_branch() * 0.7).max(8.0),
                fit::MONO,
                pango::Weight::Ultrabold,
            )
        };
        let (status_size, timer_size) = match content.as_ref() {
            Some(content) => {
                let status_text = content.status.as_str();
                let measure_status = |size: f64| {
                    fit::measure_width(&context, status_text, size, fit::SANS, pango::Weight::Heavy)
                        + size * 0.12 * status_text.chars().count() as f64
                };
                let base_status = type_metrics.status();
                let min_timer = (type_metrics.timer() * 0.32).max(28.0);
                let gaps = type_metrics.gap() * 4.0;
                let base_status_width = measure_status(base_status);
                let status_room = (base_text_width - min_timer * 3.2 - base_status * 0.45 - gaps)
                    .max(base_text_width * 0.32);
                let status_size = if base_status_width > status_room {
                    (base_status * status_room / base_status_width).max(base_status * 0.5)
                } else {
                    base_status
                };
                let status_width = if status_size == base_status {
                    base_status_width
                } else {
                    measure_status(status_size)
                };
                let timer_width =
                    (base_text_width - status_width - status_size * 0.45 - gaps).max(24.0);
                let timer_size = fit::fit_to_box(
                    &context,
                    &content.right,
                    timer_width,
                    type_metrics.timer() * 1.3,
                    1,
                    type_metrics.timer(),
                    (type_metrics.timer() * 0.24).max(11.0),
                    fit::MONO,
                    pango::Weight::Heavy,
                );
                (status_size, timer_size)
            }
            None => (type_metrics.status(), type_metrics.timer()),
        };
        // Measure the rows the band actually shows at their rendered sizes.
        // A font-size factor alone leaves the band reserving more height than
        // its content, which shows up as a gap above the rounded bottom edge.
        let (band_text, progress_extra) = match content.as_ref() {
            Some(content) => {
                let status_height = fit::line_height(
                    &context,
                    &content.status,
                    status_size,
                    fit::SANS,
                    pango::Weight::Heavy,
                );
                let text_height = if content.right.is_empty() {
                    status_height
                } else {
                    status_height.max(fit::line_height(
                        &context,
                        &content.right,
                        timer_size,
                        fit::MONO,
                        pango::Weight::Heavy,
                    ))
                };
                let progress = content.progress.as_ref().map(|progress| {
                    let percentage_height = fit::line_height(
                        &context,
                        &progress.text,
                        type_metrics.percentage(),
                        fit::MONO,
                        pango::Weight::Heavy,
                    );
                    (type_metrics.gap() * 1.4).round()
                        + type_metrics
                            .progress_height()
                            .round()
                            .max(3.0)
                            .max(percentage_height)
                });
                (text_height, progress.unwrap_or(0.0))
            }
            None => (
                fit::line_height(
                    &context,
                    "RUNNING",
                    type_metrics.status(),
                    fit::SANS,
                    pango::Weight::Heavy,
                ),
                0.0,
            ),
        };
        let compact_band = type_metrics.band_pad() * 2.0 + band_text + progress_extra;
        let header_height = (base.1 - compact_band).max(20.0);
        let (
            process_size,
            shell_name_size,
            shell_path_size,
            timer_size,
            status_size,
            shell_name_lines,
            shell_path_lines,
            subtitle_size,
            subtitle_lines,
        ) = match &*view {
            ViewModel::Job(_) | ViewModel::Editor(_) => {
                let content = content.as_ref().expect("job or editor content");
                let usable = (base.1 - base_metrics.pad() * 2.0 - compact_band).max(20.0);
                let name_floor = (base_metrics.process() * 0.34).max(14.0);
                let name_floor_height = fit::block_height(
                    &context,
                    &content.name,
                    headline_width,
                    name_floor,
                    2,
                    fit::SANS,
                    pango::Weight::Ultraheavy,
                );
                let (subtitle_size, subtitle_lines) = content
                    .subtitle
                    .as_deref()
                    .filter(|text| !text.is_empty())
                    .map(|text| {
                        // The directory may use the height the headline does
                        // not need at its readable floor.
                        let budget = (usable - name_floor_height).max(12.0);
                        let size = fit::fit_to_box(
                            &context,
                            text,
                            headline_width,
                            budget,
                            2,
                            type_metrics.detail(),
                            (type_metrics.detail() * 0.6).max(9.0),
                            fit::MONO,
                            pango::Weight::Ultrabold,
                        );
                        let needs_two = fit::wrapped_lines(
                            &context,
                            text,
                            headline_width,
                            size,
                            fit::MONO,
                            pango::Weight::Ultrabold,
                        ) > 1;
                        let two_lines = fit::block_height(
                            &context,
                            text,
                            headline_width,
                            size,
                            2,
                            fit::MONO,
                            pango::Weight::Ultrabold,
                        ) + type_metrics.gap();
                        let lines = if needs_two && usable - two_lines >= name_floor_height {
                            2
                        } else {
                            1
                        };
                        (size, lines)
                    })
                    .unwrap_or((0.0, 1));
                let subtitle_extra = content
                    .subtitle
                    .as_deref()
                    .filter(|text| !text.is_empty())
                    .map(|text| {
                        fit::block_height(
                            &context,
                            text,
                            headline_width,
                            subtitle_size,
                            subtitle_lines,
                            fit::MONO,
                            pango::Weight::Ultrabold,
                        ) + type_metrics.gap()
                    })
                    .unwrap_or(0.0);
                let process_height = (usable - subtitle_extra).max(name_floor);
                let one_line = fit::fit_wrapped_exact(
                    &context,
                    &content.name,
                    headline_width,
                    process_height,
                    1,
                    base_metrics.process(),
                    name_floor,
                    fit::SANS,
                    pango::Weight::Ultraheavy,
                );
                let name_lines = if (one_line - base_metrics.process()).abs() < 0.05 {
                    1
                } else {
                    2
                };
                let process_size = fit::fit_wrapped_exact(
                    &context,
                    &content.name,
                    headline_width,
                    process_height,
                    name_lines,
                    base_metrics.process(),
                    name_floor,
                    fit::SANS,
                    pango::Weight::Ultraheavy,
                );
                (
                    process_size,
                    0.0,
                    0.0,
                    timer_size,
                    status_size,
                    2,
                    2,
                    subtitle_size,
                    subtitle_lines,
                )
            }
            ViewModel::Shell(shell) => {
                let band_height = type_metrics.band_pad() * 0.85 * 2.0 + branch_size * 1.15;
                let content_height = (height - type_metrics.pad() * 2.0 - band_height).max(40.0);
                let usable = (content_height - type_metrics.gap() * 1.5).max(20.0);
                let name_fit = fit::fit_prefer_one_line(
                    &context,
                    &shell.big_path,
                    text_width,
                    usable * 0.64,
                    metrics.shell_name(),
                    (metrics.shell_name() * 0.55).max(12.0),
                    (metrics.shell_name() * 0.18).max(11.0),
                    fit::SANS,
                    pango::Weight::Ultraheavy,
                );
                let path_fit = fit::fit_prefer_one_line(
                    &context,
                    &shell.path_full,
                    text_width,
                    usable * 0.30,
                    metrics.shell_path(),
                    (metrics.shell_path() * 0.75).max(10.0),
                    (metrics.shell_path() * 0.22).max(8.0),
                    fit::MONO,
                    pango::Weight::Ultrabold,
                );
                (
                    metrics.process(),
                    name_fit.size,
                    path_fit.size,
                    type_metrics.timer(),
                    type_metrics.status(),
                    name_fit.lines,
                    path_fit.lines,
                    0.0,
                    1,
                )
            }
            ViewModel::Placeholder(_) => (
                metrics.process(),
                metrics.shell_name(),
                metrics.shell_path(),
                type_metrics.timer(),
                type_metrics.status(),
                2,
                2,
                0.0,
                1,
            ),
        };

        let theme = Theme {
            accent: accent_color,
            metrics: type_metrics,
            process_size,
            shell_name_size,
            shell_path_size,
            shell_name_lines,
            shell_path_lines,
            subtitle_size,
            subtitle_lines,
            headline_width,
            header_height,
            detail_width: {
                let stable = if self.hovered.get()
                    || self.settling.get()
                    || self.detail_fade.get() > 0.001
                {
                    self.last_expanded.get().0
                } else {
                    width
                };
                (stable - type_metrics.pad() * 2.0).max(24.0)
            },
            branch_size,
            timer_size,
            status_size,
            detail_size: type_metrics.detail(),
            label_size: type_metrics.label(),
            output_size: type_metrics.output(),
            branch_color: branch_tint,
            palette: current_palette,
        };
        let css = theme.css();
        if self.last_css.borrow().as_str() != css {
            self.css.load_from_data(&css);
            *self.last_css.borrow_mut() = css;
        }

        let kind = CardKind::of(&view);
        let rebuild = self
            .card
            .borrow()
            .as_ref()
            .map(|card| card.kind() != kind)
            .unwrap_or(true);
        if rebuild
            && !matches!(&*view, ViewModel::Job(_) | ViewModel::Editor(_))
            && (self.hovered.get() || self.settling.get() || self.detail_fade.get() > 0.0)
        {
            // The new view has no expanded detail block; leave the hover state
            // before the shell/placeholder takes over the surface.
            self.collapse_immediately();
        }
        if rebuild {
            let card = match &*view {
                ViewModel::Job(_) | ViewModel::Editor(_) => Card::Job(JobCard::new()),
                ViewModel::Shell(_) => Card::Shell(ShellCard::new()),
                ViewModel::Placeholder(_) => Card::Placeholder(PlaceholderCard::new()),
            };
            // Keep the window slot authoritative even when the card's current
            // text needs more room; the fit re-runs for the new size.
            let clip = clip::Clip::default();
            clip.set_child(Some(card.root()));
            self.window.set_child(Some(&clip));
            *self.card.borrow_mut() = Some(card);
        }

        if let Some(card) = self.card.borrow().as_ref() {
            card.update(
                &context,
                content.as_ref(),
                &view,
                &theme,
                theme.metrics,
                self.hovered.get(),
                self.detail_fade.get(),
            );
        }

        let title = match &*view {
            ViewModel::Job(job) => {
                if job.process.is_empty() {
                    "Ultrabolic · job".to_string()
                } else {
                    format!("Ultrabolic · {}", job.process)
                }
            }
            ViewModel::Editor(editor) => {
                format!("Ultrabolic · {} · {}", editor.file, editor.editor.label())
            }
            ViewModel::Shell(shell) => {
                format!("Ultrabolic · {} · {}", shell.big, shell.shell.label())
            }
            ViewModel::Placeholder(_) => "Ultrabolic · terminal".to_string(),
        };
        if self.last_title.borrow().as_str() != title {
            self.window.set_title(Some(&title));
            *self.last_title.borrow_mut() = title;
        }
    }
}

/// True when the views differ only in the live clock or progress, which can be
/// updated in place instead of re-fitting the whole card.
fn same_except_clock(left: &ViewModel, right: &ViewModel) -> bool {
    match (left, right) {
        (ViewModel::Job(a), ViewModel::Job(b)) => {
            a.process == b.process
                && a.command == b.command
                && a.state == b.state
                && a.pid == b.pid
                && a.exit_code == b.exit_code
                && a.progress.is_some() == b.progress.is_some()
                && a.details == b.details
                && a.output == b.output
        }
        _ => false,
    }
}

fn approx(left: (f64, f64), right: (f64, f64)) -> bool {
    (left.0 - right.0).abs() <= 2.0 && (left.1 - right.1).abs() <= 2.0
}

fn install(app: &Rc<App>) {
    {
        let motion = gtk::EventControllerMotion::new();
        // Expand on pointer movement, not merely on entering the surface: a
        // widget that replaces a terminal lowers the cursor onto the new card,
        // and that enter must not read as a deliberate hover.
        let motion_app = Rc::clone(app);
        motion.connect_motion(move |_, _x, _y| {
            if motion_app.hover_ready.get() && !motion_app.hovered.get() {
                motion_app.set_hovered(true);
            }
        });
        let leave_app = Rc::clone(app);
        motion.connect_leave(move |_| {
            leave_app.set_hovered(false);
            // The surface resize normally ends the collapse first; this is the
            // fallback for a compositor that keeps the expanded size. Store the
            // source so a re-enter can cancel it.
            leave_app.cancel_leave_fallback();
            let weak = Rc::downgrade(&leave_app);
            let source = glib::timeout_add_local_once(Duration::from_millis(420), move || {
                if let Some(app) = weak.upgrade() {
                    // This source is gone once the callback runs; clearing the
                    // stored id first keeps a later cancel from removing a
                    // stale SourceId (which panics in glib).
                    let _ = app.leave_fallback.borrow_mut().take();
                    if app.settling.get() {
                        app.collapse_now();
                    }
                    app.finish_collapse();
                }
            });
            *leave_app.leave_fallback.borrow_mut() = Some(source);
        });
        app.window.add_controller(motion);
    }

    {
        let weak = Rc::downgrade(app);
        app.window.connect_close_request(move |_| {
            if let Some(app) = weak.upgrade() {
                app.close();
            }
            glib::Propagation::Stop
        });
    }

    {
        let weak = Rc::downgrade(app);
        let key = gtk::EventControllerKey::new();
        key.connect_key_pressed(move |_, keyval, _, _| {
            if keyval == gdk::Key::Escape {
                if let Some(app) = weak.upgrade() {
                    app.close();
                }
                glib::Propagation::Stop
            } else {
                glib::Propagation::Proceed
            }
        });
        app.window.add_controller(key);
    }

    {
        let weak = Rc::downgrade(app);
        app.window.connect_realize(move |window| {
            let Some(surface) = window.surface() else {
                return;
            };
            let weak = weak.clone();
            surface.connect_layout(move |_, _width, _height| {
                if let Some(app) = weak.upgrade() {
                    app.check_size();
                }
            });
        });
    }

    {
        let weak = Rc::downgrade(app);
        app.window.connect_map(move |_window| {
            // The window maps at its default size or at the size the compositor
            // configured. The first render adopts whichever size was presented.
            if let Some(app) = weak.upgrade() {
                app.render();
                app.reveal();
                // The window background is normally styled after the first
                // frame. Re-apply the card CSS once the window has mapped so
                // the rounded corners become transparent for this frame, not
                // only after the first hover.
                let css_text = app.last_css.borrow().clone();
                app.css.load_from_data(&css_text);
                let ready = Rc::downgrade(&app);
                // The compositor re-sends surface-local motion while it pins
                // and scales the new card; arming only after that settles keeps
                // the creation drag from expanding the card. At the same point
                // the presented slot is safe to adopt as the compact base.
                glib::timeout_add_local_once(Duration::from_millis(1200), move || {
                    if let Some(app) = ready.upgrade() {
                        if !app.hovered.get() && !app.settling.get() {
                            if let Some(actual) = app.actual_size() {
                                app.base.set(actual);
                            }
                        }
                        app.hover_ready.set(true);
                    }
                });
            }
        });
    }
}

fn start_timers(app: &Rc<App>) {
    let tick_app = Rc::clone(app);
    glib::timeout_add_local(Duration::from_millis(TICK_MS), move || {
        let count = tick_app.poll_count.get() + 1;
        tick_app.poll_count.set(count);
        let is_job = matches!(&*tick_app.view.borrow(), ViewModel::Job(_));
        // Jobs poll every 2 s; shell/editor/placeholder views change rarely
        // and poll every 6 s.
        if count.is_multiple_of(2) && !tick_app.check_life() {
            return glib::ControlFlow::Break;
        }
        let poll = is_job || count.is_multiple_of(3);
        if poll {
            tick_app.reload();
        }
        tick_app.check_size();
        glib::ControlFlow::Continue
    });
}

fn configure_window(window: &gtk::Window) {
    window.set_decorated(false);
    window.set_resizable(true);
    // The default size is what a standalone run opens at; the minimum is what
    // a compositor is allowed to shrink to. Do not raise the minimum to the
    // default: a widget rule may hand the card a smaller slot at launch, and a
    // 480x300 size request makes the compositor's configure fail.
    window.set_default_size(DEFAULT_WIDTH, DEFAULT_HEIGHT);
    window.set_size_request(MIN_WIDTH, MIN_HEIGHT);
    window.add_css_class("terminal-window");
    window.set_widget_name("ultrabolic-terminal");
    window.set_title(Some("Ultrabolic"));
}

fn build_app(window: gtk::Window, options: Options) {
    let main_loop = glib::MainLoop::new(None, false);
    let target = options.pid;
    let provider = Provider::new(options);
    let view = provider.snapshot();

    let css = gtk::CssProvider::new();
    if let Some(display) = gdk::Display::default() {
        gtk::style_context_add_provider_for_display(
            &display,
            &css,
            gtk::STYLE_PROVIDER_PRIORITY_APPLICATION,
        );
    }

    let system_theme = widget_theme::current();
    let app = Rc::new(App::new(
        window,
        main_loop,
        provider,
        css,
        view,
        system_theme,
        target,
    ));
    if let Some(path) = app.instance_lock.as_ref() {
        let _ = fs::write(path, std::process::id().to_string());
    }
    install(&app);

    // Register the watcher before the first render, but seed it with the theme
    // just detected: no second settings query and no second render after
    // `present`, which would otherwise invalidate the first frame's layout.
    let theme_app = Rc::downgrade(&app);
    widget_theme::watch_seeded(
        system_theme,
        move |theme| {
            if let Some(app) = theme_app.upgrade() {
                app.system_theme.set(theme);
                app.render();
            }
        },
        false,
    );

    app.render();
    app.window.present();
    start_timers(&app);
    app.main_loop.run();
}

fn main() {
    // Never ask the portal for settings; a cold portal can stall startup.
    std::env::set_var("GTK_USE_PORTAL", "0");
    // This card is a handful of rounded rectangles and one text block. The
    // Cairo renderer commits its first frame immediately, while the GL/Vulkan
    // path spends tens of milliseconds bringing up a GPU context and waiting
    // for the first buffer. Keep an explicit user choice.
    if std::env::var_os("GSK_RENDERER").is_none() {
        std::env::set_var("GSK_RENDERER", "cairo");
    }

    // With --dump this already printed JSON and never initialises GTK.
    let Some(options) = run_cli() else {
        return;
    };

    // A plain `GtkWindow` avoids `GApplication`'s session-bus registration and
    // its activation path. Without an application, GTK takes the Wayland app id
    // from the program name; keep the id the compositor rules and the live
    // harness match on.
    glib::set_prgname(Some(APP_ID));
    if gtk::init().is_err() {
        std::process::exit(1);
    }

    let window = gtk::Window::new();
    configure_window(&window);
    build_app(window, options);
}
