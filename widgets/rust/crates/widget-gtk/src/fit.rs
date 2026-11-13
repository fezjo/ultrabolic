//! Pango text measurement and fit-to-box helpers.
//!
//! Layout sizes come from the frontend's metrics type. The helpers here only
//! answer one question: given the width the current window actually has, does
//! this string still fit in N lines at the metric size? If not, the font size is
//! reduced until it does.

use gtk::pango;
use gtk4 as gtk;

pub const SANS: &str = "sans-serif";
pub const MONO: &str = "monospace";

fn description(size: f64, family: &str, weight: pango::Weight) -> pango::FontDescription {
    let mut description = pango::FontDescription::new();
    description.set_family(family);
    description.set_weight(weight);
    description.set_absolute_size(size.max(1.0) * f64::from(pango::SCALE));
    description
}

fn attributes() -> pango::AttrList {
    let attributes = pango::AttrList::new();
    attributes.insert(pango::AttrInt::new_insert_hyphens(false));
    attributes
}

fn layout(
    context: &pango::Context,
    text: &str,
    size: f64,
    family: &str,
    weight: pango::Weight,
) -> pango::Layout {
    let layout = pango::Layout::new(context);
    layout.set_font_description(Some(&description(size, family, weight)));
    layout.set_text(text);
    // Measure with the same line box the labels use. A `line-height` attribute
    // here does not survive the CSS style pass, so the fit and the rendered
    // label must both use Pango's natural line height; otherwise the fit
    // underestimates the block height and the card clips its own text.
    layout.set_attributes(Some(&attributes()));
    layout
}

/// Make a label use the same line box as the measurement helpers.
pub fn tighten(label: &gtk::Label) {
    label.set_attributes(Some(&attributes()));
}

/// Do not let wrapped paths, commands or output gain decorative hyphens.
pub fn no_hyphens(label: &gtk::Label) {
    let attributes = pango::AttrList::new();
    attributes.insert(pango::AttrInt::new_insert_hyphens(false));
    label.set_attributes(Some(&attributes));
}

/// Width of a single line of text, in pixels.
pub fn measure_width(
    context: &pango::Context,
    text: &str,
    size: f64,
    family: &str,
    weight: pango::Weight,
) -> f64 {
    let layout = layout(context, text, size, family, weight);
    let (width, _) = layout.pixel_size();
    f64::from(width)
}

/// Natural height of one rendered text line, in pixels.
pub fn line_height(
    context: &pango::Context,
    text: &str,
    size: f64,
    family: &str,
    weight: pango::Weight,
) -> f64 {
    let layout = layout(context, text, size, family, weight);
    let (_, height) = layout.pixel_size();
    f64::from(height)
}

/// Width a label actually gets for its text. An ellipsized GTK label reserves
/// room for the ellipsis, so fitting against the full allocation lets a string
/// that needed a few more pixels wrap or ellipsize even though the card looks
/// wide enough.
fn usable_width(
    context: &pango::Context,
    width: f64,
    size: f64,
    family: &str,
    weight: pango::Weight,
) -> f64 {
    let reserve = measure_width(context, "…", size, family, weight);
    (width - reserve).max(8.0)
}

#[allow(clippy::too_many_arguments)]
fn fits(
    context: &pango::Context,
    text: &str,
    width: f64,
    height: f64,
    max_lines: usize,
    size: f64,
    family: &str,
    weight: pango::Weight,
) -> bool {
    let layout = layout(context, text, size, family, weight);
    let usable = usable_width(context, width, size, family, weight);
    layout.set_width((usable * f64::from(pango::SCALE)) as i32);
    // Labels that use this fit wrap on word/character boundaries.
    layout.set_wrap(pango::WrapMode::WordChar);
    if layout.line_count() as usize > max_lines {
        return false;
    }
    let (_, pixel_height) = layout.pixel_size();
    f64::from(pixel_height) <= height.max(1.0)
}

