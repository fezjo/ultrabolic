//! Approved shell card: the shell owns the accent, a faint vector shell symbol
//! sits behind the text, the big line is the repo/directory path stack and the
//! thin dark band carries the full branch (or `local`) with a tinted dot.

use std::cell::Cell;
use std::f64::consts::PI;
use std::rc::Rc;

use gtk::prelude::*;
use gtk::{cairo, pango};
use gtk4 as gtk;
use widget_core::{ShellKind, ShellView};
use widget_design::{shell_symbol, Color, Metrics, ShellSymbol};
use widget_gtk::clamp::WidthClamp;
use widget_gtk::fit::{fit_middle, tighten, MONO, SANS};

use crate::style::Theme;

pub struct ShellCard {
    root: gtk::Box,
    content: gtk::Box,
    name: gtk::Label,
    name_clamp: WidthClamp,
    path: gtk::Label,
    path_clamp: WidthClamp,
    symbol_area: gtk::DrawingArea,
    symbol_kind: Rc<Cell<ShellKind>>,
    symbol_accent: Rc<Cell<Color>>,
    symbol_ink: Rc<Cell<Color>>,
    band: gtk::Box,
    branch_dot: gtk::Label,
    branch: gtk::Label,
    branch_clamp: WidthClamp,
    hint: gtk::Label,
}

impl ShellCard {
    pub fn new() -> Self {
        let root = gtk::Box::new(gtk::Orientation::Vertical, 0);
        root.add_css_class("card");

        let symbol_kind = Rc::new(Cell::new(ShellKind::Other));
        let symbol_accent = Rc::new(Cell::new(Color::rgb(148, 163, 184)));
        let symbol_ink = Rc::new(Cell::new(Color::rgb(0, 0, 0)));
        let symbol_area = gtk::DrawingArea::new();
        symbol_area.set_hexpand(true);
        symbol_area.set_vexpand(true);
        {
            let kind = Rc::clone(&symbol_kind);
            let accent = Rc::clone(&symbol_accent);
            let ink = Rc::clone(&symbol_ink);
            symbol_area.set_draw_func(move |area, cr, width, height| {
                draw_symbol(area, cr, width, height, kind.get(), accent.get(), ink.get());
            });
        }

        let name = gtk::Label::new(None);
        name.add_css_class("shell-name");
        name.set_xalign(0.0);
        name.set_yalign(0.0);
        name.set_hexpand(true);
        name.set_valign(gtk::Align::Start);
        name.set_wrap(true);
        name.set_wrap_mode(pango::WrapMode::Char);
        name.set_justify(gtk::Justification::Left);
        name.set_lines(2);
        name.set_ellipsize(pango::EllipsizeMode::Middle);
        tighten(&name);

        let path = gtk::Label::new(None);
        path.add_css_class("shell-path");
        path.set_xalign(0.0);
        path.set_yalign(0.0);
        path.set_hexpand(true);
        path.set_valign(gtk::Align::Start);
        path.set_wrap(true);
        path.set_wrap_mode(pango::WrapMode::Char);
        path.set_justify(gtk::Justification::Left);
        path.set_lines(2);
        path.set_ellipsize(pango::EllipsizeMode::Middle);
        tighten(&path);

        let name_clamp = WidthClamp::new();
        name_clamp.set_child(&name);
        let path_clamp = WidthClamp::new();
        path_clamp.set_child(&path);

        let content = gtk::Box::new(gtk::Orientation::Vertical, 0);
        content.add_css_class("accent-area");
        content.set_hexpand(true);
        content.set_vexpand(true);
        content.append(&name_clamp);
        content.append(&path_clamp);

        let overlay = gtk::Overlay::new();
        overlay.set_hexpand(true);
        overlay.set_vexpand(true);
        overlay.set_child(Some(&symbol_area));
        overlay.add_overlay(&content);
        // The text is painted above the symbol but the window, not the text's
        // natural width, decides the card size.
        overlay.set_measure_overlay(&content, false);
        root.append(&overlay);

        let band = gtk::Box::new(gtk::Orientation::Horizontal, 0);
        band.add_css_class("shell-band");
        let branch_dot = gtk::Label::new(Some("●"));
        branch_dot.add_css_class("branch-dot");
        branch_dot.set_valign(gtk::Align::Center);
        let branch = gtk::Label::new(None);
        branch.add_css_class("branch");
        branch.set_xalign(0.0);
        branch.set_hexpand(true);
        branch.set_valign(gtk::Align::Center);
        branch.set_lines(1);
        branch.set_single_line_mode(true);
        branch.set_ellipsize(pango::EllipsizeMode::Middle);
        tighten(&branch);
        let branch_clamp = WidthClamp::new();
        branch_clamp.set_hexpand(true);
        branch_clamp.set_child(&branch);
        let hint = gtk::Label::new(Some("local"));
        hint.add_css_class("shell-hint");
        hint.set_xalign(0.0);
        hint.set_hexpand(true);
        hint.set_valign(gtk::Align::Center);
        tighten(&hint);
        band.append(&branch_dot);
        band.append(&branch_clamp);
        band.append(&hint);
        root.append(&band);

        Self {
            root,
            content,
            name,
            name_clamp,
            path,
            path_clamp,
            symbol_area,
            symbol_kind,
            symbol_accent,
            symbol_ink,
            band,
            branch_dot,
            branch,
            branch_clamp,
            hint,
        }
    }

    pub fn root(&self) -> &gtk::Box {
        &self.root
    }

