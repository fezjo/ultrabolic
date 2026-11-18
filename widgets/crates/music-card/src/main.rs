//! GTK4 now-playing card for any MPRIS player.
//!
//! The process is a normal Wayland client. `music-core` reads the player over
//! D-Bus, this crate renders the data, and the compositor owns placement and
//! the slot. The card follows the terminal widget's architecture: a plain
//! `GtkWindow`, type sizes derived from the allocated size and light/dark
//! palette detection.

mod artwork;
mod card;
mod demo;
mod metrics;
mod style;

use std::cell::{Cell, RefCell};
use std::fs;
use std::path::PathBuf;
use std::rc::Rc;
use std::sync::mpsc;
use std::thread;
use std::time::{Duration, Instant};

use gtk::prelude::*;
use gtk::{gdk, glib, pango};
use gtk4 as gtk;
use music_core::{MprisSource, MusicSource, NowPlaying, PlaybackStatus};
use widget_design::{provider_mark, Color, Theme as DesignTheme};
use widget_gtk::clip::Clip;
use widget_gtk::fit::{self, SANS};

use card::{CardView, MusicCard};
use demo::DemoSource;
use metrics::MusicMetrics;
use style::{palette_for, Theme};

const APP_ID: &str = "org.ultrabolic.MusicWidget";
const DEFAULT_WIDTH: i32 = 200;
const DEFAULT_HEIGHT: i32 = 150;
const MIN_WIDTH: i32 = 180;
const MIN_HEIGHT: i32 = 140;
const SNAPSHOT_MS: u64 = 100;
const WORKER_POLL_MS: u64 = 500;
const OFFLINE_GRACE: Duration = Duration::from_secs(3);
const LIFE_MS: u64 = 2000;
const RESIZE_MS: u64 = 100;
const ART_POLL_MS: u64 = 250;

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
enum Action {
    Previous,
    PlayPause,
    Next,
}

#[derive(Clone, Copy, Debug)]
enum Command {
    Previous,
    PlayPause,
    Next,
    Seek(f64),
    SetVolume(f64),
}

