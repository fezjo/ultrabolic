//! Approved job card: accent surface, big process name, dark band with status,
//! elapsed timer and progress. Hovering adds a details tray below the band
//! without enlarging the headline area.

use std::cell::Cell;
use std::f64::consts::PI;
use std::rc::Rc;

use gtk::prelude::*;
use gtk::{cairo, pango};
use gtk4 as gtk;
use widget_core::{Details, Progress};
use widget_design::{Color, JobMark, Metrics, NERD_FONT};
use widget_gtk::clamp::WidthClamp;
use widget_gtk::fit::{fit_middle, measure_width, no_hyphens, tighten, MONO, SANS};

use crate::style::Theme;

/// The text and state a job-like card draws. Running jobs and editor cards
/// share the layout; only the headline, right-hand value and progress differ.
pub struct JobContent {
    pub name: String,
    /// A small line above the headline: the working directory for a job or
    /// the file's directory for an editor.
    pub subtitle: Option<String>,
    pub mark: JobMark,
    pub status: String,
    /// Elapsed time for a job, empty for an editor.
    pub right: String,
    pub details: Details,
    pub output: Vec<String>,
    pub progress: Option<Progress>,
}

pub struct JobCard {
    root: gtk::Box,
    overlay: gtk::Overlay,
    name: gtk::Label,
    name_clamp: WidthClamp,
    details_clamp: WidthClamp,
    subtitle: gtk::Label,
    subtitle_clamp: WidthClamp,
    ghost_area: gtk::DrawingArea,
    ghost_mark: Rc<Cell<JobMark>>,
    ghost_size: Rc<Cell<f64>>,
    ghost_ink: Rc<Cell<Color>>,
    main_row: gtk::Box,
    status_text: gtk::Label,
    timer: gtk::Label,
    progress_row: gtk::Box,
    progress_area: gtk::DrawingArea,
    progress_text: gtk::Label,
    progress_fraction: Rc<Cell<f64>>,
    accent_cell: Rc<Cell<Color>>,
    track_color: Rc<Cell<Color>>,
    band: gtk::Box,
    details: gtk::Box,
    grid: gtk::Grid,
    command_label: gtk::Label,
    command_value: gtk::Label,
    path_label: gtk::Label,
    path_value: gtk::Label,
    branch_label: gtk::Label,
    branch_value: gtk::Label,
    started_label: gtk::Label,
    started_value: gtk::Label,
    output: gtk::Box,
    output_lines: Vec<gtk::Label>,
}

