#![allow(clippy::too_many_arguments)]

//! Cairo + Pango painting for the terminal card.
//!
//! Everything is drawn into one `Gtk::DrawingArea`. All sizes come from
//! `widget_design::Metrics`, which derives them from the allocated logical size,
//! so the card is resolution and resize independent.

use gtk4::cairo;
use gtk4::pango;
use pangocairo::functions::{create_layout, show_layout};
use widget_core::{format_duration, JobView, ShellView, ViewModel};
use widget_design::{
    accent, branch_color_for, job_mark, palette, program_mark, shell_symbol, Color, JobMark,
    Metrics, Palette, ShellSymbol, Theme, NERD_FONT,
};

use std::f64::consts::{FRAC_PI_2, PI, TAU};

pub fn title(view: &ViewModel) -> String {
    match view {
        ViewModel::Job(job) => {
            let name = if job.process.is_empty() {
                "job"
            } else {
                &job.process
            };
            format!("Ultrabolic · {name}")
        }
        ViewModel::Editor(editor) => {
            format!("Ultrabolic · {} · {}", editor.file, editor.editor.label())
        }
        ViewModel::Shell(shell) => {
            let name = if shell.big.is_empty() {
                &shell.path_full
            } else {
                &shell.big
            };
            format!("Ultrabolic · {name}")
        }
        ViewModel::Placeholder(_) => "Ultrabolic · terminal".to_string(),
    }
}

pub fn draw(
    cr: &cairo::Context,
    width: f64,
    height: f64,
    view: &ViewModel,
    expanded: bool,
    theme: Theme,
    glyphs: bool,
) {
    if width < 2.0 || height < 2.0 {
        return;
    }

    let metrics = Metrics::for_size(width, height);
    let accent = accent(view);
    let palette = palette(theme);

    // Clear to transparent so the rounded corners are not backed by the GTK
    // theme colour on Wayland.
    cr.set_operator(cairo::Operator::Source);
    cr.set_source_rgba(0.0, 0.0, 0.0, 0.0);
    let _ = cr.paint();
    cr.set_operator(cairo::Operator::Over);

    match view {
        ViewModel::Job(job) => draw_job(
            cr, width, height, job, accent, &metrics, expanded, theme, &palette, glyphs,
        ),
        ViewModel::Editor(editor) => draw_editor(
            cr, width, height, editor, accent, &metrics, theme, &palette, glyphs,
        ),
        ViewModel::Shell(shell) => {
            draw_shell(cr, width, height, shell, accent, &metrics, theme, &palette)
        }
        ViewModel::Placeholder(placeholder) => {
            draw_placeholder(cr, width, height, &placeholder.message, &metrics, &palette);
        }
    }
}

// ---------------------------------------------------------------------------
// Job card
// ---------------------------------------------------------------------------

/// The laid-out pieces of the dark band, measured once and reused for drawing.
struct JobText {
    status: pango::Layout,
    timer: pango::Layout,
    percent: Option<pango::Layout>,
    label_command: pango::Layout,
    label_path: pango::Layout,
    label_branch: pango::Layout,
    label_started: pango::Layout,
    command: pango::Layout,
    path: pango::Layout,
    branch: pango::Layout,
    started: pango::Layout,
    output: Option<pango::Layout>,
    value_x: f64,
    dot_r: f64,
    band_h: f64,
    main_h: f64,
    progress_h: f64,
    branch_same_line: bool,
}

