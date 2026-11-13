//! The now-playing card: artwork, track text, transport controls and band.
//!
//! The layout mirrors the terminal card: an accent-coloured surface carries the
//! headline, a dark band carries time, progress and transport. The same card
//! renders an available player and the offline state; only the text and enabled
//! controls change.

use std::cell::{Cell, RefCell};
use std::f64::consts::PI;
use std::rc::Rc;

use gtk::prelude::*;
use gtk::{cairo, gdk, pango};
use gtk4 as gtk;
use music_core::PlaybackStatus;
use widget_design::{Color, JobMark, NERD_FONT};
use widget_gtk::clamp::WidthClamp;
use widget_gtk::fit::{tighten, SANS};
use widget_gtk::layers::Layers;
use widget_gtk::marquee::Marquee;

use crate::style::Theme;

type SeekCallback = Rc<RefCell<Option<Box<dyn Fn(f64)>>>>;
type VolumeCallback = Rc<RefCell<Option<Box<dyn Fn(f64)>>>>;

pub struct CardView {
    pub available: bool,
    pub status: PlaybackStatus,
    pub provider_key: String,
    pub mark: JobMark,
    pub title: String,
    pub artist: String,
    pub album: String,
    pub position: Option<f64>,
    pub duration: Option<f64>,
    pub can_previous: bool,
    pub can_play_pause: bool,
    pub can_next: bool,
    pub can_seek: bool,
    pub volume: Option<f64>,
    pub can_volume: bool,
    pub art_url: Option<String>,
    /// Stable identity for generated fallback artwork.
    pub art_seed: String,
}

pub struct MusicCard {
    root: Layers,
    body: gtk::Box,
    ghost_area: gtk::DrawingArea,
    ghost_mark: Rc<Cell<JobMark>>,
    ghost_size: Rc<Cell<f64>>,
    ghost_ink: Rc<Cell<Color>>,
    art_frame: Layers,
    art: gtk::Picture,
    info: gtk::Box,
    title: gtk::Label,
    title_box: Marquee,
    artist: gtk::Label,
    artist_clamp: WidthClamp,
    album: gtk::Label,
    album_clamp: WidthClamp,
    elapsed: gtk::Label,
    seek_area: gtk::DrawingArea,
    seek_fraction: Rc<Cell<f64>>,
    seek_duration: Rc<Cell<f64>>,
    seek_preview: Rc<Cell<bool>>,
    seek_accent: Rc<Cell<Color>>,
    seek_track: Rc<Cell<Color>>,
    seek_callback: SeekCallback,
    total: gtk::Label,
    previous: gtk::Button,
    play: gtk::Button,
    next: gtk::Button,
    previous_icon: gtk::Image,
    play_icon: gtk::Image,
    next_icon: gtk::Image,
    transport: gtk::Box,
    controls_spacer: gtk::Box,
    volume_open: gtk::MenuButton,
    volume_open_icon: gtk::Image,
    volume_button: gtk::Button,
    volume_icon: gtk::Image,
    volume_area: gtk::DrawingArea,
    volume_fraction: Rc<Cell<f64>>,
    volume_accent: Rc<Cell<Color>>,
    volume_track: Rc<Cell<Color>>,
    volume_callback: VolumeCallback,
    volume_value: gtk::Label,
    volume_current: Cell<f64>,
    volume_last: Cell<f64>,
    volume_preview: Rc<Cell<bool>>,
}

