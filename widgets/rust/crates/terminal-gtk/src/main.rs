//! GTK4 frontend for the terminal widget.
//!
//! The process is a normal Wayland client: it only reads `/proc` or a job state
//! file, renders a card with GTK widgets and CSS, and polls the data source every
//! 500 ms. Hovering grows the window and reveals the job detail block.

mod clamp;
mod fit;
mod job;
mod placeholder;
mod shell;
mod style;

use std::cell::{Cell, RefCell};
use std::rc::Rc;
use std::time::Duration;

use gtk::prelude::*;
use gtk::{gdk, glib, pango};
use gtk4 as gtk;
use widget_core::{format_duration, run_cli, Options, Provider, ViewModel};
use widget_design::{accent, branch_color_for, palette, Metrics, Theme as DesignTheme};

use job::JobCard;
use placeholder::PlaceholderCard;
use shell::ShellCard;
use style::Theme;

const APP_ID: &str = "org.ultrabolic.TerminalWidget";
const DEFAULT_WIDTH: i32 = 480;
const DEFAULT_HEIGHT: i32 = 300;
const MIN_WIDTH: i32 = 96;
const MIN_HEIGHT: i32 = 110;
const TICK_MS: u64 = 500;
const RESIZE_MS: u64 = 100;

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

    fn update(
        &self,
        context: &pango::Context,
        view: &ViewModel,
        theme: &Theme,
        metrics: Metrics,
        hovered: bool,
        glyphs: bool,
    ) {
        match (self, view) {
            (Self::Job(card), ViewModel::Job(job)) => {
                card.update(context, job, theme, metrics, hovered, glyphs)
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
            ViewModel::Job(_) => Self::Job,
            ViewModel::Shell(_) => Self::Shell,
            ViewModel::Placeholder(_) => Self::Placeholder,
        }
    }
}