fn draw_job(
    cr: &cairo::Context,
    width: f64,
    height: f64,
    job: &JobView,
    accent: Color,
    m: &Metrics,
    expanded: bool,
    _theme: Theme,
    palette: &Palette,
    glyphs: bool,
) {
    let band_ink = palette.band_text(accent);
    let pad = m.pad();
    let content_w = (width - pad * 2.0).max(12.0);
    let gap = (m.gap() * 1.6).max(2.0);

    rounded_rect(cr, 0.0, 0.0, width, height, m.radius());
    set_color(cr, accent);
    let _ = cr.fill();

    let _ = cr.save();
    rounded_rect(cr, 0.0, 0.0, width, height, m.radius());
    cr.clip();

    // The expanded card must not make the process name smaller than the
    // compact card. Recover the compact metrics from the known growth ratio so
    // a narrow portrait card still keeps its hierarchy.
    let compact = Metrics::for_size(width / 1.34, height / 1.90);
    let process_floor = if expanded { compact.process() } else { 0.0 };

    // Wrapped text does not scale linearly, so search for the largest scale
    // that fits instead of guessing multiplicatively.
    let evaluate = |candidate: f64| {
        let text = build_job_text(cr, job, m, candidate, content_w, expanded);
        let probe_size = (m.process() * candidate).max(process_floor).max(12.0);
        let probe = make_text(
            cr,
            "Ag",
            probe_size,
            pango::Weight::Bold,
            false,
            None,
            Some(1),
            -0.04,
        );
        let process_h = measure(&probe).1;
        let available = (height - pad - gap - process_h).max(height * 0.18);
        (text, available)
    };

    let (full, full_available) = evaluate(1.0);
    let (text, scale) = if full.band_h <= full_available {
        (full, 1.0)
    } else {
        // Band height scales almost linearly with this factor. Start from the
        // ratio instead of bisecting the whole 0.30..1.0 range; each probe
        // rebuilds every text layout in the card.
        let estimate = (full_available / full.band_h.max(1.0)).clamp(0.30, 1.0);
        let (probe, probe_available) = evaluate(estimate);
        let mut best;
        let mut low;
        let mut high;
        if probe.band_h <= probe_available {
            best = (probe, estimate);
            low = estimate;
            high = 1.0;
        } else {
            let (fallback, _) = evaluate(0.30);
            best = (fallback, 0.30);
            low = 0.30;
            high = estimate;
        }
        for _ in 0..6 {
            let middle = (low + high) / 2.0;
            let (candidate, available) = evaluate(middle);
            if candidate.band_h <= available {
                best = (candidate, middle);
                low = middle;
            } else {
                high = middle;
            }
        }
        best
    };

    let band_h = text.band_h.min(height * 0.96);
    let band_top = (height - band_h).max(0.0);

    // Faint program mark behind the name: a Nerd Font logo when the process is
    // known, its initial otherwise, and the status glyph when there is no name.
    let mark = job_mark(job, glyphs);
    let glyph_size = (m.symbol() * scale).max(18.0);
    let ghost = make_mark_text(cr, mark, glyph_size);
    let (ghost_w, _ghost_h) = measure(&ghost);
    set_color(cr, palette.symbol);
    // The GTK card draws the mark inside the padded accent area; mirror that
    // origin here so both frontends put the logo at the same place.
    let ghost_top = if mark.uses_nerd_font() {
        pad - glyph_size * 0.04
    } else {
        pad - glyph_size * 0.10
    };
    let ghost_left = width - pad - ghost_w - glyph_size * 0.12;
    draw_text(cr, &ghost, ghost_left, ghost_top);

    // Process name: at most two lines, fitted down until it fits.
    let process_top = pad;
    let process_h = (band_top - pad - gap).max(1.0);
    let process_start = (m.process() * scale).max(process_floor).max(12.0);
    let (single, single_size) = fit_text(
        cr,
        &job.process,
        process_start,
        10.0,
        pango::Weight::Bold,
        false,
        content_w,
        process_h,
        1,
        -0.04,
    );
    // Prefer one line unless it would cost a lot of size. This avoids ugly
    // mid-word breaks like "carg-" / "o" on narrow cards.
    let process = if single_size >= process_start * 0.62 {
        single
    } else {
        fit_text(
            cr,
            &job.process,
            process_start,
            10.0,
            pango::Weight::Bold,
            false,
            content_w,
            process_h,
            2,
            -0.04,
        )
        .0
    };
    set_color(cr, palette.surface_text);
    draw_text(cr, &process, pad, process_top);

    // Dark band.
    set_color(cr, palette.band_bg);
    cr.rectangle(0.0, band_top, width, band_h);
    let _ = cr.fill();

    let band_pad = (m.band_pad() * scale).max(3.0);
    let row_center = band_top + band_pad + text.main_h / 2.0;

    // Status dot, status text, elapsed timer on the right.
    set_color(cr, accent);
    cr.arc(pad + text.dot_r, row_center, text.dot_r, 0.0, TAU);
    let _ = cr.fill();

    let status_x = pad + text.dot_r * 2.0 + gap;
    let status_h = measure(&text.status).1;
    set_color(cr, band_ink);
    draw_text(cr, &text.status, status_x, row_center - status_h / 2.0);

    let (timer_w, timer_h) = measure(&text.timer);
    set_color(cr, band_ink);
    draw_text(
        cr,
        &text.timer,
        width - pad - timer_w,
        row_center - timer_h / 2.0,
    );

    // Progress row.
    let mut y = band_top + band_pad + text.main_h;
    if let Some(percent) = &text.percent {
        y += gap;
        let (percent_w, percent_h) = measure(percent);
        let track_h = (m.progress_height() * scale).max(2.0);
        let center = y + text.progress_h / 2.0;
        let track_w = (content_w - percent_w - gap).max(1.0);
        let track_y = center - track_h / 2.0;

        rounded_rect(cr, pad, track_y, track_w, track_h, track_h / 2.0);
        set_color(cr, palette.progress_track);
        let _ = cr.fill();

        if let Some(progress) = &job.progress {
            let done = track_w * progress.fraction.clamp(0.0, 1.0);
            if done > 0.5 {
                rounded_rect(cr, pad, track_y, done, track_h, track_h / 2.0);
                set_color(cr, accent);
                let _ = cr.fill();
            }
        }

        set_color(cr, band_ink);
        draw_text(
            cr,
            percent,
            width - pad - percent_w,
            center - percent_h / 2.0,
        );
        y += text.progress_h;
    }

    // Detail block, only while expanded.
    if expanded {
        y += gap * 1.8;
        y = draw_detail_row(
            cr,
            &text.label_command,
            &text.command,
            pad,
            text.value_x,
            y,
            band_ink,
            palette,
        );
        y += gap * 1.5;
        y = draw_detail_row(
            cr,
            &text.label_path,
            &text.path,
            pad,
            text.value_x,
            y,
            band_ink,
            palette,
        );
        y += gap * 1.5;

        // Branch and started share one line when the value fits.
        y = draw_branch_row(cr, &text, pad, text.value_x, y, band_ink, gap, palette);

        if let Some(output) = &text.output {
            y += gap;
            let output_pad = (m.unit * 10.0).max(4.0) * scale;
            let (_, output_text_h) = measure(output);
            let box_h = output_text_h + output_pad * 2.0;
            rounded_rect(cr, pad, y, content_w, box_h, (m.unit * 6.0).max(3.0));
            set_color(cr, palette.output_bg);
            let _ = cr.fill();
            set_color(cr, palette.output_text);
            draw_text(cr, output, pad + output_pad, y + output_pad);
        }
    }

    let _ = cr.restore();

    // Hairline edge, like the mockup's inset ring.
    rounded_rect(cr, 0.5, 0.5, width - 1.0, height - 1.0, m.radius());
    set_color(cr, palette.symbol);
    cr.set_line_width(1.0);
    let _ = cr.stroke();
}

