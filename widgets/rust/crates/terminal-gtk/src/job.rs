//! Approved job card: accent surface, big process name, dark band with status,
//! elapsed timer and progress. Hovering reveals the command, path, branch,
//! started time and recent output without changing the band hierarchy.

use std::cell::Cell;
use std::f64::consts::PI;
use std::rc::Rc;

use gtk::prelude::*;
use gtk::{cairo, pango};
use gtk4 as gtk;
use widget_core::{Details, Progress};
use widget_design::{Color, JobMark, Metrics, NERD_FONT};

use crate::clamp::WidthClamp;
use crate::fit::{measure_width, no_hyphens, tighten, SANS};
use crate::style::Theme;

/// The text and state a job-like card draws. Running jobs and editor cards
/// share the layout; only the headline, right-hand value and progress differ.
pub struct JobContent {
    pub name: String,
    /// A small line above the headline: the directory for an editor.
    pub subtitle: Option<String>,
    pub mark: JobMark,
    pub status: String,
    /// Elapsed time for a job, file directory for an editor.
    pub right: String,
    pub details: Details,
    pub output: Vec<String>,
    pub progress: Option<Progress>,
}

pub struct JobCard {
    root: gtk::Box,
    name: gtk::Label,
    name_clamp: WidthClamp,
    details_clamp: WidthClamp,
    subtitle: gtk::Label,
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
    /// True when BRANCH and STARTED share the last grid row. With no branch,
    /// STARTED moves to the first columns so it stays left-aligned.
    branch_row: Cell<bool>,
    output: gtk::Label,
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
        subtitle.set_wrap_mode(pango::WrapMode::Char);
        subtitle.set_justify(gtk::Justification::Left);
        subtitle.set_lines(1);
        subtitle.set_ellipsize(pango::EllipsizeMode::End);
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
        name.set_wrap_mode(pango::WrapMode::Char);
        name.set_justify(gtk::Justification::Left);
        name.set_lines(2);
        name.set_ellipsize(pango::EllipsizeMode::End);
        tighten(&name);

        let name_clamp = WidthClamp::new();
        name_clamp.set_orientation(gtk::Orientation::Vertical);
        name_clamp.set_vexpand(true);
        gtk::prelude::BoxExt::append(&name_clamp, &name);

        let accent_area = gtk::Box::new(gtk::Orientation::Vertical, 0);
        accent_area.add_css_class("accent-area");
        accent_area.set_hexpand(true);
        accent_area.set_vexpand(true);
        accent_area.append(&subtitle);
        accent_area.append(&name_clamp);

        let overlay = gtk::Overlay::new();
        overlay.set_hexpand(true);
        overlay.set_vexpand(true);
        overlay.set_child(Some(&ghost_area));
        overlay.add_overlay(&accent_area);
        // The accent content is painted above the ghost symbol but must not
        // drive the toplevel's natural width/height: the window supplies the
        // slot size and the name/path are fitted to it.
        overlay.set_measure_overlay(&accent_area, false);
        root.append(&overlay);

        let band = gtk::Box::new(gtk::Orientation::Vertical, 0);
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
        // A tiny minimum lets the compositor shrink the slot; the font fit
        // above then keeps the timer readable at the new width.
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
        let command_label = detail_label("COMMAND");
        let command_value = detail_value();
        let path_label = detail_label("PATH");
        let path_value = detail_value();
        let branch_label = detail_label("BRANCH");
        let branch_value = detail_value();
        let started_label = detail_label("STARTED");
        let started_value = detail_value();
        grid.attach(&command_label, 0, 0, 1, 1);
        grid.attach(&command_value, 1, 0, 3, 1);
        grid.attach(&path_label, 0, 1, 1, 1);
        grid.attach(&path_value, 1, 1, 3, 1);
        grid.attach(&branch_label, 0, 2, 1, 1);
        grid.attach(&branch_value, 1, 2, 1, 1);
        grid.attach(&started_label, 2, 2, 1, 1);
        grid.attach(&started_value, 3, 2, 1, 1);
        details.append(&grid);