struct App {
    window: gtk::Window,
    provider: Provider,
    css: gtk::CssProvider,
    view: RefCell<ViewModel>,
    card: RefCell<Option<Card>>,
    hovered: Cell<bool>,
    /// True when a Nerd Font is installed; otherwise program marks fall back
    /// to monograms instead of private-use boxes.
    glyphs: bool,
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
    last_css: RefCell<String>,
    system_theme: Cell<DesignTheme>,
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
        provider: Provider,
        css: gtk::CssProvider,
        view: ViewModel,
        system_theme: DesignTheme,
    ) -> Self {
        let initial = initial_size();
        let glyphs = window
            .pango_context()
            .list_families()
            .iter()
            .any(|family| family.name().as_str().contains("Nerd Font"));
        Self {
            window,
            provider,
            css,
            view: RefCell::new(view),
            card: RefCell::new(None),
            hovered: Cell::new(false),
            glyphs,
            base: Cell::new(initial),
            desired: Cell::new(initial),
            last_expanded: Cell::new((0.0, 0.0)),
            last_alloc: Cell::new((0, 0)),
            shrink_pending: Cell::new(false),
            settling: Cell::new(false),
            last_css: RefCell::new(String::new()),
            system_theme: Cell::new(system_theme),
        }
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

    fn set_hovered(&self, hovered: bool) {
        if hovered == self.hovered.get() {
            return;
        }
        if hovered && !matches!(&*self.view.borrow(), ViewModel::Job(_)) {
            // The shell and placeholder cards have no expanded detail block.
            return;
        }
        if hovered {
            let base = self.compact_base();
            self.base.set(base);
            self.shrink_pending.set(false);
            self.settling.set(false);
            let expanded = Metrics::for_size(base.0, base.1).expanded();
            self.last_expanded.set(expanded);
            self.hovered.set(true);
            self.desired.set(expanded);
            self.request_size(expanded);
        } else {
            self.hovered.set(false);
            self.shrink_pending.set(true);
            self.settling.set(true);
            let base = self.base.get();
            self.desired.set(base);
            // One resize request for the whole collapse; the resize timer
            // skips intermediate renders while `settling` is set.
            self.request_size(base);
        }
        self.render();
    }

    /// End a collapse even if the compositor did not deliver the expected
    /// resize, so the card can never stay stuck on expanded metrics.
    fn finish_collapse(&self) {
        if !self.settling.get() || self.hovered.get() {
            return;
        }
        self.settling.set(false);
        self.shrink_pending.set(false);
        self.render();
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

    fn reload(&self) {
        let view = self.provider.snapshot();
        *self.view.borrow_mut() = view;
        self.render();
    }

    fn render(&self) {
        let (width, height) = self.metrics_size();
        let metrics = Metrics::for_size(width, height);
        // The band, details and shell footer keep the compact type scale when
        // the card expands. Hovering grows the card to make room for more
        // information; it does not inflate an 11px label into a 40px block.
        // During collapse the same rule holds until the surface is back at the
        // compact size, so the type does not jump to the expanded-height scale
        // for a frame.
        let type_metrics = if self.hovered.get() || self.settling.get() {
            Metrics::for_size(width, self.base.get().1)
        } else {
            metrics
        };
        let context = self.window.pango_context();
        let view = self.view.borrow();

        let accent_color = accent(&view);
        let branch_name = match &*view {
            ViewModel::Job(job) => job.details.branch.as_str(),
            ViewModel::Shell(shell) => shell.branch.as_str(),
            ViewModel::Placeholder(_) => "",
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
        let (process_size, shell_name_size, shell_path_size, timer_size, status_size) = match &*view
        {
            ViewModel::Job(job) => {
                let timer_text = format_duration(job.elapsed);
                let status_text = job.status_label();
                let measure_status = |size: f64| {
                    fit::measure_width(
                        &context,
                        &status_text,
                        size,
                        fit::SANS,
                        pango::Weight::Ultrabold,
                    ) + size * 0.12 * status_text.chars().count() as f64
                };
                let base_status = type_metrics.status();
                let min_timer = (type_metrics.timer() * 0.32).max(28.0);
                let gaps = type_metrics.gap() * 4.0;
                let base_status_width = measure_status(base_status);
                let status_room = (text_width - min_timer * 3.2 - base_status * 0.45 - gaps)
                    .max(text_width * 0.32);
                let status_size = if base_status_width > status_room {
                    (base_status * status_room / base_status_width).max(base_status * 0.5)
                } else {
                    base_status
                };
                // The common wide card keeps the base status size; reuse the
                // measurement instead of shaping the same string twice.
                let status_width = if status_size == base_status {
                    base_status_width
                } else {
                    measure_status(status_size)
                };
                let timer_width = (text_width - status_width - status_size * 0.45 - gaps).max(24.0);
                let progress_extra = if job.progress.is_some() {
                    type_metrics.progress_height()
                        + type_metrics.gap() * 1.4
                        + type_metrics.percentage() * 1.1
                } else {
                    0.0
                };
                let details_extra = if self.hovered.get() {
                    let rows = [
                        !job.details.command.is_empty(),
                        !job.details.path.is_empty(),
                        !job.details.branch.is_empty() || !job.details.started.is_empty(),
                    ]
                    .into_iter()
                    .filter(|visible| *visible)
                    .count() as f64;
                    let output_lines = job
                        .output
                        .iter()
                        .rev()
                        .take(3)
                        .filter(|line| !line.trim().is_empty())
                        .count() as f64;
                    rows * type_metrics.detail() * 1.3
                        + (rows - 1.0).max(0.0) * type_metrics.gap() * 1.6
                        + output_lines * type_metrics.output() * 1.5
                        + type_metrics.unit * 30.0
                        + type_metrics.gap() * 3.0
                } else {
                    0.0
                };
                let band_height = type_metrics.band_pad() * 2.0
                    + type_metrics.timer().max(type_metrics.status()) * 1.1
                    + progress_extra
                    + details_extra;
                let process_height =
                    (height - type_metrics.pad() * 2.0 - band_height).max(metrics.process() * 0.55);
                let process_size = fit::fit_to_box(
                    &context,
                    &job.process,
                    text_width,
                    process_height,
                    2,
                    metrics.process(),
                    (metrics.process() * 0.34).max(14.0),
                    fit::SANS,
                    pango::Weight::Ultraheavy,
                );
                let timer_size = fit::fit_to_box(
                    &context,
                    &timer_text,
                    timer_width,
                    type_metrics.timer() * 1.3,
                    1,
                    type_metrics.timer(),
                    (type_metrics.timer() * 0.24).max(11.0),
                    fit::MONO,
                    pango::Weight::Ultraheavy,
                );
                (process_size, 0.0, 0.0, timer_size, status_size)
            }
            ViewModel::Shell(shell) => {
                let band_height =
                    type_metrics.band_pad() * 0.85 * 2.0 + type_metrics.shell_branch() * 1.15;
                let content_height = (height - type_metrics.pad() * 2.0 - band_height).max(40.0);
                let usable = (content_height - type_metrics.gap() * 1.5).max(20.0);
                let name_size = fit::fit_to_box(
                    &context,
                    &shell.big_path,
                    text_width,
                    usable * 0.64,
                    2,
                    metrics.shell_name(),
                    // A narrow card should shrink the path stack rather than
                    // ellipsize it: the floor only keeps the name readable.
                    (metrics.shell_name() * 0.18).max(11.0),
                    fit::SANS,
                    pango::Weight::Ultraheavy,
                );
                let path_size = fit::fit_to_box(
                    &context,
                    &shell.path_full,
                    text_width,
                    usable * 0.30,
                    2,
                    metrics.shell_path(),
                    (metrics.shell_path() * 0.22).max(8.0),
                    fit::MONO,
                    pango::Weight::Ultrabold,
                );
                (
                    metrics.process(),
                    name_size,
                    path_size,
                    type_metrics.timer(),
                    type_metrics.status(),
                )
            }
            ViewModel::Placeholder(_) => (
                metrics.process(),
                metrics.shell_name(),
                metrics.shell_path(),
                type_metrics.timer(),
                type_metrics.status(),
            ),
        };

        let theme = Theme {
            accent: accent_color,
            metrics: type_metrics,
            process_size,
            shell_name_size,
            shell_path_size,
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
        if rebuild {
            let card = match &*view {
                ViewModel::Job(_) => Card::Job(JobCard::new()),
                ViewModel::Shell(_) => Card::Shell(ShellCard::new()),
                ViewModel::Placeholder(_) => Card::Placeholder(PlaceholderCard::new()),
            };
            self.window.set_child(Some(card.root()));
            *self.card.borrow_mut() = Some(card);
        }

        if let Some(card) = self.card.borrow().as_ref() {
            card.update(
                &context,
                &view,
                &theme,
                theme.metrics,
                self.hovered.get(),
                self.glyphs,
            );
        }

        if self.hovered.get() {
            // The expanded request is a starting point; give the detail block
            // whatever extra height it needs without touching the type metrics.
            if let Some(card) = self.card.borrow().as_ref() {
                let measured_width = width.max(1.0) as i32;
                let (minimum, _, _, _) = card
                    .root()
                    .measure(gtk::Orientation::Vertical, measured_width);
                if minimum > self.window.height_request() + 2 {
                    let requested_width = self
                        .window
                        .width_request()
                        .max(self.desired.get().0.round() as i32);
                    self.window.set_default_size(requested_width, minimum);
                    self.window.set_size_request(requested_width, minimum);
                    self.window.queue_resize();
                }
            }
        } else if let Some(actual) = self.actual_size() {
            if approx(actual, self.base.get()) {
                self.shrink_pending.set(false);
            } else if !self.shrink_pending.get() {
                self.base.set(actual);
            }
        }

        let title = match &*view {
            ViewModel::Job(job) => {
                if job.process.is_empty() {
                    "Ultrabolic · job".to_string()
                } else {
                    format!("Ultrabolic · {}", job.process)
                }
            }
            ViewModel::Shell(shell) => {
                format!("Ultrabolic · {} · {}", shell.big, shell.shell.label())
            }
            ViewModel::Placeholder(_) => "Ultrabolic · terminal".to_string(),
        };
        self.window.set_title(Some(&title));
    }
}

fn approx(left: (f64, f64), right: (f64, f64)) -> bool {
    (left.0 - right.0).abs() <= 2.0 && (left.1 - right.1).abs() <= 2.0
}

fn install(app: &Rc<App>) {
    {
        let motion = gtk::EventControllerMotion::new();
        let enter_app = Rc::clone(app);
        motion.connect_enter(move |_, _, _| enter_app.set_hovered(true));
        let leave_app = Rc::clone(app);
        motion.connect_leave(move |_| {
            leave_app.set_hovered(false);
            // The surface resize normally ends the collapse first; this is the
            // fallback for a compositor that keeps the expanded size.
            let weak = Rc::downgrade(&leave_app);
            glib::timeout_add_local_once(Duration::from_millis(280), move || {
                if let Some(app) = weak.upgrade() {
                    app.finish_collapse();
                }
            });
        });
        app.window.add_controller(motion);
    }

    {
        let window = app.window.clone();
        let key = gtk::EventControllerKey::new();
        key.connect_key_pressed(move |_, keyval, _, _| {
            if keyval == gdk::Key::Escape {
                window.close();
                glib::Propagation::Stop
            } else {
                glib::Propagation::Proceed
            }
        });
        app.window.add_controller(key);
    }

    {
        let weak = Rc::downgrade(app);
        app.window.connect_map(move |_window| {
            // The window maps at its default size or at the size the compositor
            // configured. The first render adopts whichever size was presented.
            if let Some(app) = weak.upgrade() {
                if app.hovered.get() {
                    // The pointer was already over the card before it mapped, so
                    // the enter handler could not see the presented size.
                    if let Some(actual) = app.actual_size() {
                        app.base.set(actual);
                        let expanded = Metrics::for_size(actual.0, actual.1).expanded();
                        app.last_expanded.set(expanded);
                        app.desired.set(expanded);
                        app.request_size(expanded);
                    }
                }
                app.render();
            }
        });
    }
}

fn start_timers(app: &Rc<App>) {
    let tick_app = Rc::clone(app);
    glib::timeout_add_local(Duration::from_millis(TICK_MS), move || {
        tick_app.reload();
        glib::ControlFlow::Continue
    });

    let resize_app = Rc::clone(app);
    glib::timeout_add_local(Duration::from_millis(RESIZE_MS), move || {
        let actual = (resize_app.window.width(), resize_app.window.height());
        if actual != resize_app.last_alloc.get() {
            resize_app.last_alloc.set(actual);
            if resize_app.settling.get() {
                // Keep the collapse as one transition: no CSS/type rebuild
                // for intermediate surface sizes.
                let presented = (f64::from(actual.0), f64::from(actual.1));
                if approx(presented, resize_app.base.get()) {
                    resize_app.settling.set(false);
                    resize_app.shrink_pending.set(false);
                    resize_app.render();
                }
            } else {
                resize_app.render();
            }
        }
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
    window.set_title(Some("Ultrabolic"));
}

fn build_app(window: gtk::Window, options: Options) {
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
    let app = Rc::new(App::new(window, provider, css, view, system_theme));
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
    build_app(window.clone(), options);

    let main_loop = glib::MainLoop::new(None, false);
    let quit_loop = main_loop.clone();
    window.connect_destroy(move |_| quit_loop.quit());
    main_loop.run();
}