fn build_job_text(
    cr: &cairo::Context,
    job: &JobView,
    m: &Metrics,
    scale: f64,
    content_w: f64,
    expanded: bool,
) -> JobText {
    let gap = (m.gap() * 1.6).max(2.0);
    let status_size = (m.status() * scale).max(7.0);
    let timer_size = (m.timer() * scale).max(9.0);
    let percent_size = (m.percentage() * scale).max(7.0);
    let detail_size = (m.detail() * scale).max(9.0);
    let label_size = (m.label() * scale).max(6.0);
    let output_size = (m.output() * scale).max(7.0);

    // The status and timer share one row. On narrow cards the original ratio
    // would push the timer outside the card, so shrink both together until the
    // row fits the available width.
    let mut dot_r = (status_size * 0.34).max(2.0);
    let duration = format_duration(job.elapsed);
    let natural_status = make_text(
        cr,
        &job.status_label(),
        status_size,
        pango::Weight::Bold,
        false,
        None,
        Some(1),
        0.12,
    );
    let natural_timer = make_text(
        cr,
        &duration,
        timer_size,
        pango::Weight::Bold,
        true,
        None,
        Some(1),
        -0.05,
    );
    let reserved = dot_r * 2.0 + gap * 2.0;
    let natural_w = measure(&natural_status).0 + measure(&natural_timer).0;
    let header_scale = if natural_w + reserved > content_w && natural_w > 0.0 {
        ((content_w - reserved).max(24.0) / natural_w).clamp(0.30, 1.0)
    } else {
        1.0
    };
    let status_size = status_size * header_scale;
    let timer_size = timer_size * header_scale;
    dot_r = (status_size * 0.34).max(2.0);

    let timer = make_text(
        cr,
        &duration,
        timer_size,
        pango::Weight::Bold,
        true,
        None,
        Some(1),
        -0.05,
    );
    let timer_w = measure(&timer).0;

    let status_avail = (content_w - dot_r * 2.0 - gap - timer_w).max(dot_r * 4.0);
    let status_unwrapped = make_text(
        cr,
        &job.status_label(),
        status_size,
        pango::Weight::Bold,
        false,
        None,
        Some(1),
        0.12,
    );
    // Only constrain the status when it truly cannot fit; a set width makes
    // Pango ellipsize even when the text is exactly one pixel short.
    let status = if measure(&status_unwrapped).0 <= status_avail {
        status_unwrapped
    } else {
        make_text(
            cr,
            &job.status_label(),
            status_size,
            pango::Weight::Bold,
            false,
            Some(status_avail),
            Some(1),
            0.12,
        )
    };
    let status_h = measure(&status).1;
    let timer_h = measure(&timer).1;
    let main_h = status_h.max(timer_h).max(dot_r * 2.0);

    let percent = job.progress.as_ref().map(|progress| {
        make_text(
            cr,
            &progress.text,
            percent_size,
            pango::Weight::Bold,
            true,
            None,
            Some(1),
            -0.03,
        )
    });
    let progress_h = percent
        .as_ref()
        .map(|layout| measure(layout).1.max(m.progress_height() * scale))
        .unwrap_or(0.0);

    let label_command = make_text(
        cr,
        "COMMAND",
        label_size,
        pango::Weight::Normal,
        false,
        None,
        Some(1),
        0.12,
    );
    let label_path = make_text(
        cr,
        "PATH",
        label_size,
        pango::Weight::Normal,
        false,
        None,
        Some(1),
        0.12,
    );
    let label_branch = make_text(
        cr,
        "BRANCH",
        label_size,
        pango::Weight::Normal,
        false,
        None,
        Some(1),
        0.12,
    );
    let label_started = make_text(
        cr,
        "STARTED",
        label_size,
        pango::Weight::Normal,
        false,
        None,
        Some(1),
        0.12,
    );
    let label_col = [
        measure(&label_command).0,
        measure(&label_path).0,
        measure(&label_branch).0,
        measure(&label_started).0,
    ]
    .into_iter()
    .fold(0.0, f64::max);
    let value_x = label_col + gap;
    let value_w = (content_w - value_x).max(24.0);

    let command_text = or_dash(&job.details.command);
    let path_text = or_dash(&job.details.path);
    let branch_text = or_dash(&job.details.branch);
    let started_text = or_dash(&job.details.started);

    let command = make_text(
        cr,
        command_text,
        detail_size,
        pango::Weight::Bold,
        true,
        Some(value_w),
        Some(3),
        0.0,
    );
    let path = make_text(
        cr,
        path_text,
        detail_size,
        pango::Weight::Bold,
        true,
        Some(value_w),
        Some(3),
        0.0,
    );

    let branch_natural = make_text(
        cr,
        branch_text,
        detail_size,
        pango::Weight::Bold,
        true,
        None,
        Some(1),
        0.0,
    );
    let branch_natural_w = measure(&branch_natural).0;
    let started = make_text(
        cr,
        started_text,
        detail_size,
        pango::Weight::Bold,
        true,
        None,
        Some(1),
        0.0,
    );
    let started_w = measure(&started).0;
    let started_label_w = measure(&label_started).0;
    let branch_same_line =
        value_x + branch_natural_w + gap * 2.0 + started_label_w + gap + started_w <= content_w;
    let branch = if branch_same_line {
        make_text(
            cr,
            branch_text,
            detail_size,
            pango::Weight::Bold,
            true,
            None,
            Some(1),
            0.0,
        )
    } else {
        make_text(
            cr,
            branch_text,
            detail_size,
            pango::Weight::Bold,
            true,
            Some(value_w),
            Some(2),
            0.0,
        )
    };

    let output = if expanded && !job.output.is_empty() {
        let output_pad = (m.unit * 10.0).max(4.0) * scale;
        let lines: Vec<&str> = job
            .output
            .iter()
            .rev()
            .take(3)
            .rev()
            .map(String::as_str)
            .collect();
        Some(make_text(
            cr,
            &lines.join("\n"),
            output_size,
            pango::Weight::Normal,
            true,
            Some((content_w - output_pad * 2.0).max(12.0)),
            Some(6),
            0.0,
        ))
    } else {
        None
    };

    let command_h = measure(&command).1;
    let path_h = measure(&path).1;
    let branch_h = measure(&branch).1;
    let started_h = measure(&started).1;
    let detail_h = if expanded {
        let mut height = command_h + gap * 1.5 + path_h + gap * 1.5 + branch_h;
        if !branch_same_line {
            height += gap * 1.5 + started_h;
        }
        height
    } else {
        0.0
    };

    let output_pad = (m.unit * 10.0).max(4.0) * scale;
    let output_h = output
        .as_ref()
        .map(|layout| measure(layout).1 + output_pad * 2.0)
        .unwrap_or(0.0);

    let band_pad = (m.band_pad() * scale).max(3.0);
    let mut band_h = band_pad * 2.0 + main_h;
    if percent.is_some() {
        band_h += gap + progress_h;
    }
    if expanded {
        band_h += gap * 1.8 + detail_h;
        if output_h > 0.0 {
            band_h += gap + output_h;
        }
    }

    JobText {
        status,
        timer,
        percent,
        label_command,
        label_path,
        label_branch,
        label_started,
        command,
        path,
        branch,
        started,
        output,
        value_x,
        dot_r,
        band_h,
        main_h,
        progress_h,
        branch_same_line,
    }
}