/// Number of lines `text` needs at `size`, wrapped like the labels.
pub fn wrapped_lines(
    context: &pango::Context,
    text: &str,
    width: f64,
    size: f64,
    family: &str,
    weight: pango::Weight,
) -> usize {
    let layout = layout(context, text, size, family, weight);
    let usable = usable_width(context, width, size, family, weight);
    layout.set_width((usable * f64::from(pango::SCALE)) as i32);
    layout.set_wrap(pango::WrapMode::WordChar);
    (layout.line_count() as usize).max(1)
}

/// Height of `text` when wrapped at `width` and clipped to `max_lines`.
pub fn block_height(
    context: &pango::Context,
    text: &str,
    width: f64,
    size: f64,
    max_lines: usize,
    family: &str,
    weight: pango::Weight,
) -> f64 {
    if text.trim().is_empty() || width <= 0.0 {
        return 0.0;
    }
    let layout = layout(context, text, size, family, weight);
    layout.set_width((width.max(1.0) * f64::from(pango::SCALE)) as i32);
    layout.set_wrap(pango::WrapMode::WordChar);
    let lines = (layout.line_count() as usize).max(1);
    let (_, pixel_height) = layout.pixel_size();
    let per_line = f64::from(pixel_height) / lines as f64;
    per_line * max_lines.clamp(1, lines) as f64
}

/// Largest font size in `[min, max]` at which `text` wraps into at most
/// `max_lines` lines at the exact `width`, without reserving room for an
/// ellipsis. Use this for a headline that is meant to wrap: reserving the
/// ellipsis can make the fit shrink the text until it fits on one line.
#[allow(clippy::too_many_arguments)]
pub fn fit_wrapped_exact(
    context: &pango::Context,
    text: &str,
    width: f64,
    height: f64,
    max_lines: usize,
    max: f64,
    min: f64,
    family: &str,
    weight: pango::Weight,
) -> f64 {
    let max = max.max(min);
    if text.trim().is_empty() || width <= 0.0 {
        return max;
    }
    let fits = |size: f64| {
        let layout = layout(context, text, size, family, weight);
        layout.set_width((width.max(1.0) * f64::from(pango::SCALE)) as i32);
        layout.set_wrap(pango::WrapMode::WordChar);
        layout.line_count() as usize <= max_lines
            && f64::from(layout.pixel_size().1) <= height.max(1.0)
    };
    if fits(max) {
        return max;
    }
    let mut low = min;
    let mut high = max;
    for _ in 0..9 {
        let mid = (low + high) * 0.5;
        if fits(mid) {
            low = mid;
        } else {
            high = mid;
        }
    }
    low.max(min)
}

/// Largest font size in `[min, max]` at which `text` wraps into at most
/// `max_lines` lines inside `width` pixels and the wrapped block fits in
/// `height` pixels.
///
/// Font size scales glyph widths and line heights linearly, so the largest
/// size that fits can be estimated from one unwrapped measurement instead of
/// starting a full binary search. The estimate is verified and refined with a
/// short bisection; the uncommon case where it undershoots falls back to the
/// full search. This keeps the first paint cheap without changing the result.
#[allow(clippy::too_many_arguments)]
pub fn fit_to_box(
    context: &pango::Context,
    text: &str,
    width: f64,
    height: f64,
    max_lines: usize,
    max: f64,
    min: f64,
    family: &str,
    weight: pango::Weight,
) -> f64 {
    let max = max.max(min);
    if text.trim().is_empty() || width <= 0.0 {
        return max;
    }
    if !text.contains('\n') {
        if let Some(size) = fast_fit(
            context, text, width, height, max_lines, max, min, family, weight,
        ) {
            return size;
        }
    }
    bisect(
        context, text, width, height, max_lines, min, max, family, weight,
    )
}