impl JobCard {
    pub fn new() -> Self {
        let root = gtk::Box::new(gtk::Orientation::Vertical, 0);
        root.add_css_class("card");

        let ghost_mark = Rc::new(Cell::new(JobMark::Status('●')));
        let ghost_size = Rc::new(Cell::new(0.0));
        let ghost_ink = Rc::new(Cell::new(Color::rgb(0, 0, 0)));
        let ghost_area = gtk::DrawingArea::new();
        ghost_area.set_hexpand(true);
        ghost_area.set_vexpand(true);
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
                let (text_width, _) = layout.pixel_size();
                let x = f64::from(width) - f64::from(text_width) - size * 0.12;
                // Nerd Font marks sit on the baseline with much less descent
                // than the heavy status glyphs, so keep them a little lower.
                let y = if nerd { -size * 0.04 } else { -size * 0.10 };
                let color = ink.get();
                cr.set_source_rgba(color.r, color.g, color.b, color.a);
                cr.move_to(x, y);
                pangocairo::functions::show_layout(cr, &layout);
            });
        }

        let subtitle = gtk::Label::new(None);
        subtitle.add_css_class("subtitle");
        subtitle.set_xalign(0.0);
        subtitle.set_yalign(0.0);
        subtitle.set_hexpand(true);
        subtitle.set_valign(gtk::Align::Start);
        subtitle.set_wrap(true);
        subtitle.set_wrap_mode(pango::WrapMode::WordChar);
        subtitle.set_justify(gtk::Justification::Left);
        subtitle.set_lines(1);
        subtitle.set_visible(false);
        tighten(&subtitle);

        let name = gtk::Label::new(None);
        name.add_css_class("process");
        name.set_xalign(0.0);
        name.set_yalign(0.0);
        name.set_hexpand(true);
        name.set_vexpand(true);
        name.set_valign(gtk::Align::Start);
        name.set_wrap(true);
        name.set_wrap_mode(pango::WrapMode::WordChar);
        name.set_justify(gtk::Justification::Left);
        name.set_lines(2);
        name.set_ellipsize(pango::EllipsizeMode::End);
        tighten(&name);

        let subtitle_clamp = WidthClamp::new();
        subtitle_clamp.set_child(&subtitle);

        let name_clamp = WidthClamp::new();
        name_clamp.set_vexpand(true);
        name_clamp.set_child(&name);

        let accent_area = gtk::Box::new(gtk::Orientation::Vertical, 0);
        accent_area.add_css_class("accent-area");
        accent_area.set_hexpand(true);
        accent_area.set_vexpand(true);
        accent_area.append(&subtitle_clamp);
        accent_area.append(&name_clamp);

        let overlay = gtk::Overlay::new();
        overlay.set_hexpand(true);
        overlay.set_vexpand(false);
        overlay.set_child(Some(&ghost_area));
        overlay.add_overlay(&accent_area);
        overlay.set_measure_overlay(&accent_area, false);
        root.append(&overlay);

        let band = gtk::Box::new(gtk::Orientation::Vertical, 0);
        band.set_vexpand(true);
        band.add_css_class("band");

        let main_row = gtk::Box::new(gtk::Orientation::Horizontal, 0);
        let dot = gtk::Label::new(Some("●"));
        dot.add_css_class("dot");
        dot.set_valign(gtk::Align::Center);
        let status_text = gtk::Label::new(None);
        status_text.add_css_class("status");
        status_text.set_valign(gtk::Align::Center);
        status_text.set_single_line_mode(true);
        tighten(&status_text);
        let timer = gtk::Label::new(Some("--:--"));
        timer.add_css_class("timer");
        timer.set_hexpand(true);
        timer.set_xalign(1.0);
        timer.set_valign(gtk::Align::Center);
        timer.set_single_line_mode(true);
        timer.set_ellipsize(pango::EllipsizeMode::End);
        tighten(&timer);
        main_row.append(&dot);
        main_row.append(&status_text);
        main_row.append(&timer);
        band.append(&main_row);

        let progress_fraction = Rc::new(Cell::<f64>::new(0.0));
        let accent_cell = Rc::new(Cell::new(Color::rgb(251, 191, 36)));
        let track_color = Rc::new(Cell::new(Color::rgb(255, 255, 255)));
        let progress_area = gtk::DrawingArea::new();
        progress_area.set_hexpand(true);
        progress_area.set_valign(gtk::Align::Center);
        {
            let fraction = Rc::clone(&progress_fraction);
            let accent = Rc::clone(&accent_cell);
            let track = Rc::clone(&track_color);
            progress_area.set_draw_func(move |_, cr, width, height| {
                let width = f64::from(width);
                let height = f64::from(height);
                if width <= 0.0 || height <= 0.0 {
                    return;
                }
                let radius = height / 2.0;
                rounded_rect(cr, 0.0, 0.0, width, height, radius);
                let color = track.get();
                cr.set_source_rgba(color.r, color.g, color.b, color.a);
                let _ = cr.fill();
                let fraction = fraction.get().clamp(0.0, 1.0);
                if fraction > 0.0 {
                    let fill_width = (width * fraction).max(height.min(width));
                    let color = accent.get();
                    rounded_rect(cr, 0.0, 0.0, fill_width, height, radius);
                    cr.set_source_rgba(color.r, color.g, color.b, color.a);
                    let _ = cr.fill();
                }
            });
        }
        let progress_text = gtk::Label::new(None);
        progress_text.add_css_class("percent");
        progress_text.set_valign(gtk::Align::Center);
        progress_text.set_single_line_mode(true);
        tighten(&progress_text);
        let progress_row = gtk::Box::new(gtk::Orientation::Horizontal, 0);
        progress_row.append(&progress_area);
        progress_row.append(&progress_text);
        band.append(&progress_row);

        let details = gtk::Box::new(gtk::Orientation::Vertical, 0);
        let grid = gtk::Grid::new();
        grid.set_hexpand(true);
        let command_label = detail_label("COMMAND");
        let command_value = detail_value();
        let path_label = detail_label("PATH");
        let path_value = detail_value();
        let branch_label = detail_label("BRANCH");
        let branch_value = detail_value();
        let started_label = detail_label("STARTED");
        let started_value = detail_value();
        for (row, (label, value)) in [
            (&command_label, &command_value),
            (&path_label, &path_value),
            (&branch_label, &branch_value),
            (&started_label, &started_value),
        ]
        .into_iter()
        .enumerate()
        {
            grid.attach(label, 0, row as i32, 1, 1);
            grid.attach(value, 1, row as i32, 1, 1);
        }
        details.append(&grid);

        let output = gtk::Box::new(gtk::Orientation::Vertical, 0);
        output.add_css_class("output");
        output.set_hexpand(true);
        let mut output_lines = Vec::new();
        for _ in 0..3 {
            let line = gtk::Label::new(None);
            line.add_css_class("output-line");
            line.set_xalign(0.0);
            line.set_hexpand(true);
            line.set_single_line_mode(true);
            line.set_ellipsize(pango::EllipsizeMode::Middle);
            no_hyphens(&line);
            output.append(&line);
            output_lines.push(line);
        }
        output.set_visible(false);
        details.append(&output);

        let details_clamp = WidthClamp::new();
        details_clamp.set_child(&details);
        band.append(&details_clamp);

        root.append(&band);

        Self {
            root,
            overlay,
            name,
            name_clamp,
            details_clamp,
            subtitle,
            subtitle_clamp,
            ghost_area,
            ghost_mark,
            ghost_size,
            ghost_ink,
            main_row,
            status_text,
            timer,
            progress_row,
            progress_area,
            progress_text,
            progress_fraction,
            accent_cell,
            track_color,
            band,
            details,
            grid,
            command_label,
            command_value,
            path_label,
            path_value,
            branch_label,
            branch_value,
            started_label,
            started_value,
            output,
            output_lines,
        }
    }

    pub fn root(&self) -> &gtk::Box {
        &self.root
    }

    pub fn update(
        &self,
        context: &pango::Context,
        content: &JobContent,
        theme: &Theme,
        metrics: Metrics,
        hovered: bool,
        detail_fade: f64,
    ) {
        self.name.set_text(&content.name);
        let subtitle = content.subtitle.as_deref().unwrap_or("");
        let subtitle_text = fit_middle(
            context,
            subtitle,
            theme.headline_width,
            theme.subtitle_lines,
            theme.subtitle_size,
            MONO,
            pango::Weight::Ultrabold,
        );
        self.subtitle.set_text(&subtitle_text);
        self.subtitle.set_lines(theme.subtitle_lines as i32);
        self.subtitle.set_visible(!subtitle.is_empty());
        self.subtitle_clamp
            .set_max_width(theme.headline_width as i32);
        self.subtitle_clamp.set_visible(!subtitle.is_empty());
        self.name.set_lines(2);
        self.name_clamp.set_max_width(theme.headline_width as i32);
        self.details_clamp.set_max_width(theme.detail_width as i32);

        self.ghost_mark.set(content.mark);
        self.ghost_size.set(metrics.symbol());
        self.ghost_area.queue_draw();
        self.accent_cell.set(theme.accent);
        self.ghost_ink.set(theme.palette.symbol);
        self.track_color.set(theme.palette.progress_track);

        self.status_text.set_text(&content.status);
        self.timer.set_text(&content.right);
        self.timer.set_visible(!content.right.is_empty());

        let gap = metrics.gap();
        self.grid.set_column_spacing((gap * 2.0).round() as u32);
        self.grid.set_row_spacing((gap * 1.4).round() as u32);
        // A short slot with tall details must clip the band at the bottom, not
        // give the accent block a negative height (GTK warns and the headline
        // disappears).
        self.overlay
            .set_size_request(-1, theme.header_height.round() as i32);
        self.main_row.set_spacing((gap * 2.0).round() as i32);
        self.progress_row.set_spacing((gap * 2.0).round() as i32);
        self.progress_row.set_margin_top((gap * 1.4).round() as i32);
        self.progress_area
            .set_height_request(metrics.progress_height().round().max(3.0) as i32);
        self.details.set_margin_top((gap * 2.0).round() as i32);
        self.output.set_margin_top((gap * 1.6).round() as i32);

        let label_size = theme.label_size;
        let mut label_width = 0.0_f64;
        for text in ["COMMAND", "PATH", "BRANCH", "STARTED"] {
            label_width = label_width.max(measure_width(
                context,
                text,
                label_size,
                SANS,
                pango::Weight::Ultrabold,
            ));
        }
        let label_width = (label_width * 1.1).ceil().max(1.0) as i32 + (gap * 2.0).round() as i32;
        for label in [
            &self.command_label,
            &self.path_label,
            &self.branch_label,
            &self.started_label,
        ] {
            label.set_size_request(label_width, -1);
        }
        let value_width = (theme.detail_width - f64::from(label_width) - gap * 2.0).max(24.0);
        let value = |text: &str| {
            fit_middle(
                context,
                text,
                value_width,
                3,
                theme.detail_size,
                MONO,
                pango::Weight::Semibold,
            )
        };
        self.command_value
            .set_text(&value(&content.details.command));
        self.path_value.set_text(&value(&content.details.path));
        self.branch_value.set_text(&value(&content.details.branch));
        self.started_value
            .set_text(&value(&content.details.started));

        set_row_visible(
            &self.command_label,
            &self.command_value,
            !content.details.command.is_empty(),
        );
        set_row_visible(
            &self.path_label,
            &self.path_value,
            !content.details.path.is_empty(),
        );
        set_row_visible(
            &self.branch_label,
            &self.branch_value,
            !content.details.branch.is_empty(),
        );
        set_row_visible(
            &self.started_label,
            &self.started_value,
            !content.details.started.is_empty(),
        );

        let lines = recent_output(&content.output);
        for (index, label) in self.output_lines.iter().enumerate() {
            match lines.get(index) {
                Some(line) => {
                    label.set_text(line);
                    label.set_visible(true);
                }
                None => {
                    label.set_text("");
                    label.set_visible(false);
                }
            }
        }
        self.output.set_visible(!lines.is_empty());

        let has_details = !content.details.command.is_empty()
            || !content.details.path.is_empty()
            || !content.details.branch.is_empty()
            || !content.details.started.is_empty()
            || !lines.is_empty();
        let fade = detail_fade.clamp(0.0, 1.0);
        self.details_clamp
            .set_visible(has_details && (hovered || fade > 0.001));
        self.details_clamp.set_opacity(fade);

        match &content.progress {
            Some(progress) => {
                self.progress_row.set_visible(true);
                self.progress_fraction
                    .set(progress.fraction.clamp(0.0, 1.0));
                self.progress_text.set_text(&progress.text);
                self.progress_area.queue_draw();
            }
            None => {
                self.progress_row.set_visible(false);
            }
        }
    }

    /// Natural height of the band at `width`, optionally including the
    /// details. Used to size the hover expansion to its actual content. The
    /// details visibility the fade is driving is restored afterwards.
    pub fn band_height(&self, width: i32, details_visible: bool) -> i32 {
        let visible = self.details_clamp.is_visible();
        self.details_clamp.set_visible(details_visible);
        let (_, natural, _, _) = self.band.measure(gtk::Orientation::Vertical, width);
        self.details_clamp.set_visible(visible);
        natural
    }

    /// Update the parts that change every poll without re-fitting the card.
    pub fn set_dynamic(&self, right: &str, progress: &Option<Progress>) {
        if self.timer.text() != right {
            self.timer.set_text(right);
        }
        match progress {
            Some(progress) => {
                self.progress_row.set_visible(true);
                if self.progress_text.text() != progress.text {
                    self.progress_text.set_text(&progress.text);
                }
                let fraction = progress.fraction.clamp(0.0, 1.0);
                if (self.progress_fraction.get() - fraction).abs() > f64::EPSILON {
                    self.progress_fraction.set(fraction);
                    self.progress_area.queue_draw();
                }
            }
            None => self.progress_row.set_visible(false),
        }
    }

    /// The fade ticker drives the opacity directly so it does not force a full
    /// relayout on every 16 ms frame.
    pub fn set_detail_opacity(&self, opacity: f64) {
        self.details_clamp.set_opacity(opacity.clamp(0.0, 1.0));
    }
}

fn detail_label(text: &str) -> gtk::Label {
    let label = gtk::Label::new(Some(text));
    label.add_css_class("detail-label");
    label.set_xalign(0.0);
    label.set_valign(gtk::Align::Start);
    label.set_single_line_mode(true);
    tighten(&label);
    label
}

fn detail_value() -> gtk::Label {
    let label = gtk::Label::new(None);
    label.add_css_class("detail-value");
    label.set_xalign(0.0);
    label.set_yalign(0.0);
    label.set_hexpand(true);
    label.set_valign(gtk::Align::Start);
    label.set_wrap(true);
    label.set_wrap_mode(pango::WrapMode::WordChar);
    label.set_lines(3);
    tighten(&label);
    label
}

fn set_row_visible(label: &gtk::Label, value: &gtk::Label, visible: bool) {
    label.set_visible(visible);
    value.set_visible(visible);
}

fn recent_output(lines: &[String]) -> Vec<&str> {
    let mut recent: Vec<&str> = lines
        .iter()
        .rev()
        .take(3)
        .map(|line| line.trim_end())
        .filter(|line| !line.is_empty())
        .collect();
    recent.reverse();
    recent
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