fn draw_detail_row(
    cr: &cairo::Context,
    label: &pango::Layout,
    value: &pango::Layout,
    x: f64,
    value_x: f64,
    y: f64,
    accent: Color,
    palette: &Palette,
) -> f64 {
    let value_h = measure(value).1;
    let baseline = baseline_of(value);
    set_color(cr, palette.band_muted);
    draw_text(cr, label, x, y + baseline - baseline_of(label));
    set_color(cr, accent);
    draw_text(cr, value, x + value_x, y);
    y + value_h
}

fn draw_branch_row(
    cr: &cairo::Context,
    text: &JobText,
    x: f64,
    value_x: f64,
    y: f64,
    accent: Color,
    gap: f64,
    palette: &Palette,
) -> f64 {
    let branch_h = measure(&text.branch).1;
    let baseline = baseline_of(&text.branch);

    set_color(cr, palette.band_muted);
    draw_text(
        cr,
        &text.label_branch,
        x,
        y + baseline - baseline_of(&text.label_branch),
    );

    set_color(cr, accent);
    draw_text(cr, &text.branch, x + value_x, y);

    if text.branch_same_line {
        let branch_w = measure(&text.branch).0;
        let started_label_x = x + value_x + branch_w + gap * 2.0;
        set_color(cr, palette.band_muted);
        draw_text(
            cr,
            &text.label_started,
            started_label_x,
            y + baseline - baseline_of(&text.label_started),
        );
        let started_x = started_label_x + measure(&text.label_started).0 + gap;
        set_color(cr, accent);
        draw_text(
            cr,
            &text.started,
            started_x,
            y + baseline - baseline_of(&text.started),
        );
        y + branch_h
    } else {
        let started_y = y + branch_h + gap * 1.5;
        draw_detail_row(
            cr,
            &text.label_started,
            &text.started,
            x,
            value_x,
            started_y,
            accent,
            palette,
        );
        started_y + measure(&text.started).1
    }
}