struct App {
    window: gtk::Window,
    source_tx: mpsc::Sender<Command>,
    snapshot_rx: RefCell<mpsc::Receiver<NowPlaying>>,
    last_good: RefCell<Option<(NowPlaying, Instant)>>,
    snapshot: RefCell<NowPlaying>,
    snapshot_at: Cell<Instant>,
    css: gtk::CssProvider,
    card: MusicCard,
    art_key: RefCell<String>,
    art_failed: RefCell<Option<String>>,
    art_tx: mpsc::Sender<(String, Option<PathBuf>)>,
    art_rx: RefCell<mpsc::Receiver<(String, Option<PathBuf>)>>,
    base: Cell<(f64, f64)>,
    last_alloc: Cell<(i32, i32)>,
    last_css: RefCell<String>,
    system_theme: Cell<DesignTheme>,
    /// True when a Nerd Font is available; provider logos fall back to
    /// monograms otherwise.
    glyphs: bool,
    /// True while a volume drag is in progress, so snapshots do not move the
    /// slider under the pointer.
    /// Debounces volume writes while the user drags the slider.
    volume_serial: Cell<u64>,
    seek_serial: Cell<u64>,
    target: Option<i32>,
    instance_lock: Option<PathBuf>,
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

fn lock_path(target: i32) -> Option<PathBuf> {
    let dir = std::env::var_os("XDG_RUNTIME_DIR")
        .map(PathBuf::from)
        .unwrap_or_else(std::env::temp_dir)
        .join("ultrabolic");
    fs::create_dir_all(&dir).ok()?;
    Some(dir.join(format!("music-widget-{target}.pid")))
}

fn spawn_worker(
    mut source: Box<dyn MusicSource>,
) -> (mpsc::Sender<Command>, mpsc::Receiver<NowPlaying>) {
    let (command_tx, command_rx) = mpsc::channel();
    let (snapshot_tx, snapshot_rx) = mpsc::channel();
    thread::spawn(move || {
        let _ = snapshot_tx.send(source.snapshot());
        loop {
            match command_rx.recv_timeout(Duration::from_millis(WORKER_POLL_MS)) {
                Ok(Command::Previous) => {
                    if let Err(error) = source.previous() {
                        eprintln!("music-card: previous failed: {error}");
                    }
                }
                Ok(Command::PlayPause) => {
                    if let Err(error) = source.play_pause() {
                        eprintln!("music-card: play-pause failed: {error}");
                    }
                }
                Ok(Command::Next) => {
                    if let Err(error) = source.next() {
                        eprintln!("music-card: next failed: {error}");
                    }
                }
                Ok(Command::Seek(position)) => {
                    if let Err(error) = source.seek(position) {
                        eprintln!("music-card: seek failed: {error}");
                    }
                }
                Ok(Command::SetVolume(volume)) => {
                    if let Err(error) = source.set_volume(volume) {
                        eprintln!("music-card: set-volume failed: {error}");
                    }
                }
                Err(mpsc::RecvTimeoutError::Timeout) => {}
                Err(mpsc::RecvTimeoutError::Disconnected) => break,
            }
            if snapshot_tx.send(source.snapshot()).is_err() {
                break;
            }
        }
    });
    (command_tx, snapshot_rx)
}

impl App {
    fn new(
        window: gtk::Window,
        source: Box<dyn MusicSource>,
        css: gtk::CssProvider,
        snapshot: NowPlaying,
        system_theme: DesignTheme,
        target: Option<i32>,
        instance_lock: Option<PathBuf>,
    ) -> Self {
        let initial = initial_size();
        let glyphs = window
            .pango_context()
            .list_families()
            .iter()
            .any(|family| family.name().as_str().contains("Nerd Font"));
        let card = MusicCard::new();
        let clip = Clip::default();
        clip.set_child(Some(card.root()));
        window.set_child(Some(&clip));
        let (art_tx, art_rx) = mpsc::channel();
        let (source_tx, snapshot_rx) = spawn_worker(source);
        let last_good = if snapshot.is_available() {
            Some((snapshot.clone(), Instant::now()))
        } else {
            None
        };

        Self {
            window,
            source_tx,
            snapshot_rx: RefCell::new(snapshot_rx),
            last_good: RefCell::new(last_good),
            snapshot: RefCell::new(snapshot),
            snapshot_at: Cell::new(Instant::now()),
            css,
            card,
            art_key: RefCell::new(String::new()),
            art_failed: RefCell::new(None),
            art_tx,
            art_rx: RefCell::new(art_rx),
            base: Cell::new(initial),
            last_alloc: Cell::new((0, 0)),
            last_css: RefCell::new(String::new()),
            system_theme: Cell::new(system_theme),
            glyphs,
            volume_serial: Cell::new(0),
            seek_serial: Cell::new(0),
            target,
            instance_lock,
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

    fn handle_size(&self, actual: (i32, i32)) {
        if actual != self.last_alloc.get() {
            self.last_alloc.set(actual);
            self.render();
        }
    }

    fn metrics_size(&self) -> (f64, f64) {
        self.actual_size().unwrap_or(self.base.get())
    }

    /// Hold the card invisible until the compositor has settled the slot, then
    /// fade it in. A compositor-managed widget maps at its default size and is
    /// resized a frame or two later; showing that first layout is the creation
    /// jitter this avoids.
    fn reveal(self: &Rc<Self>) {
        self.window.set_opacity(0.0);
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
            if (!changed.get() && waited.get() < 20) || (changed.get() && stable.get() < 2) {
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

    fn drain_snapshots(&self) {
        loop {
            let received = self.snapshot_rx.borrow().try_recv();
            let Ok(snapshot) = received else {
                break;
            };
            let now = Instant::now();
            if snapshot.is_available() {
                *self.last_good.borrow_mut() = Some((snapshot.clone(), now));
                self.adopt_snapshot(snapshot, now);
            } else {
                let keep = self
                    .last_good
                    .borrow()
                    .as_ref()
                    .map(|(_, at)| at.elapsed() < OFFLINE_GRACE)
                    .unwrap_or(false);
                if !keep {
                    self.adopt_snapshot(snapshot, now);
                }
            }
        }
    }

    fn adopt_snapshot(&self, snapshot: NowPlaying, at: Instant) {
        *self.snapshot.borrow_mut() = snapshot;
        self.snapshot_at.set(at);
        self.render();
    }

    fn check_life(&self) -> bool {
        let Some(target) = self.target else {
            return true;
        };
        if !PathBuf::from(format!("/proc/{target}")).exists() {
            self.stop();
            return false;
        }
        if let Some(path) = self.instance_lock.as_ref() {
            let own = std::process::id().to_string();
            match fs::read_to_string(path) {
                Ok(pid) if pid.trim() == own => {}
                Ok(pid) if PathBuf::from(format!("/proc/{}", pid.trim())).exists() => {
                    self.stop();
                    return false;
                }
                _ => {
                    let _ = fs::write(path, own);
                }
            }
        }
        true
    }

    fn stop(&self) {
        if let Some(path) = self.instance_lock.as_ref() {
            if let Ok(text) = fs::read_to_string(path) {
                if text.trim() == std::process::id().to_string() {
                    let _ = fs::remove_file(path);
                }
            }
        }
        std::process::exit(0);
    }

    fn perform(&self, action: Action) {
        let command = match action {
            Action::Previous => Command::Previous,
            Action::PlayPause => Command::PlayPause,
            Action::Next => Command::Next,
        };
        let _ = self.source_tx.send(command);
    }

    fn apply_volume(&self, volume: f64) {
        let volume = volume.clamp(0.0, 1.0);
        let _ = self.source_tx.send(Command::SetVolume(volume));
        if let NowPlaying::Available(state) = &mut *self.snapshot.borrow_mut() {
            state.volume = Some(volume);
        }
        self.render();
    }

    fn apply_seek(&self, position: f64) {
        let _ = self.source_tx.send(Command::Seek(position));
        if let NowPlaying::Available(state) = &mut *self.snapshot.borrow_mut() {
            state.position = Some(position);
        }
        self.render();
    }

    fn render(&self) {
        let (width, height) = self.metrics_size();
        let type_metrics = MusicMetrics::for_size(width, height);

        let view = self.view();
        let system_theme = self.system_theme.get();
        let accent = if view.available {
            accent_for(&view.provider_key)
        } else {
            widget_design::GREY
        };
        let accent = status_accent(accent, view.status);
        let palette = palette_for(system_theme, accent);

        let context = self.window.pango_context();
        let art_size = type_metrics.art();
        let ghost_size = type_metrics.logo();
        // Keep a small safety margin so an ellipsized label does not reserve
        // more room than the fit measured.
        let safety = if type_metrics.height < 170.0 {
            4.0
        } else {
            20.0
        };
        let text_width = (type_metrics.width
            - type_metrics.pad() * 2.0
            - type_metrics.art()
            - type_metrics.gap() * 1.5
            - safety)
            .max(40.0);
        let title_size = type_metrics.title();
        let artist_max = type_metrics.artist();
        let artist_size = fit::fit_to_box(
            &context,
            &view.artist,
            text_width,
            artist_max * 1.7,
            1,
            artist_max,
            (artist_max * 0.75).max(8.0),
            SANS,
            pango::Weight::Bold,
        );

        let theme = Theme {
            accent,
            palette,
            metrics: type_metrics,
            title_size,
            artist_size,
            album_size: type_metrics.album(),
            time_size: type_metrics.time(),
            control_size: type_metrics.control(),
            play_size: type_metrics.play(),
            icon_size: type_metrics.icon(),
            play_icon_size: type_metrics.play_icon(),
            detail_size: type_metrics.detail(),
            art_size,
            ghost_size,
            text_width,
        };

        let css = theme.css();
        if self.last_css.borrow().as_str() != css {
            self.css.load_from_data(&css);
            *self.last_css.borrow_mut() = css;
            self.card.invalidate_marquee();
        }

        self.card.update(&view, &theme);
        self.sync_art(&view, accent);

        if let Some(actual) = self.actual_size() {
            self.base.set(actual);
        }

        let title = if view.available {
            format!("Ultrabolic · {}", view.title)
        } else {
            "Ultrabolic · music".to_string()
        };
        self.window.set_title(Some(&title));
    }

    fn view(&self) -> CardView {
        let elapsed = self
            .snapshot_at
            .get()
            .elapsed()
            .as_secs_f64()
            .clamp(0.0, 60.0);
        let snapshot = self.snapshot.borrow();
        match &*snapshot {
            NowPlaying::Available(state) => {
                let position = state.position.map(|position| {
                    let position = if state.status.is_playing() {
                        position + elapsed
                    } else {
                        position
                    };
                    match state.track.duration {
                        Some(duration) if duration.is_finite() && duration > 0.0 => {
                            position.clamp(0.0, duration)
                        }
                        _ => position.max(0.0),
                    }
                });
                let title = if state.track.title.trim().is_empty() {
                    "Nothing playing".to_string()
                } else {
                    state.track.title.clone()
                };
                let album = state.track.album.clone().unwrap_or_default();
                CardView {
                    available: true,
                    status: state.status,
                    provider_key: state.provider.key.clone(),
                    mark: provider_mark(&state.provider.key, self.glyphs),
                    title,
                    artist: state.track.artists_display(),
                    album,
                    position,
                    duration: state.track.duration,
                    can_previous: state.capabilities.previous,
                    can_play_pause: state.capabilities.can_play_pause(state.status),
                    can_next: state.capabilities.next,
                    can_seek: state.capabilities.seek,
                    volume: state.volume,
                    can_volume: state.volume.is_some(),
                    art_url: state.track.art_url.clone(),
                    art_seed: state
                        .track
                        .id
                        .clone()
                        .unwrap_or_else(|| format!("{}|{}", state.provider.key, state.track.title)),
                }
            }
            NowPlaying::Unavailable { reason, provider } => {
                let (title, artist) = unavailable_text(reason);
                let provider_key = provider
                    .as_ref()
                    .map(|provider| provider.key.clone())
                    .unwrap_or_default();
                CardView {
                    available: false,
                    status: PlaybackStatus::Unknown,
                    provider_key: provider_key.clone(),
                    mark: provider_mark(
                        if provider_key.is_empty() {
                            "mpris"
                        } else {
                            &provider_key
                        },
                        self.glyphs,
                    ),
                    title: title.into(),
                    artist: artist.into(),
                    album: String::new(),
                    position: None,
                    duration: None,
                    can_previous: false,
                    can_play_pause: false,
                    can_next: false,
                    can_seek: false,
                    volume: None,
                    can_volume: false,
                    art_url: None,
                    art_seed: format!("offline|{reason}"),
                }
            }
        }
    }

    fn sync_art(&self, view: &CardView, accent: Color) {
        let key = view
            .art_url
            .clone()
            .unwrap_or_else(|| format!("seed:{}", view.art_seed));
        if *self.art_key.borrow() == key {
            return;
        }
        *self.art_key.borrow_mut() = key.clone();

        let fallback = artwork::fallback_texture(&view.art_seed, accent);
        self.card.set_art(Some(&fallback));
        if self.art_failed.borrow().as_deref() == Some(key.as_str()) {
            return;
        }

        let Some(url) = &view.art_url else {
            return;
        };
        let lower = url.to_ascii_lowercase();
        if !(lower.starts_with("file://")
            || lower.starts_with("http://")
            || lower.starts_with("https://"))
        {
            return;
        }
        let tx = self.art_tx.clone();
        let url = url.clone();
        std::thread::spawn(move || {
            let path = artwork::resolve(&url);
            let _ = tx.send((key, path));
        });
    }

    fn drain_art(&self) {
        loop {
            let received = self.art_rx.borrow().try_recv();
            let Ok((key, path)) = received else {
                break;
            };
            if *self.art_key.borrow() != key {
                continue;
            }
            let Some(path) = path else {
                continue;
            };
            let Ok(texture) = gdk::Texture::from_file(&gtk::gio::File::for_path(&path)) else {
                // Drop a cache entry GTK cannot decode. Remember the key so a
                // server that keeps serving the same bytes cannot cause a
                // download/decode loop; a new key or theme change tries again.
                if path.starts_with(artwork::cache_root()) {
                    let _ = std::fs::remove_file(&path);
                }
                *self.art_failed.borrow_mut() = Some(key);
                continue;
            };
            self.card.set_art(Some(&texture));
        }
    }

    fn invalidate_art(&self) {
        self.art_key.borrow_mut().clear();
        *self.art_failed.borrow_mut() = None;
    }
}

fn unavailable_text(reason: &str) -> (&'static str, &str) {
    if reason.contains("no MPRIS media players") {
        ("Nothing playing", "Start Spotify or another MPRIS player")
    } else if reason.contains("session bus") {
        ("MPRIS unavailable", "No D-Bus session bus")
    } else if reason.contains("matches") {
        ("Player not found", reason)
    } else {
        ("Player unavailable", reason)
    }
}

fn accent_for(key: &str) -> Color {
    match key {
        "spotify" | "spotifyd" | "ncspot" | "psst" => Color::rgb(29, 185, 84),
        "firefox" => Color::rgb(255, 113, 57),
        "chromium" | "chrome" | "google-chrome" => Color::rgb(66, 133, 244),
        "brave" | "brave-browser" => Color::rgb(251, 84, 43),
        "microsoft-edge" | "edge" => Color::rgb(0, 120, 212),
        "opera" => Color::rgb(255, 27, 45),
        "vivaldi" => Color::rgb(239, 57, 57),
        "vlc" => Color::rgb(255, 136, 0),
        "mpv" => Color::rgb(168, 85, 247),
        "rhythmbox" => Color::rgb(74, 144, 217),
        "amberol" => Color::rgb(245, 166, 35),
        "elisa" => Color::rgb(61, 174, 233),
        "strawberry" => Color::rgb(211, 47, 47),
        "clementine" => Color::rgb(255, 152, 0),
        "audacious" => Color::rgb(0, 150, 199),
        "deadbeef" => Color::rgb(204, 51, 51),
        "lollypop" => Color::rgb(233, 30, 99),
        "tauon" => Color::rgb(0, 172, 193),
        "cmus" => Color::rgb(76, 175, 80),
        "mopidy" => Color::rgb(255, 87, 34),
        "mpd" => Color::rgb(0, 150, 136),
        "plexamp" => Color::rgb(229, 160, 13),
        "tidal" | "tidal-hifi" => Color::rgb(0, 200, 255),
        "deezer" => Color::rgb(162, 56, 255),
        "youtube-music" | "youtubemusic" => Color::rgb(255, 0, 0),
        "cider" | "apple-music" => Color::rgb(250, 45, 72),
        "feishin" => Color::rgb(0, 122, 255),
        "supersonic" => Color::rgb(124, 77, 255),
        _ => Color::rgb(56, 189, 248),
    }
}

fn status_accent(accent: Color, status: PlaybackStatus) -> Color {
    match status {
        PlaybackStatus::Playing => accent,
        PlaybackStatus::Paused => style::blend(accent, widget_design::GREY, 0.55),
        PlaybackStatus::Stopped | PlaybackStatus::Unknown => {
            style::blend(accent, widget_design::GREY, 0.80)
        }
    }
}

fn install(app: &Rc<App>) {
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
            if let Some(app) = weak.upgrade() {
                if let Some(actual) = app.actual_size() {
                    app.base.set(actual);
                }
                app.render();
                app.reveal();
            }
        });
    }

    {
        let weak = Rc::downgrade(app);
        app.card.previous_button().connect_clicked(move |_| {
            if let Some(app) = weak.upgrade() {
                app.perform(Action::Previous);
            }
        });
        let weak = Rc::downgrade(app);
        app.card.play_button().connect_clicked(move |_| {
            if let Some(app) = weak.upgrade() {
                app.perform(Action::PlayPause);
            }
        });
        let weak = Rc::downgrade(app);
        app.card.next_button().connect_clicked(move |_| {
            if let Some(app) = weak.upgrade() {
                app.perform(Action::Next);
            }
        });
    }

    {
        let weak = Rc::downgrade(app);
        app.card.connect_volume_changed(move |value| {
            let Some(app) = weak.upgrade() else {
                return;
            };
            // Move the label and speaker icon immediately, but debounce the
            // D-Bus write so a drag is not one method call per pixel.
            app.card.set_volume(value);
            if let NowPlaying::Available(state) = &mut *app.snapshot.borrow_mut() {
                state.volume = Some(value);
            }
            let serial = app.volume_serial.get() + 1;
            app.volume_serial.set(serial);
            let weak = Rc::downgrade(&app);
            glib::timeout_add_local_once(Duration::from_millis(160), move || {
                if let Some(app) = weak.upgrade() {
                    if app.volume_serial.get() == serial {
                        app.apply_volume(value);
                    }
                }
            });
        });
    }

    {
        let weak = Rc::downgrade(app);
        app.card.volume_button().connect_clicked(move |_| {
            let Some(app) = weak.upgrade() else {
                return;
            };
            let value = app.card.toggle_mute();
            // Cancel any volume write still waiting in the drag debounce so
            // it cannot restore the pre-mute value.
            app.volume_serial.set(app.volume_serial.get() + 1);
            app.card.set_volume(value);
            app.apply_volume(value);
        });
    }

    {
        let weak = Rc::downgrade(app);
        app.card.connect_seek(move |position| {
            let Some(app) = weak.upgrade() else {
                return;
            };
            if let NowPlaying::Available(state) = &mut *app.snapshot.borrow_mut() {
                state.position = Some(position);
            }
            let serial = app.seek_serial.get() + 1;
            app.seek_serial.set(serial);
            let weak = Rc::downgrade(&app);
            glib::timeout_add_local_once(Duration::from_millis(120), move || {
                if let Some(app) = weak.upgrade() {
                    if app.seek_serial.get() == serial {
                        app.apply_seek(position);
                    }
                }
            });
        });
    }
}

fn start_timers(app: &Rc<App>) {
    let snapshot_app = Rc::clone(app);
    glib::timeout_add_local(Duration::from_millis(SNAPSHOT_MS), move || {
        snapshot_app.drain_snapshots();
        glib::ControlFlow::Continue
    });

    let life_app = Rc::downgrade(app);
    glib::timeout_add_local(Duration::from_millis(LIFE_MS), move || {
        let Some(app) = life_app.upgrade() else {
            return glib::ControlFlow::Break;
        };
        if app.check_life() {
            glib::ControlFlow::Continue
        } else {
            glib::ControlFlow::Break
        }
    });

    let art_app = Rc::clone(app);
    glib::timeout_add_local(Duration::from_millis(ART_POLL_MS), move || {
        art_app.drain_art();
        glib::ControlFlow::Continue
    });

    let resize_app = Rc::clone(app);
    glib::timeout_add_local(Duration::from_millis(RESIZE_MS), move || {
        let actual = (resize_app.window.width(), resize_app.window.height());
        resize_app.handle_size(actual);
        glib::ControlFlow::Continue
    });
}

fn configure_window(window: &gtk::Window) {
    window.set_decorated(false);
    window.set_resizable(true);
    let (width, height) = initial_size();
    window.set_default_size(width.round() as i32, height.round() as i32);
    window.set_size_request(MIN_WIDTH, MIN_HEIGHT);
    window.add_css_class("music-window");
    window.set_title(Some("Ultrabolic · music"));
}

fn build_app(window: gtk::Window, options: Options) {
    let target = std::env::var("ULTRABOLIC_WIDGET_PID")
        .ok()
        .and_then(|value| value.parse::<i32>().ok());
    let mut source: Box<dyn MusicSource> = if options.demo {
        Box::new(DemoSource::new())
    } else {
        let mut source = MprisSource::new();
        source.set_player_override(options.player);
        source.set_target_pid(target.map(|pid| pid as u32));
        Box::new(source)
    };
    let snapshot = source.snapshot();

    let css = gtk::CssProvider::new();
    if let Some(display) = gdk::Display::default() {
        gtk::style_context_add_provider_for_display(
            &display,
            &css,
            gtk::STYLE_PROVIDER_PRIORITY_APPLICATION,
        );
    }

    let system_theme = widget_theme::current();
    let instance_lock = target.and_then(lock_path);
    let app = Rc::new(App::new(
        window,
        source,
        css,
        snapshot,
        system_theme,
        target,
        instance_lock,
    ));
    if let Some(path) = app.instance_lock.as_ref() {
        let _ = fs::write(path, std::process::id().to_string());
    }
    {
        let lock = app.instance_lock.clone();
        app.window.connect_destroy(move |_| {
            if let Some(path) = lock.as_ref() {
                if let Ok(text) = fs::read_to_string(path) {
                    if text.trim() == std::process::id().to_string() {
                        let _ = fs::remove_file(path);
                    }
                }
            }
        });
    }
    install(&app);

    let theme_app = Rc::downgrade(&app);
    widget_theme::watch_seeded(
        system_theme,
        move |theme| {
            if let Some(app) = theme_app.upgrade() {
                app.system_theme.set(theme);
                app.invalidate_art();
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
    std::env::set_var("GTK_USE_PORTAL", "0");

    let options = match Options::parse(std::env::args().skip(1)) {
        Ok(options) => options,
        Err(message) => {
            eprintln!("music-card: {message}");
            std::process::exit(2);
        }
    };

    if options.dump {
        let target = std::env::var("ULTRABOLIC_WIDGET_PID")
            .ok()
            .and_then(|value| value.parse::<u32>().ok());
        let mut source: Box<dyn MusicSource> = if options.demo {
            Box::new(DemoSource::new())
        } else {
            let mut source = MprisSource::new();
            source.set_player_override(options.player);
            source.set_target_pid(target);
            Box::new(source)
        };
        let snapshot = source.snapshot();
        match serde_json::to_string_pretty(&snapshot) {
            Ok(json) => println!("{json}"),
            Err(error) => {
                eprintln!("music-card: cannot serialize snapshot: {error}");
                std::process::exit(1);
            }
        }
        return;
    }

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

#[derive(Debug, Clone, PartialEq, Eq)]
struct Options {
    demo: bool,
    dump: bool,
    player: Option<String>,
}

impl Options {
    fn parse(arguments: impl Iterator<Item = String>) -> Result<Self, String> {
        let mut options = Self {
            demo: false,
            dump: false,
            player: None,
        };
        let mut arguments = arguments.peekable();
        while let Some(argument) = arguments.next() {
            match argument.as_str() {
                "--demo" => options.demo = true,
                "--dump" => options.dump = true,
                "--player" => {
                    let value = arguments
                        .next()
                        .ok_or_else(|| "option `--player` requires a value".to_string())?;
                    options.player = Some(non_empty("--player", value)?);
                }
                "-h" | "--help" => {
                    print!("{USAGE}");
                    std::process::exit(0);
                }
                "-V" | "--version" => {
                    println!("music-card {}", env!("CARGO_PKG_VERSION"));
                    std::process::exit(0);
                }
                _ if argument.starts_with("--player=") => {
                    let value = argument["--player=".len()..].to_string();
                    options.player = Some(non_empty("--player", value)?);
                }
                _ => return Err(format!("unknown argument `{argument}`\n\n{USAGE}")),
            }
        }
        if options.player.is_none() {
            options.player = std::env::var("MUSIC_PLAYER")
                .ok()
                .map(|value| value.trim().to_string())
                .filter(|value| !value.is_empty());
        }
        Ok(options)
    }
}

fn non_empty(option: &str, value: String) -> Result<String, String> {
    let value = value.trim().to_string();
    if value.is_empty() {
        Err(format!("option `{option}` requires a non-empty value"))
    } else {
        Ok(value)
    }
}

const USAGE: &str = "\
Usage: music-card [--demo] [--dump] [--player NAME]

Show any MPRIS player as a compact GTK4 card. The card is a normal Wayland
client; the compositor places it in the slot.

Options:
  --demo             use built-in fake metadata and generated artwork
  --dump             print the NowPlaying model as JSON and exit
  --player NAME      select a bus name, bus suffix (spotify), or identity;
                     falls back to the MUSIC_PLAYER environment variable
  -h, --help         show this help
  -V, --version      show the version
";

#[cfg(test)]
mod tests {
    use super::*;

    fn parse(arguments: &[&str]) -> Result<Options, String> {
        Options::parse(arguments.iter().map(|value| value.to_string()))
    }

    #[test]
    fn parses_the_documented_forms() {
        let options = parse(&["--demo", "--dump"]).unwrap();
        assert!(options.demo);
        assert!(options.dump);
        assert!(options.player.is_none());

        let options = parse(&["--player", "spotify"]).unwrap();
        assert_eq!(options.player.as_deref(), Some("spotify"));

        let options = parse(&["--player=firefox", "--dump"]).unwrap();
        assert_eq!(options.player.as_deref(), Some("firefox"));
    }

    #[test]
    fn rejects_bad_arguments() {
        assert!(parse(&["--player"]).is_err());
        assert!(parse(&["--player", "  "]).is_err());
        assert!(parse(&["--wat"]).is_err());
    }

    #[test]
    fn offline_reasons_have_a_short_headline() {
        assert_eq!(
            unavailable_text("no D-Bus session bus: connection refused").0,
            "MPRIS unavailable"
        );
        assert_eq!(
            unavailable_text("no MPRIS media players found on the session bus").0,
            "Nothing playing"
        );
        assert_eq!(
            unavailable_text("no MPRIS player matches 'foo'").0,
            "Player not found"
        );
    }
}