    pub fn update(&self, shell: &ShellView, theme: &Theme, metrics: Metrics, _hovered: bool) {
        let text_width = (metrics.width - metrics.pad() * 2.0).max(24.0);
        let context = self.name.pango_context();
        let name_text = fit_middle(
            &context,
            &shell.big_path,
            text_width,
            theme.shell_name_lines,
            theme.shell_name_size,
            SANS,
            pango::Weight::Ultraheavy,
        );
        let path_text = fit_middle(
            &context,
            &shell.path_full,
            text_width,
            theme.shell_path_lines,
            theme.shell_path_size,
            MONO,
            pango::Weight::Ultrabold,
        );
        self.name.set_text(&name_text);
        self.path.set_text(&path_text);
        self.path.set_visible(!shell.path_full.is_empty());

        self.name.set_lines(theme.shell_name_lines as i32);
        self.path.set_lines(theme.shell_path_lines as i32);

        self.name_clamp.set_max_width(text_width as i32);
        self.path_clamp.set_max_width(text_width as i32);
        if shell.path_first {
            self.content
                .reorder_child_after(&self.name_clamp, Some(&self.path_clamp));
        } else {
            self.content
                .reorder_child_after(&self.path_clamp, Some(&self.name_clamp));
        }
        self.content
            .set_spacing((metrics.gap() * 1.5).round() as i32);

        self.symbol_kind.set(shell.shell);
        self.symbol_accent.set(theme.accent);
        self.symbol_ink.set(theme.palette.symbol);
        self.symbol_area.queue_draw();

        let has_branch = !shell.branch.is_empty();
        let branch_text = fit_middle(
            &context,
            &shell.branch,
            text_width,
            1,
            theme.branch_size,
            MONO,
            pango::Weight::Ultrabold,
        );
        self.branch.set_text(&branch_text);
        self.branch_clamp.set_max_width(text_width as i32);
        self.branch_dot.set_visible(has_branch);
        self.branch_clamp.set_visible(has_branch);
        self.hint.set_visible(!has_branch);
        self.band.set_spacing((metrics.gap() * 2.0).round() as i32);
    }
}

fn draw_symbol(
    area: &gtk::DrawingArea,
    cr: &cairo::Context,
    width: i32,
    height: i32,
    kind: ShellKind,
    accent: Color,
    ink: Color,
) {
    let width = f64::from(width);
    let height = f64::from(height);
    if width <= 0.0 || height <= 0.0 {
        return;
    }

    let symbol = shell_symbol(kind);
    let view_height = match symbol {
        ShellSymbol::Fish => 80.0,
        ShellSymbol::Terminal(_) => 90.0,
    };
    let box_width = width * 0.54;
    let box_height = height * 0.62;
    let scale = (box_width / 120.0).min(box_height / view_height).max(0.01);
    let margin = (width * 0.018).max(2.0);
    let x = width - margin - 120.0 * scale;
    let y = (height * 0.015).max(0.0);

    match symbol {
        ShellSymbol::Fish => draw_fish(cr, x, y, scale, accent, ink),
        ShellSymbol::Terminal(prompt) => draw_terminal(area, cr, x, y, scale, prompt, ink),
    }
}

fn draw_fish(cr: &cairo::Context, x: f64, y: f64, scale: f64, accent: Color, ink: Color) {
    let _ = cr.save();
    cr.translate(x, y);
    cr.scale(scale, scale);
    cr.set_source_rgba(ink.r, ink.g, ink.b, ink.a);
    cr.move_to(8.0, 40.0);
    cr.curve_to(28.0, 10.0, 74.0, 10.0, 96.0, 32.0);
    cr.line_to(114.0, 16.0);
    cr.line_to(106.0, 40.0);
    cr.line_to(114.0, 64.0);
    cr.line_to(96.0, 48.0);
    cr.curve_to(74.0, 70.0, 28.0, 70.0, 8.0, 40.0);
    cr.close_path();
    let _ = cr.fill();

    // Cut the eye out of the silhouette so the accent shows through.
    cr.set_source_rgba(accent.r, accent.g, accent.b, accent.a);
    cr.arc(34.0, 34.0, 4.5, 0.0, 2.0 * PI);
    let _ = cr.fill();
    let _ = cr.restore();
}

fn draw_terminal(
    area: &gtk::DrawingArea,
    cr: &cairo::Context,
    x: f64,
    y: f64,
    scale: f64,
    prompt: char,
    ink: Color,
) {
    let _ = cr.save();
    cr.translate(x, y);
    cr.scale(scale, scale);
    cr.set_source_rgba(ink.r, ink.g, ink.b, ink.a);
    cr.set_line_width(6.0);
    cr.set_line_cap(cairo::LineCap::Round);
    cr.set_line_join(cairo::LineJoin::Round);

    rounded_rect(cr, 11.0, 13.0, 98.0, 64.0, 12.0);
    let _ = cr.stroke();

    cr.move_to(28.0, 34.0);
    cr.line_to(45.0, 45.0);
    cr.line_to(28.0, 56.0);
    let _ = cr.stroke();
    let _ = cr.restore();

    let context = area.pango_context();
    let mut description = pango::FontDescription::new();
    description.set_family("monospace");
    description.set_weight(pango::Weight::Bold);
    description.set_absolute_size(34.0 * scale * f64::from(pango::SCALE));
    let layout = pango::Layout::new(&context);
    layout.set_font_description(Some(&description));
    layout.set_text(&prompt.to_string());
    let (_, text_height) = layout.pixel_size();
    let text_x = x + 58.0 * scale;
    let text_y = y + 60.0 * scale - f64::from(text_height) * 0.78;
    cr.set_source_rgba(ink.r, ink.g, ink.b, ink.a);
    cr.move_to(text_x, text_y);
    pangocairo::functions::show_layout(cr, &layout);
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