// ---------------------------------------------------------------------------
// Shell card
// ---------------------------------------------------------------------------

fn draw_shell(
    cr: &cairo::Context,
    width: f64,
    height: f64,
    shell: &ShellView,
    accent: Color,
    m: &Metrics,
    theme: Theme,
    palette: &Palette,
) {
    draw_shell_card(cr, width, height, shell, accent, m, theme, palette, None);
}

#[allow(clippy::too_many_arguments)]
fn draw_editor(
    cr: &cairo::Context,
    width: f64,
    height: f64,
    editor: &widget_core::EditorView,
    accent: Color,
    m: &Metrics,
    theme: Theme,
    palette: &Palette,
    glyphs: bool,
) {
    // Reuse the shell path stack: the file is the headline, its directory the
    // second line and the branch the footer. The mark is the editor itself.
    let shell = ShellView {
        shell: widget_core::ShellKind::Other,
        big: editor.file.clone(),
        big_path: editor.file.clone(),
        path: editor.directory.clone(),
        path_full: editor.directory.clone(),
        path_first: true,
        branch: editor.branch.clone(),
        has_repo: !editor.branch.is_empty(),
    };
    draw_shell_card(
        cr,
        width,
        height,
        &shell,
        accent,
        m,
        theme,
        palette,
        Some(program_mark(&editor.process, glyphs)),
    );
}