impl MusicCard {
    pub fn new() -> Self {
        let root = gtk::Box::new(gtk::Orientation::Vertical, 0);

        let body = gtk::Box::new(gtk::Orientation::Horizontal, 0);
        body.add_css_class("music-body");
        body.set_vexpand(true);

        let ghost_mark = Rc::new(Cell::new(JobMark::Status('●')));
        let ghost_size = Rc::new(Cell::new(0.0));
        let ghost_ink = Rc::new(Cell::new(Color::rgba(0.0, 0.0, 0.0, 0.1)));
        let ghost_area = gtk::DrawingArea::new();
        ghost_area.set_hexpand(true);
        ghost_area.set_vexpand(true);
        ghost_area.set_can_target(false);
        {
            let mark = Rc::clone(&ghost_mark);
            let size = Rc::clone(&ghost_size);
            let ink = Rc::clone(&ghost_ink);
            ghost_area.set_draw_func(move |area, cr, width, height| {
                let mark = mark.get();
                let size = size.get();
                if size <= 0.0 || width <= 0 || height <= 0 {
                    return;
                }
                let nerd = mark.uses_nerd_font();
                let context = area.pango_context();
                let mut description = pango::FontDescription::new();
                description.set_family(if nerd { NERD_FONT } else { SANS });
                description.set_weight(if nerd {
                    pango::Weight::Normal
                } else {
                    pango::Weight::Ultraheavy
                });
                description.set_absolute_size(size * f64::from(pango::SCALE));
                let layout = pango::Layout::new(&context);
                layout.set_font_description(Some(&description));
                layout.set_text(&mark.text().to_string());
                let (ink_rect, _) = layout.pixel_extents();
                let margin = (size * 0.06).max(4.0);
                let x = f64::from(width)
                    - f64::from(ink_rect.width())
                    - margin
                    - f64::from(ink_rect.x());
                let y = margin - f64::from(ink_rect.y());
                let color = ink.get();
                cr.set_source_rgba(color.r, color.g, color.b, color.a);
                cr.move_to(x, y);
                pangocairo::functions::show_layout(cr, &layout);
            });
        }

        let art_frame = Layers::new();
        art_frame.add_css_class("art-frame");
        art_frame.set_valign(gtk::Align::Center);
        let art = gtk::Picture::new();
        art.set_can_shrink(true);
        art.set_content_fit(gtk::ContentFit::Cover);
        art_frame.set_front(Some(&art));
        body.append(&art_frame);

        let info = gtk::Box::new(gtk::Orientation::Vertical, 0);
        info.set_hexpand(true);
        info.set_valign(gtk::Align::Center);

        let title = gtk::Label::new(None);
        title.add_css_class("title");
        title.set_xalign(0.0);
        title.set_single_line_mode(true);
        tighten(&title);
        let title_box = Marquee::new();
        title_box.set_child(&title);

        let artist = gtk::Label::new(None);
        artist.add_css_class("artist");
        artist.set_xalign(0.0);
        artist.set_hexpand(true);
        artist.set_single_line_mode(true);
        artist.set_ellipsize(pango::EllipsizeMode::End);
        tighten(&artist);
        let artist_clamp = WidthClamp::new();
        artist_clamp.set_child(&artist);

        let album = gtk::Label::new(None);
        album.add_css_class("album");
        album.set_xalign(0.0);
        album.set_hexpand(true);
        album.set_single_line_mode(true);
        album.set_ellipsize(pango::EllipsizeMode::End);
        tighten(&album);
        let album_clamp = WidthClamp::new();
        album_clamp.set_child(&album);

        info.append(&title_box);
        info.append(&artist_clamp);
        info.append(&album_clamp);
        body.append(&info);
        root.append(&body);

        let band = gtk::Box::new(gtk::Orientation::Vertical, 0);
        band.add_css_class("band");

        let progress_row = gtk::Box::new(gtk::Orientation::Horizontal, 0);
        progress_row.add_css_class("progress-row");
        progress_row.set_valign(gtk::Align::Center);
        let elapsed = gtk::Label::new(Some("0:00"));
        elapsed.add_css_class("time");
        elapsed.set_xalign(0.0);
        elapsed.set_valign(gtk::Align::Center);
        elapsed.set_single_line_mode(true);
        elapsed.set_width_chars(5);
        tighten(&elapsed);
        let total = gtk::Label::new(Some("--:--"));
        total.add_css_class("time");
        total.set_xalign(1.0);
        total.set_valign(gtk::Align::Center);
        total.set_single_line_mode(true);
        total.set_width_chars(5);
        tighten(&total);
        let seek_duration = Rc::new(Cell::new(0.0_f64));
        let seek_fraction = Rc::new(Cell::new(0.0_f64));
        let seek_preview = Rc::new(Cell::new(false));
        let seek_accent = Rc::new(Cell::new(Color::rgb(29, 185, 84)));
        let seek_track = Rc::new(Cell::new(Color::rgba(0.0, 0.0, 0.0, 0.15)));
        let seek_callback: SeekCallback = Rc::new(RefCell::new(None));
        let seek_area = gtk::DrawingArea::new();
        seek_area.set_hexpand(true);
        seek_area.set_valign(gtk::Align::Center);
        seek_area.set_cursor_from_name(Some("pointer"));
        seek_area.set_tooltip_text(Some("Click or drag to seek"));
        {
            let fraction = Rc::clone(&seek_fraction);
            let accent = Rc::clone(&seek_accent);
            let track = Rc::clone(&seek_track);
            seek_area.set_draw_func(move |_, cr, width, height| {
                let width = f64::from(width);
                let height = f64::from(height);
                if width <= 0.0 || height <= 0.0 {
                    return;
                }
                let bar_height = (height * 0.18).clamp(2.0, 4.0);
                let bar_y = (height - bar_height) / 2.0;
                let radius = bar_height / 2.0;
                rounded_rect(cr, 0.0, bar_y, width, bar_height, radius);
                let color = track.get();
                cr.set_source_rgba(color.r, color.g, color.b, color.a);
                let _ = cr.fill();

                let fraction = fraction.get().clamp(0.0, 1.0);
                let knob_radius = (height * 0.30).clamp(4.0, 7.0);
                if fraction > 0.0 {
                    let fill_width = (width * fraction).max(bar_height.min(width));
                    rounded_rect(cr, 0.0, bar_y, fill_width, bar_height, radius);
                    let color = accent.get();
                    cr.set_source_rgba(color.r, color.g, color.b, color.a);
                    let _ = cr.fill();
                }
                let x = (width * fraction).clamp(knob_radius, width - knob_radius);
                cr.arc(x, height / 2.0, knob_radius, 0.0, 2.0 * PI);
                let color = accent.get();
                cr.set_source_rgba(color.r, color.g, color.b, color.a);
                let _ = cr.fill();
            });
        }
        {
            let area = seek_area.clone();
            let duration = Rc::clone(&seek_duration);
            let fraction = Rc::clone(&seek_fraction);
            let preview = Rc::clone(&seek_preview);
            let callback = Rc::clone(&seek_callback);
            let elapsed = elapsed.clone();
            let click = gtk::GestureClick::new();
            click.connect_released(move |_, _, x, _| {
                let width = f64::from(area.width());
                let duration = duration.get();
                if width <= 0.0 || duration <= 0.0 {
                    return;
                }
                let value = (x / width).clamp(0.0, 1.0);
                preview.set(false);
                fraction.set(value);
                elapsed.set_text(&music_core::format_time(Some(value * duration)));
                area.queue_draw();
                if let Some(callback) = callback.borrow().as_ref() {
                    callback(value * duration);
                }
            });
            seek_area.add_controller(click);
        }
        {
            let area = seek_area.clone();
            let duration = Rc::clone(&seek_duration);
            let fraction = Rc::clone(&seek_fraction);
            let preview = Rc::clone(&seek_preview);
            let callback = Rc::clone(&seek_callback);
            let elapsed = elapsed.clone();
            let drag = gtk::GestureDrag::new();
            {
                let preview = Rc::clone(&preview);
                drag.connect_drag_begin(move |_, _, _| preview.set(true));
            }
            {
                let preview = Rc::clone(&preview);
                drag.connect_cancel(move |_, _| preview.set(false));
            }
            {
                let area = area.clone();
                let duration = Rc::clone(&duration);
                let fraction = Rc::clone(&fraction);
                let elapsed = elapsed.clone();
                drag.connect_drag_update(move |gesture, offset_x, _| {
                    let width = f64::from(area.width());
                    let duration = duration.get();
                    if width <= 0.0 || duration <= 0.0 {
                        return;
                    }
                    let start = gesture.start_point().map(|(x, _)| x).unwrap_or(0.0);
                    let value = ((start + offset_x) / width).clamp(0.0, 1.0);
                    seek_set_fraction(&fraction, &area, value);
                    elapsed.set_text(&music_core::format_time(Some(value * duration)));
                });
            }
            {
                let area = area.clone();
                let duration = Rc::clone(&duration);
                let fraction = Rc::clone(&fraction);
                let preview = Rc::clone(&preview);
                let callback = Rc::clone(&callback);
                drag.connect_drag_end(move |gesture, offset_x, _| {
                    let width = f64::from(area.width());
                    let duration = duration.get();
                    preview.set(false);
                    if width <= 0.0 || duration <= 0.0 {
                        return;
                    }
                    let start = gesture.start_point().map(|(x, _)| x).unwrap_or(0.0);
                    let value = ((start + offset_x) / width).clamp(0.0, 1.0);
                    seek_set_fraction(&fraction, &area, value);
                    if let Some(callback) = callback.borrow().as_ref() {
                        callback(value * duration);
                    }
                });
            }
            seek_area.add_controller(drag);
        }
        progress_row.append(&elapsed);
        progress_row.append(&seek_area);
        progress_row.append(&total);
        band.append(&progress_row);

        let (previous, previous_icon) = media_button("media-skip-backward-symbolic");
        let (play, play_icon) = media_button("media-playback-start-symbolic");
        play.add_css_class("play-button");
        let (next, next_icon) = media_button("media-skip-forward-symbolic");

        let transport = gtk::Box::new(gtk::Orientation::Horizontal, 0);
        transport.add_css_class("transport");
        transport.set_halign(gtk::Align::Center);
        transport.append(&previous);
        transport.append(&play);
        transport.append(&next);

        let controls_spacer = gtk::Box::new(gtk::Orientation::Horizontal, 0);
        controls_spacer.set_visible(false);
        let controls = gtk::CenterBox::new();
        controls.add_css_class("controls");
        controls.set_start_widget(Some(&controls_spacer));
        controls.set_center_widget(Some(&transport));

        let volume_icon = gtk::Image::from_icon_name("audio-volume-high-symbolic");
        volume_icon.add_css_class("volume-icon");
        let volume_button = gtk::Button::new();
        volume_button.set_child(Some(&volume_icon));
        volume_button.add_css_class("volume-mute");
        volume_button.set_focus_on_click(false);
        volume_button.set_valign(gtk::Align::Center);
        let volume_fraction = Rc::new(Cell::new(0.0_f64));
        let volume_accent = Rc::new(Cell::new(Color::rgb(29, 185, 84)));
        let volume_track = Rc::new(Cell::new(Color::rgba(1.0, 1.0, 1.0, 0.15)));
        let volume_callback: VolumeCallback = Rc::new(RefCell::new(None));
        let volume_area = gtk::DrawingArea::new();
        volume_area.set_hexpand(true);
        volume_area.set_size_request(110, -1);
        volume_area.set_valign(gtk::Align::Center);
        volume_area.set_cursor_from_name(Some("pointer"));
        volume_area.set_tooltip_text(Some("Click or drag to set volume"));
        {
            let fraction = Rc::clone(&volume_fraction);
            let accent = Rc::clone(&volume_accent);
            let track = Rc::clone(&volume_track);
            volume_area.set_draw_func(move |_, cr, width, height| {
                let width = f64::from(width);
                let height = f64::from(height);
                if width <= 0.0 || height <= 0.0 {
                    return;
                }
                let bar_height = (height * 0.18).clamp(2.0, 4.0);
                let bar_y = (height - bar_height) / 2.0;
                let radius = bar_height / 2.0;
                rounded_rect(cr, 0.0, bar_y, width, bar_height, radius);
                let color = track.get();
                cr.set_source_rgba(color.r, color.g, color.b, color.a);
                let _ = cr.fill();

                let fraction = fraction.get().clamp(0.0, 1.0);
                let knob_radius = (height * 0.30).clamp(4.0, 7.0);
                if fraction > 0.0 {
                    let fill_width = (width * fraction).max(bar_height.min(width));
                    rounded_rect(cr, 0.0, bar_y, fill_width, bar_height, radius);
                    let color = accent.get();
                    cr.set_source_rgba(color.r, color.g, color.b, color.a);
                    let _ = cr.fill();
                }
                let x = (width * fraction).clamp(knob_radius, width - knob_radius);
                cr.arc(x, height / 2.0, knob_radius, 0.0, 2.0 * PI);
                let color = accent.get();
                cr.set_source_rgba(color.r, color.g, color.b, color.a);
                let _ = cr.fill();
            });
        }
        let volume_value = gtk::Label::new(Some("—"));
        volume_value.add_css_class("volume-value");
        volume_value.set_xalign(1.0);
        volume_value.set_valign(gtk::Align::Center);
        volume_value.set_single_line_mode(true);
        volume_value.set_width_chars(4);
        volume_value.set_size_request(30, -1);
        tighten(&volume_value);

        let volume_preview = Rc::new(Cell::new(false));
        let volume_preview_serial = Rc::new(Cell::new(0u64));
        let hold_preview: Rc<dyn Fn()> = Rc::new({
            let preview = Rc::clone(&volume_preview);
            let serial = Rc::clone(&volume_preview_serial);
            move || {
                preview.set(true);
                serial.set(serial.get() + 1);
                let mine = serial.get();
                let preview = Rc::clone(&preview);
                let serial = Rc::clone(&serial);
                gtk::glib::timeout_add_local_once(
                    std::time::Duration::from_millis(600),
                    move || {
                        if serial.get() == mine {
                            preview.set(false);
                        }
                    },
                );
            }
        });

        {
            let area = volume_area.clone();
            let fraction = Rc::clone(&volume_fraction);
            let callback = Rc::clone(&volume_callback);
            let hold = Rc::clone(&hold_preview);
            let click = gtk::GestureClick::new();
            click.connect_released(move |_, _, x, _| {
                let width = f64::from(area.width());
                if width <= 0.0 {
                    return;
                }
                let value = (x / width).clamp(0.0, 1.0);
                set_volume_fraction(&fraction, &area, value);
                hold();
                if let Some(callback) = callback.borrow().as_ref() {
                    callback(value);
                }
            });
            volume_area.add_controller(click);
        }
        {
            let area = volume_area.clone();
            let fraction = Rc::clone(&volume_fraction);
            let callback = Rc::clone(&volume_callback);
            let drag = gtk::GestureDrag::new();
            {
                let hold = hold_preview.clone();
                drag.connect_drag_begin(move |_, _, _| hold());
            }
            {
                let area = area.clone();
                let fraction = Rc::clone(&fraction);
                let value_label = volume_value.clone();
                drag.connect_drag_update(move |gesture, offset_x, _| {
                    let width = f64::from(area.width());
                    if width <= 0.0 {
                        return;
                    }
                    let start = gesture.start_point().map(|(x, _)| x).unwrap_or(0.0);
                    let value = ((start + offset_x) / width).clamp(0.0, 1.0);
                    set_volume_fraction(&fraction, &area, value);
                    value_label.set_text(&format!("{:.0}%", (value * 100.0).round()));
                });
            }
            {
                let area = area.clone();
                let fraction = Rc::clone(&fraction);
                let hold = Rc::clone(&hold_preview);
                drag.connect_drag_end(move |gesture, offset_x, _| {
                    let width = f64::from(area.width());
                    if width <= 0.0 {
                        return;
                    }
                    let start = gesture.start_point().map(|(x, _)| x).unwrap_or(0.0);
                    let value = ((start + offset_x) / width).clamp(0.0, 1.0);
                    set_volume_fraction(&fraction, &area, value);
                    hold();
                    if let Some(callback) = callback.borrow().as_ref() {
                        callback(value);
                    }
                });
            }
            volume_area.add_controller(drag);
        }
        volume_value.set_hexpand(true);
        let volume_buttons = gtk::Box::new(gtk::Orientation::Horizontal, 6);
        volume_buttons.append(&volume_button);
        volume_buttons.append(&volume_value);
        let popover_box = gtk::Box::new(gtk::Orientation::Vertical, 4);
        popover_box.append(&volume_area);
        popover_box.append(&volume_buttons);
        let popover = gtk::Popover::new();
        popover.add_css_class("volume-popover");
        popover.set_has_arrow(false);
        popover.set_child(Some(&popover_box));
        let volume_open_icon = gtk::Image::from_icon_name("audio-volume-high-symbolic");
        volume_open_icon.add_css_class("volume-icon");
        let volume_open = gtk::MenuButton::new();
        volume_open.add_css_class("volume-open");
        volume_open.set_focus_on_click(false);
        volume_open.set_valign(gtk::Align::Center);
        volume_open.set_child(Some(&volume_open_icon));
        volume_open.set_popover(Some(&popover));
        volume_open.set_tooltip_text(Some("Volume"));
        volume_open.set_visible(false);
        controls.set_end_widget(Some(&volume_open));

        band.append(&controls);
        root.append(&band);

        let card = Layers::new();
        card.add_css_class("card");
        card.set_back(Some(&ghost_area));
        card.set_front(Some(&root));

        Self {
            root: card,
            body,
            ghost_area,
            ghost_mark,
            ghost_size,
            ghost_ink,
            art_frame,
            art,
            info,
            title,
            title_box,
            artist,
            artist_clamp,
            album,
            album_clamp,
            elapsed,
            seek_area,
            seek_fraction,
            seek_duration,
            seek_preview,
            seek_accent,
            seek_track,
            seek_callback,
            total,
            previous,
            play,
            next,
            previous_icon,
            play_icon,
            next_icon,
            transport,
            controls_spacer,
            volume_open,
            volume_open_icon,
            volume_button,
            volume_icon,
            volume_area,
            volume_fraction,
            volume_accent,
            volume_track,
            volume_callback,
            volume_value,
            volume_current: Cell::new(0.0),
            volume_last: Cell::new(1.0),
            volume_preview,
        }
    }