/// Text with a middle ellipsis that fits within `max_lines` at `width`.
///
/// Pango can only ellipsize the last visual line, so a wrapped value would
/// otherwise end up with the ellipsis in the middle of the last line. Here the
/// string itself is shortened: the head is kept at the start, the tail at the
/// end, and an ellipsis marks the cut. The result wraps normally.
#[allow(clippy::too_many_arguments)]
pub fn fit_middle(
    context: &pango::Context,
    text: &str,
    width: f64,
    max_lines: usize,
    size: f64,
    family: &str,
    weight: pango::Weight,
) -> String {
    let chars: Vec<char> = text.chars().collect();
    if chars.is_empty() {
        return String::new();
    }
    let fits = |candidate: &str| {
        let layout = layout(context, candidate, size, family, weight);
        let usable = usable_width(context, width, size, family, weight);
        layout.set_width((usable * f64::from(pango::SCALE)) as i32);
        // Match the wrapped labels in the tray.
        layout.set_wrap(pango::WrapMode::WordChar);
        (layout.line_count() as usize) <= max_lines
    };
    if fits(text) {
        return text.to_string();
    }
    let mut low = 1usize;
    let mut high = chars.len();
    let mut best = "…".to_string();
    while low <= high {
        let middle = (low + high) / 2;
        let head = ((middle * 3) / 5).max(1).min(middle);
        let tail = middle - head;
        let mut candidate: String = chars[..head].iter().collect();
        candidate.push('…');
        if tail > 0 {
            candidate.extend(chars[chars.len() - tail..].iter());
        }
        if fits(&candidate) {
            best = candidate;
            low = middle + 1;
        } else if middle == 0 {
            break;
        } else {
            high = middle - 1;
        }
    }
    best
}

/// Result of a fit that prefers a single line.
#[derive(Debug, Clone, Copy, PartialEq)]
pub struct TextFit {
    pub size: f64,
    pub lines: usize,
}

/// Fit `text` to one line when it stays readable, otherwise to two lines.
///
/// A card with a long path should shrink slightly to keep one line instead of
/// wrapping out an orphan like `ultrabolic/` + `c`. Two lines are still used
/// when one line would need a size below `min_one`.
#[allow(clippy::too_many_arguments)]
pub fn fit_prefer_one_line(
    context: &pango::Context,
    text: &str,
    width: f64,
    height: f64,
    max: f64,
    min_one: f64,
    min_two: f64,
    family: &str,
    weight: pango::Weight,
) -> TextFit {
    let one = fit_to_box(
        context, text, width, height, 1, max, min_one, family, weight,
    );
    if fits(context, text, width, height, 1, one, family, weight) {
        TextFit {
            size: one,
            lines: 1,
        }
    } else {
        TextFit {
            size: fit_to_box(
                context, text, width, height, 2, max, min_two, family, weight,
            ),
            lines: 2,
        }
    }
}

#[allow(clippy::too_many_arguments)]
fn fast_fit(
    context: &pango::Context,
    text: &str,
    width: f64,
    height: f64,
    max_lines: usize,
    max: f64,
    min: f64,
    family: &str,
    weight: pango::Weight,
) -> Option<f64> {
    let usable = usable_width(context, width, max, family, weight);
    let layout = layout(context, text, max, family, weight);
    layout.set_width(-1);
    let (unwrapped_width, one_line_height) = layout.pixel_size();
    let unwrapped_width = f64::from(unwrapped_width).max(1.0);
    let one_line_height = f64::from(one_line_height).max(1.0);

    // A single line at `max` already fits both the width and the height.
    if unwrapped_width <= usable && one_line_height <= height.max(1.0) {
        return Some(max);
    }

    // Font metrics are linear in the absolute size. Wrapped on word/character
    // boundaries, the line count still follows `ceil(unwrapped_width * scale /
    // usable)` closely; solve both the line limit and the pixel-height limit
    // for the scale factor. The result is checked, and an optimistic estimate
    // falls back to the full bisection.
    let lines_by_width = (unwrapped_width / usable).ceil().max(1.0);
    let scale_width = max_lines as f64 * usable / unwrapped_width;
    let scale_height = height.max(1.0) / (one_line_height * lines_by_width);
    let scale = scale_width.min(scale_height).clamp(0.0, 1.0);
    let estimate = (max * scale).clamp(min, max);

    if !fits(
        context, text, width, height, max_lines, estimate, family, weight,
    ) {
        // The estimate was optimistic (cluster granularity); the answer is
        // between the minimum and the estimate.
        return Some(bisect(
            context, text, width, height, max_lines, min, estimate, family, weight,
        ));
    }

    // Snap up to the next whole pixel; if that still fits, the estimate was
    // conservative and a full search from there keeps the result identical.
    let high = ((estimate + 1.0).min(max)).max(min);
    if high > estimate
        && fits(
            context, text, width, height, max_lines, high, family, weight,
        )
    {
        return Some(bisect(
            context, text, width, height, max_lines, high, max, family, weight,
        ));
    }
    Some(estimate)
}