#[allow(clippy::too_many_arguments)]
fn draw_shell_card(
    cr: &cairo::Context,
    width: f64,
    height: f64,
    shell: &ShellView,
    accent: Color,
    m: &Metrics,
    theme: Theme,
    palette: &Palette,
    mark: Option<JobMark>,
) {
    let pad = m.pad();
    let content_w = (width - pad * 2.0).max(12.0);
    let gap = (m.gap() * 1.6).max(2.0);

    rounded_rect(cr, 0.0, 0.0, width, height, m.radius());
    set_color(cr, accent);
    let _ = cr.fill();

    let _ = cr.save();
    rounded_rect(cr, 0.0, 0.0, width, height, m.radius());
    cr.clip();

    // The shell is a large, faint vector symbol, never a badge and never text
    // behind text.
    let symbol_h = (m.symbol() * 0.72).max(width * 0.16).min(height * 0.5);
    let symbol_w = (symbol_h * 1.75).min(width * 0.66);
    let symbol_h = symbol_h.min(symbol_w / 1.75);
    let symbol_x = width - pad * 0.7 - symbol_w;
    if let Some(mark) = mark {
        draw_shell_mark(
            cr,
            palette.symbol,
            mark,
            symbol_x,
            pad * 0.15,
            symbol_w,
            symbol_h,
        );
    } else {
        draw_shell_symbol(
            cr,
            accent,
            palette.symbol,
            shell.shell,
            symbol_x,
            pad * 0.15,
            symbol_w,
            symbol_h,
        );
    }

    // Branch footer in the dark band.
    let branch_size = m.shell_branch().max(9.0);
    let has_branch = !shell.branch.is_empty();
    let branch_text = if has_branch { &shell.branch } else { "local" };
    let branch_ink = if has_branch {
        branch_color_for(theme, &shell.branch)
    } else {
        palette.band_muted
    };
    let dot_r = (branch_size * 0.26).max(2.0);
    let branch_avail = (content_w - dot_r * 2.0 - gap * 2.0).max(16.0);
    let (branch_layout, _) = fit_text(
        cr,
        branch_text,
        branch_size,
        8.0,
        pango::Weight::Bold,
        true,
        branch_avail,
        branch_size * 2.6,
        2,
        0.0,
    );
    let branch_h = measure(&branch_layout).1;
    let band_pad = m.band_pad();
    let band_h = branch_h + band_pad * 2.0;
    let band_top = (height - band_h).max(0.0);

    // Name and full path share the accent surface. Fit both together so the
    // hierarchy survives narrow and portrait cards.
    let content_top = pad;
    let content_bottom = (band_top - gap).max(content_top + 12.0);
    let content_h = (content_bottom - content_top).max(1.0);

    let build_stack = |candidate: f64| {
        let name = fit_prefer_single(
            cr,
            &shell.big_path,
            (m.shell_name() * candidate).max(12.0),
            12.0,
            pango::Weight::Bold,
            false,
            content_w,
            content_h * 0.58,
            -0.04,
        );
        let path = fit_prefer_single(
            cr,
            &shell.path_full,
            (m.shell_path() * candidate).max(9.0),
            9.0,
            pango::Weight::Bold,
            true,
            content_w,
            content_h * 0.36,
            -0.03,
        );
        let required = measure(&name).1 + gap + measure(&path).1;
        (name, path, required)
    };

    let (full_name, full_path, full_h) = build_stack(1.0);
    let (name_layout, path_layout) = if full_h <= content_h {
        (full_name, full_path)
    } else {
        let (fallback_name, fallback_path, _) = build_stack(0.35);
        let mut best = (fallback_name, fallback_path);
        let mut low = 0.35_f64;
        let mut high = 1.0_f64;
        for _ in 0..10 {
            let middle = (low + high) / 2.0;
            let (name, path, required) = build_stack(middle);
            if required <= content_h {
                best = (name, path);
                low = middle;
            } else {
                high = middle;
            }
        }
        best
    };

    let name_h = measure(&name_layout).1;
    let path_h = measure(&path_layout).1;
    let total_h = name_h + gap + path_h;
    let top = content_top + ((content_h - total_h) * 0.35).max(0.0);

    let (name_y, path_y) = if shell.path_first {
        (top + path_h + gap, top)
    } else {
        (top, top + name_h + gap)
    };

    set_color(cr, palette.surface_text);
    draw_text(cr, &name_layout, pad, name_y);
    set_color(cr, palette.surface_muted);
    draw_text(cr, &path_layout, pad, path_y);

    // Thin dark/light band with the full branch.
    set_color(cr, palette.band_bg);
    cr.rectangle(0.0, band_top, width, band_h);
    let _ = cr.fill();

    let center = band_top + band_h / 2.0;
    let mut text_x = pad;
    if has_branch {
        set_color(cr, branch_ink);
        cr.arc(pad + dot_r, center, dot_r, 0.0, TAU);
        let _ = cr.fill();
        text_x += dot_r * 2.0 + gap;
    }
    set_color(cr, branch_ink);
    draw_text(cr, &branch_layout, text_x, center - branch_h / 2.0);

    let _ = cr.restore();

    rounded_rect(cr, 0.5, 0.5, width - 1.0, height - 1.0, m.radius());
    set_color(cr, palette.symbol);
    cr.set_line_width(1.0);
    let _ = cr.stroke();
}

fn draw_shell_mark(
    cr: &cairo::Context,
    ink: Color,
    mark: JobMark,
    x: f64,
    y: f64,
    width: f64,
    height: f64,
) {
    let nerd = mark.uses_nerd_font();
    let size = (height * 0.82).max(10.0);
    let layout = create_layout(cr);
    let mut description = pango::FontDescription::new();
    description.set_family(if nerd { NERD_FONT } else { "Sans" });
    description.set_weight(if nerd {
        pango::Weight::Normal
    } else {
        pango::Weight::Bold
    });
    description.set_absolute_size(size * pango::SCALE as f64);
    layout.set_font_description(Some(&description));
    layout.set_text(&mark.text().to_string());
    let (text_w, text_h) = measure(&layout);
    let left = x + width - text_w.min(width);
    let top = y + (height - text_h).max(0.0) * 0.15;
    set_color(cr, ink);
    draw_text(cr, &layout, left, top);
}

fn draw_shell_symbol(
    cr: &cairo::Context,
    accent: Color,
    ink: Color,
    shell: widget_core::ShellKind,
    x: f64,
    y: f64,
    width: f64,
    height: f64,
) {
    match shell_symbol(shell) {
        ShellSymbol::Fish => draw_fish(cr, accent, ink, x, y, width, height),
        ShellSymbol::Terminal(prompt) => draw_terminal(cr, ink, x, y, width, height, prompt),
    }
}