        let output = gtk::Label::new(None);
        output.add_css_class("output");
        output.set_xalign(0.0);
        output.set_hexpand(true);
        output.set_wrap(true);
        output.set_wrap_mode(pango::WrapMode::Char);
        no_hyphens(&output);
        details.append(&output);
        let details_clamp = WidthClamp::new();
        details_clamp.set_orientation(gtk::Orientation::Vertical);
        gtk::prelude::BoxExt::append(&details_clamp, &details);
        band.append(&details_clamp);

        root.append(&band);

        Self {
            root,
            name,
            name_clamp,
            details_clamp,
            subtitle,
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
            branch_row: Cell::new(true),
            output,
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
        self.subtitle.set_text(subtitle);
        self.subtitle.set_lines(theme.subtitle_lines as i32);
        self.subtitle.set_visible(!subtitle.is_empty());
        let text_width = (metrics.width - metrics.pad() * 2.0).max(24.0);
        self.name_clamp.set_max_width(text_width as i32);
        self.details_clamp.set_max_width(text_width as i32);
        // Keep the two-line allowance; the fit already chose a size that
        // needs at most two lines.
        self.name.set_lines(2);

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
        self.main_row.set_spacing((gap * 2.0).round() as i32);
        self.progress_row.set_spacing((gap * 2.0).round() as i32);
        self.progress_row.set_margin_top((gap * 1.4).round() as i32);
        self.progress_area
            .set_height_request(metrics.progress_height().round().max(3.0) as i32);
        self.grid
            .set_column_spacing((gap * 2.0).round().max(0.0) as u32);
        self.grid
            .set_row_spacing((gap * 1.6).round().max(0.0) as u32);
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
        let label_width = (label_width * 1.25).ceil() as i32;
        for label in [
            &self.command_label,
            &self.path_label,
            &self.branch_label,
            &self.started_label,
        ] {
            label.set_size_request(label_width, -1);
        }

        self.command_value.set_text(&content.details.command);
        self.path_value.set_text(&content.details.path);
        self.branch_value.set_text(&content.details.branch);
        self.started_value.set_text(&content.details.started);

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
        let has_branch = !content.details.branch.is_empty();
        if has_branch != self.branch_row.get() {
            self.relayout_branch_row(has_branch);
        }
        set_row_visible(&self.branch_label, &self.branch_value, has_branch);
        set_row_visible(
            &self.started_label,
            &self.started_value,
            !content.details.started.is_empty(),
        );

        let output_text = recent_output(&content.output);
        self.output.set_text(&output_text);
        self.output.set_visible(!output_text.is_empty());

        let has_details = !content.details.command.is_empty()
            || !content.details.path.is_empty()
            || !content.details.branch.is_empty()
            || !content.details.started.is_empty()
            || !output_text.is_empty();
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

    /// BRANCH and STARTED share one row. Without a branch, STARTED takes the
    /// leading columns so it aligns under COMMAND and PATH instead of reading
    /// as a centred cell in the middle of the grid.
    fn relayout_branch_row(&self, has_branch: bool) {
        for widget in [
            &self.branch_label,
            &self.branch_value,
            &self.started_label,
            &self.started_value,
        ] {
            self.grid.remove(widget);
        }
        if has_branch {
            self.grid.attach(&self.branch_label, 0, 2, 1, 1);
            self.grid.attach(&self.branch_value, 1, 2, 1, 1);
            self.grid.attach(&self.started_label, 2, 2, 1, 1);
            self.grid.attach(&self.started_value, 3, 2, 1, 1);
        } else {
            self.grid.attach(&self.started_label, 0, 2, 1, 1);
            self.grid.attach(&self.started_value, 1, 2, 3, 1);
        }
        self.branch_row.set(has_branch);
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
    label.set_wrap_mode(pango::WrapMode::Char);
    tighten(&label);
    label
}

fn set_row_visible(label: &gtk::Label, value: &gtk::Label, visible: bool) {
    label.set_visible(visible);
    value.set_visible(visible);
}

fn recent_output(lines: &[String]) -> String {
    let mut recent: Vec<&str> = lines
        .iter()
        .rev()
        .take(3)
        .map(|line| line.trim_end())
        .filter(|line| !line.is_empty())
        .collect();
    recent.reverse();
    recent.join("\n")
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