#[allow(clippy::too_many_arguments)]
fn bisect(
    context: &pango::Context,
    text: &str,
    width: f64,
    height: f64,
    max_lines: usize,
    min: f64,
    max: f64,
    family: &str,
    weight: pango::Weight,
) -> f64 {
    if fits(context, text, width, height, max_lines, max, family, weight) {
        return max;
    }
    let mut low = min;
    let mut high = max;
    for _ in 0..8 {
        let mid = (low + high) * 0.5;
        if fits(context, text, width, height, max_lines, mid, family, weight) {
            low = mid;
        } else {
            high = mid;
        }
    }
    low.max(min)
}

#[cfg(test)]
mod tests {
    use super::*;

    fn context() -> pango::Context {
        use pango::prelude::*;

        // A Cairo font map gives the context the same font backend the widget
        // uses; `pango::Context::new()` alone has no font map and cannot shape.
        pangocairo::FontMap::default().create_context()
    }

    /// Full scan used as the reference for the estimated fit.
    #[allow(clippy::too_many_arguments)]
    fn exhaustive(
        context: &pango::Context,
        text: &str,
        width: f64,
        height: f64,
        max_lines: usize,
        max: f64,
        min: f64,
        family: &str,
        weight: pango::Weight,
    ) -> f64 {
        let mut size = max.max(min);
        while size >= min {
            if fits(
                context, text, width, height, max_lines, size, family, weight,
            ) {
                return size;
            }
            size -= 0.25;
        }
        min
    }

    #[test]
    fn middle_fit_keeps_both_ends_within_the_line_cap() {
        let context = context();
        let text = "/home/fezjo/src/ultrabolic/widgets/rust/crates/terminal-gtk/src/\
                    delta-component/epsilon-component/eta-component";
        let fitted = fit_middle(
            &context,
            text,
            180.0,
            3,
            12.0,
            MONO,
            pango::Weight::Semibold,
        );
        assert!(fitted.contains('…'), "{fitted}");
        assert!(fitted.starts_with('/'), "{fitted}");
        assert!(fitted.ends_with("eta-component"), "{fitted}");
        let layout = layout(&context, &fitted, 12.0, MONO, pango::Weight::Semibold);
        layout.set_width(
            (usable_width(&context, 180.0, 12.0, MONO, pango::Weight::Semibold)
                * f64::from(pango::SCALE)) as i32,
        );
        layout.set_wrap(pango::WrapMode::Char);
        assert!(layout.line_count() <= 3, "{fitted}");
    }

    #[test]
    fn estimated_fit_tracks_the_exhaustive_search() {
        let context = context();
        let cases = [
            ("cargo", 451.0, 190.0, 2, 88.0, 30.0, SANS),
            ("running", 451.0, 40.0, 1, 30.0, 12.0, SANS),
            ("00:12", 120.0, 40.0, 1, 34.0, 11.0, MONO),
            (
                "an-extremely-long-process-name-that-needs-wrapping",
                300.0,
                140.0,
                2,
                88.0,
                14.0,
                SANS,
            ),
            ("short", 451.0, 190.0, 2, 88.0, 30.0, SANS),
        ];
        for (text, width, height, lines, max, min, family) in cases {
            let weight = pango::Weight::Ultraheavy;
            let estimated = fit_to_box(
                &context, text, width, height, lines, max, min, family, weight,
            );
            let reference = exhaustive(
                &context, text, width, height, lines, max, min, family, weight,
            );
            assert!(
                (estimated - reference).abs() <= 1.5,
                "{text:?}: estimated {estimated}, reference {reference}"
            );
        }
    }
}