fn draw_fish(cr: &cairo::Context, accent: Color, ink: Color, x: f64, y: f64, w: f64, h: f64) {
    // Body plus tail, drawn as one silhouette.
    cr.new_sub_path();
    cr.move_to(x + w * 0.02, y + h * 0.52);
    cr.curve_to(
        x + w * 0.12,
        y + h * 0.10,
        x + w * 0.54,
        y + h * 0.02,
        x + w * 0.78,
        y + h * 0.30,
    );
    cr.line_to(x + w * 0.98, y + h * 0.04);
    cr.line_to(x + w * 0.91, y + h * 0.50);
    cr.line_to(x + w * 0.98, y + h * 0.96);
    cr.line_to(x + w * 0.78, y + h * 0.70);
    cr.curve_to(
        x + w * 0.54,
        y + h * 0.98,
        x + w * 0.12,
        y + h * 0.90,
        x + w * 0.02,
        y + h * 0.52,
    );
    cr.close_path();

    // Top and bottom fins.
    cr.move_to(x + w * 0.36, y + h * 0.20);
    cr.line_to(x + w * 0.50, y + h * 0.02);
    cr.line_to(x + w * 0.54, y + h * 0.20);
    cr.close_path();
    cr.move_to(x + w * 0.44, y + h * 0.78);
    cr.line_to(x + w * 0.54, y + h * 0.98);
    cr.line_to(x + w * 0.60, y + h * 0.76);
    cr.close_path();

    set_color(cr, ink);
    let _ = cr.fill();

    // Eye punched out with the accent so the silhouette reads as a fish.
    set_color(cr, accent);
    cr.arc(x + w * 0.14, y + h * 0.40, (h * 0.035).max(1.0), 0.0, TAU);
    let _ = cr.fill();
}

fn draw_terminal(cr: &cairo::Context, ink: Color, x: f64, y: f64, w: f64, h: f64, prompt: char) {
    let line = (h * 0.055).max(1.0);

    rounded_rect(cr, x, y, w, h, h * 0.14);
    set_color(cr, ink);
    cr.set_line_width(line);
    let _ = cr.stroke();

    cr.move_to(x + w * 0.10, y + h * 0.27);
    cr.line_to(x + w * 0.90, y + h * 0.27);
    cr.set_line_width(line * 0.7);
    let _ = cr.stroke();

    let prompt = prompt.to_string();
    let layout = make_text(
        cr,
        &prompt,
        h * 0.34,
        pango::Weight::Bold,
        true,
        None,
        Some(1),
        0.0,
    );
    let (prompt_w, prompt_h) = measure(&layout);
    set_color(cr, ink);
    draw_text(
        cr,
        &layout,
        x + (w - prompt_w) / 2.0,
        y + h * 0.58 - prompt_h / 2.0,
    );
}

// ---------------------------------------------------------------------------
// Placeholder
// ---------------------------------------------------------------------------

fn draw_placeholder(
    cr: &cairo::Context,
    width: f64,
    height: f64,
    message: &str,
    m: &Metrics,
    palette: &Palette,
) {
    let pad = m.pad();

    rounded_rect(cr, 0.0, 0.0, width, height, m.radius());
    set_color(cr, palette.placeholder_bg);
    let _ = cr.fill();

    let _ = cr.save();
    rounded_rect(cr, 0.0, 0.0, width, height, m.radius());
    cr.clip();

    set_color(cr, palette.placeholder_muted);
    cr.arc(pad + 6.0, pad + 6.0, 6.0, 0.0, TAU);
    let _ = cr.fill();

    let (layout, _) = fit_text(
        cr,
        message,
        m.detail().max(12.0),
        9.0,
        pango::Weight::Normal,
        false,
        (width - pad * 2.0).max(12.0),
        (height - pad * 2.0).max(12.0),
        4,
        0.0,
    );
    let (text_w, text_h) = measure(&layout);
    set_color(cr, palette.placeholder_muted);
    draw_text(cr, &layout, (width - text_w) / 2.0, (height - text_h) / 2.0);

    let _ = cr.restore();

    rounded_rect(cr, 0.5, 0.5, width - 1.0, height - 1.0, m.radius());
    set_color(cr, palette.symbol);
    cr.set_line_width(1.0);
    let _ = cr.stroke();
}

// ---------------------------------------------------------------------------
// Drawing helpers
// ---------------------------------------------------------------------------

fn or_dash(value: &str) -> &str {
    if value.trim().is_empty() {
        "—"
    } else {
        value
    }
}

fn set_color(cr: &cairo::Context, color: Color) {
    cr.set_source_rgba(color.r, color.g, color.b, color.a);
}