    pub fn root(&self) -> &Layers {
        &self.root
    }
    pub fn previous_button(&self) -> &gtk::Button {
        &self.previous
    }

    pub fn play_button(&self) -> &gtk::Button {
        &self.play
    }

    pub fn next_button(&self) -> &gtk::Button {
        &self.next
    }

    /// Replace the cover. The caller keeps ownership of the texture through the
    /// picture's paintable reference.
    pub fn set_art(&self, texture: Option<&gdk::Texture>) {
        self.art.set_paintable(texture);
    }

    pub fn invalidate_marquee(&self) {
        self.title_box.invalidate();
    }

    pub fn connect_volume_changed<F: Fn(f64) + 'static>(&self, callback: F) {
        *self.volume_callback.borrow_mut() = Some(Box::new(callback));
    }

    pub fn connect_seek<F: Fn(f64) + 'static>(&self, callback: F) {
        *self.seek_callback.borrow_mut() = Some(Box::new(callback));
    }

    fn set_position(&self, position: Option<f64>, duration: Option<f64>) {
        let duration_seconds = duration.filter(|value| value.is_finite() && *value > 0.0);
        self.seek_duration.set(duration_seconds.unwrap_or(0.0));
        let fraction = match (position, duration_seconds) {
            (Some(position), Some(duration)) => (position / duration).clamp(0.0, 1.0),
            _ => 0.0,
        };
        if !self.seek_preview.get() {
            self.seek_fraction.set(fraction);
            self.elapsed.set_text(&music_core::format_time(position));
        }
        self.seek_area.queue_draw();
        self.total
            .set_text(&music_core::format_time(duration_seconds));
    }

    /// Update the slider, label and speaker icon without emitting a new D-Bus
    /// action from the caller. GTK only emits `value-changed` when the value
    /// actually changes, so a programmatic sync is quiet unless it differs.
    pub fn set_volume(&self, volume: f64) {
        if !volume.is_finite() {
            self.set_volume_unavailable();
            return;
        }
        let volume = volume.clamp(0.0, 1.0);
        self.volume_current.set(volume);
        if volume > 0.001 {
            self.volume_last.set(volume);
        }
        self.volume_fraction.set(volume);
        self.volume_area.queue_draw();
        self.volume_value
            .set_text(&format!("{:.0}%", (volume * 100.0).round()));
        self.volume_value.queue_draw();
        set_icon(&self.volume_icon, volume_icon_name(volume));
        set_icon(&self.volume_open_icon, volume_icon_name(volume));
    }

    pub fn set_volume_unavailable(&self) {
        self.volume_current.set(0.0);
        self.volume_value.set_text("—");
        set_icon(&self.volume_icon, "audio-volume-muted-symbolic");
        set_icon(&self.volume_open_icon, "audio-volume-muted-symbolic");
    }

    pub fn volume_button(&self) -> &gtk::Button {
        &self.volume_button
    }

    /// Toggle between the current volume and silence. Returns the value the
    /// caller should send to the player.
    pub fn toggle_mute(&self) -> f64 {
        let current = self.volume_current.get();
        if current > 0.001 {
            self.volume_last.set(current);
            0.0
        } else {
            let last = self.volume_last.get();
            if last > 0.001 {
                last
            } else {
                1.0
            }
        }
    }

    pub fn update(&self, view: &CardView, theme: &Theme) {
        let metrics = theme.metrics;
        let gap = metrics.gap();

        self.ghost_mark.set(view.mark);
        self.ghost_size.set(theme.ghost_size);
        self.ghost_ink.set(theme.palette.ghost);
        self.ghost_area.queue_draw();

        if self.title.text() != view.title {
            self.title.set_text(&view.title);
            self.title_box.reset();
        }
        self.art.set_opacity(
            if view.available && view.status != PlaybackStatus::Playing {
                0.65
            } else {
                1.0
            },
        );
        let artist_text = view.artist.trim();
        let album_text = view.album.trim();
        self.artist.set_text(if artist_text.is_empty() {
            " "
        } else {
            artist_text
        });
        self.artist_clamp.set_visible(!artist_text.is_empty());
        self.album.set_text(if album_text.is_empty() {
            " "
        } else {
            album_text
        });
        self.album_clamp.set_visible(!album_text.is_empty());
        self.title.set_tooltip_text(None);
        self.artist.set_tooltip_text(None);
        self.album.set_tooltip_text(None);

        let art = theme.art_size.round().max(24.0) as i32;
        self.art_frame.set_size_request(art, art);
        self.art.set_size_request(art, art);
        self.body.set_spacing((gap * 1.5).round() as i32);
        self.info.set_spacing(if metrics.height < 170.0 {
            0
        } else {
            (gap * 0.45).round() as i32
        });

        let text_width = theme.text_width.max(40.0);
        self.artist_clamp.set_max_width(text_width.round() as i32);
        self.album_clamp.set_max_width(text_width.round() as i32);

        self.seek_area
            .set_sensitive(view.can_seek && view.duration.is_some());
        self.seek_accent.set(theme.accent);
        self.seek_track.set(theme.palette.progress_track);
        self.seek_area
            .set_height_request((metrics.progress_height() + 9.0).max(12.0) as i32);
        self.set_position(view.position, view.duration);

        self.previous.set_sensitive(view.can_previous);
        self.play.set_sensitive(view.can_play_pause);
        self.next.set_sensitive(view.can_next);
        let playing = view.status == PlaybackStatus::Playing;
        set_icon(
            &self.play_icon,
            if playing {
                "media-playback-pause-symbolic"
            } else {
                "media-playback-start-symbolic"
            },
        );
        self.play.set_tooltip_text(None);

        let icon = theme.icon_size.round().max(8.0) as i32;
        self.previous_icon.set_pixel_size(icon);
        self.next_icon.set_pixel_size(icon);
        self.play_icon
            .set_pixel_size(theme.play_icon_size.round().max(8.0) as i32);
        self.transport.set_spacing((gap * 1.2).round() as i32);

        // A small inner margin keeps the transport row from touching the band.
        self.seek_area.set_margin_start((gap * 0.3).round() as i32);
        self.seek_area.set_margin_end((gap * 0.3).round() as i32);
        let time_width = (theme.time_size * 3.2).max(32.0) as i32;
        self.elapsed.set_size_request(time_width, -1);
        self.total.set_size_request(time_width, -1);
        self.elapsed.set_margin_end((gap * 0.4).round() as i32);
        self.total.set_margin_start((gap * 0.4).round() as i32);

        self.volume_open_icon
            .set_pixel_size((theme.detail_size * 1.7).round().max(12.0) as i32);
        self.volume_icon
            .set_pixel_size((theme.detail_size * 1.5).round().max(12.0) as i32);
        self.volume_area.set_sensitive(view.can_volume);
        self.volume_accent.set(theme.accent);
        self.volume_track.set(theme.palette.progress_track);
        self.volume_area
            .set_height_request((metrics.progress_height() + 9.0).max(12.0) as i32);
        self.volume_button.set_sensitive(view.can_volume);
        if !self.volume_preview.get() {
            match view.volume {
                Some(volume) => self.set_volume(volume),
                None => self.set_volume_unavailable(),
            }
        }

        let volume_visible = view.available && view.volume.is_some() && view.can_volume;
        self.controls_spacer
            .set_size_request((theme.detail_size * 2.2).max(22.0).round() as i32, -1);
        self.controls_spacer.set_visible(volume_visible);
        self.volume_open.set_visible(volume_visible);
        if !volume_visible {
            self.volume_open.popdown();
        }
    }
}