fn rounded_rect(cr: &cairo::Context, x: f64, y: f64, width: f64, height: f64, radius: f64) {
    let radius = radius.max(0.0).min(width / 2.0).min(height / 2.0);
    cr.new_sub_path();
    cr.arc(x + width - radius, y + radius, radius, -FRAC_PI_2, 0.0);
    cr.arc(
        x + width - radius,
        y + height - radius,
        radius,
        0.0,
        FRAC_PI_2,
    );
    cr.arc(x + radius, y + height - radius, radius, FRAC_PI_2, PI);
    cr.arc(x + radius, y + radius, radius, PI, 1.5 * PI);
    cr.close_path();
}

fn measure(layout: &pango::Layout) -> (f64, f64) {
    let (width, height) = layout.pixel_size();
    (width as f64, height as f64)
}

fn baseline_of(layout: &pango::Layout) -> f64 {
    pango::units_to_double(layout.baseline())
}

fn draw_text(cr: &cairo::Context, layout: &pango::Layout, x: f64, y: f64) {
    cr.move_to(x, y);
    show_layout(cr, layout);
}

#[allow(clippy::too_many_arguments)]
fn make_mark_text(cr: &cairo::Context, mark: JobMark, size: f64) -> pango::Layout {
    let layout = create_layout(cr);
    let nerd = mark.uses_nerd_font();
    let mut description = pango::FontDescription::new();
    description.set_family(if nerd { NERD_FONT } else { "Sans" });
    description.set_weight(if nerd {
        pango::Weight::Normal
    } else {
        pango::Weight::Bold
    });
    description.set_absolute_size(size.max(1.0) * pango::SCALE as f64);
    layout.set_font_description(Some(&description));
    layout.set_text(&mark.text().to_string());
    layout
}

fn make_text(
    cr: &cairo::Context,
    content: &str,
    size: f64,
    weight: pango::Weight,
    mono: bool,
    width: Option<f64>,
    lines: Option<i32>,
    spacing: f64,
) -> pango::Layout {
    let layout = create_layout(cr);
    let mut description = pango::FontDescription::new();
    description.set_family(if mono { "Monospace" } else { "Sans" });
    description.set_weight(weight);
    description.set_absolute_size(size.max(1.0) * pango::SCALE as f64);
    layout.set_font_description(Some(&description));
    layout.set_text(content);
    layout.set_alignment(pango::Alignment::Left);

    if spacing.abs() > f64::EPSILON {
        let attributes = pango::AttrList::new();
        attributes.insert(pango::AttrInt::new_letter_spacing(
            pango::units_from_double(spacing * size),
        ));
        layout.set_attributes(Some(&attributes));
    }

    if let Some(width) = width {
        layout.set_width(pango::units_from_double(width.max(1.0)));
        layout.set_wrap(pango::WrapMode::WordChar);
    }
    if let Some(lines) = lines {
        layout.set_height(-lines.max(1));
        layout.set_ellipsize(pango::EllipsizeMode::End);
    }

    layout
}

/// Prefer a single line when wrapping would only gain a little size; fall
/// back to two lines for genuinely long text.
#[allow(clippy::too_many_arguments)]
fn fit_prefer_single(
    cr: &cairo::Context,
    content: &str,
    start_size: f64,
    min_size: f64,
    weight: pango::Weight,
    mono: bool,
    width: f64,
    max_height: f64,
    spacing: f64,
) -> pango::Layout {
    let (single, single_size) = fit_text(
        cr, content, start_size, min_size, weight, mono, width, max_height, 1, spacing,
    );
    if single_size >= start_size.max(min_size) * 0.62 {
        single
    } else {
        fit_text(
            cr, content, start_size, min_size, weight, mono, width, max_height, 2, spacing,
        )
        .0
    }
}

/// Largest font size that keeps `content` inside `width` x `max_height` and
/// within `max_lines` lines. The final layout is hard-capped to those lines.
#[allow(clippy::too_many_arguments)]
fn fit_text(
    cr: &cairo::Context,
    content: &str,
    start_size: f64,
    min_size: f64,
    weight: pango::Weight,
    mono: bool,
    width: f64,
    max_height: f64,
    max_lines: i32,
    spacing: f64,
) -> (pango::Layout, f64) {
    let min_size = min_size.max(1.0);
    let mut size = start_size.max(min_size);

    loop {
        let probe = make_text(cr, content, size, weight, mono, Some(width), None, spacing);
        let (_, height) = measure(&probe);
        if (height <= max_height && probe.line_count() <= max_lines) || size <= min_size + 0.01 {
            let layout = make_text(
                cr,
                content,
                size,
                weight,
                mono,
                Some(width),
                Some(max_lines),
                spacing,
            );
            return (layout, size);
        }

        let next = if height > 1.0 {
            (size * (max_height / height)).floor().max(min_size)
        } else {
            size - 1.0
        };
        size = next.min(size - 1.0).max(min_size);
    }
}