fn volume_icon_name(volume: f64) -> &'static str {
    if volume <= 0.001 {
        "audio-volume-muted-symbolic"
    } else if volume < 0.34 {
        "audio-volume-low-symbolic"
    } else if volume < 0.67 {
        "audio-volume-medium-symbolic"
    } else {
        "audio-volume-high-symbolic"
    }
}

fn media_button(icon_name: &str) -> (gtk::Button, gtk::Image) {
    let image = gtk::Image::from_icon_name(icon_name);
    image.set_pixel_size(18);
    let button = gtk::Button::new();
    button.set_child(Some(&image));
    button.add_css_class("media-button");
    button.set_focus_on_click(false);
    (button, image)
}

fn set_icon(image: &gtk::Image, icon_name: &str) {
    if image.icon_name().as_deref() != Some(icon_name) {
        image.set_icon_name(Some(icon_name));
    }
}

fn seek_set_fraction(fraction: &Rc<Cell<f64>>, area: &gtk::DrawingArea, value: f64) {
    fraction.set(value);
    area.queue_draw();
}

fn set_volume_fraction(fraction: &Rc<Cell<f64>>, area: &gtk::DrawingArea, value: f64) {
    fraction.set(value);
    area.queue_draw();
}

fn rounded_rect(cr: &cairo::Context, x: f64, y: f64, width: f64, height: f64, radius: f64) {
    let radius = radius.min(width / 2.0).min(height / 2.0).max(0.0);
    cr.new_sub_path();
    cr.arc(x + width - radius, y + radius, radius, -PI / 2.0, 0.0);
    cr.arc(
        x + width - radius,
        y + height - radius,
        radius,
        0.0,
        PI / 2.0,
    );
    cr.arc(x + radius, y + height - radius, radius, PI / 2.0, PI);
    cr.arc(x + radius, y + radius, radius, PI, 1.5 * PI);
    cr.close_path();
}
