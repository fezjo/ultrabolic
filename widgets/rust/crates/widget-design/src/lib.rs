use widget_core::{JobView, ShellKind, ViewModel};

#[derive(Debug, Clone, Copy, PartialEq)]
pub struct Color {
    pub r: f64,
    pub g: f64,
    pub b: f64,
    pub a: f64,
}

impl Color {
    pub const fn rgba(r: f64, g: f64, b: f64, a: f64) -> Self {
        Self { r, g, b, a }
    }

    pub const fn rgb(r: u8, g: u8, b: u8) -> Self {
        Self::rgba(r as f64 / 255.0, g as f64 / 255.0, b as f64 / 255.0, 1.0)
    }

    pub fn with_alpha(self, a: f64) -> Self {
        Self { a, ..self }
    }

    pub fn css(self) -> String {
        format!(
            "rgba({:.0}, {:.0}, {:.0}, {:.3})",
            self.r * 255.0,
            self.g * 255.0,
            self.b * 255.0,
            self.a
        )
    }

    pub fn tuple(self) -> (f64, f64, f64, f64) {
        (self.r, self.g, self.b, self.a)
    }
}

pub const DARK: Color = Color::rgb(11, 13, 16);
pub const LIGHT: Color = Color::rgb(233, 238, 246);
pub const MUTED: Color = Color::rgb(139, 151, 168);
pub const AMBER: Color = Color::rgb(251, 191, 36);
pub const GREEN: Color = Color::rgb(74, 222, 128);
pub const RED: Color = Color::rgb(248, 113, 113);
pub const GREY: Color = Color::rgb(148, 163, 184);
pub const SKY: Color = Color::rgb(56, 189, 248);
pub const VIOLET: Color = Color::rgb(167, 139, 250);
pub const SLATE: Color = Color::rgb(148, 163, 184);

pub fn job_color(job: &JobView) -> Color {
    match job.state {
        widget_core::JobState::Running => AMBER,
        widget_core::JobState::Exited => {
            if job.exit_code == Some(0) {
                GREEN
            } else {
                RED
            }
        }
    }
}

pub fn shell_color(shell: ShellKind) -> Color {
    match shell {
        ShellKind::Fish => SKY,
        ShellKind::Zsh => VIOLET,
        ShellKind::Bash | ShellKind::Other => SLATE,
    }
}

pub fn accent(view: &ViewModel) -> Color {
    match view {
        ViewModel::Job(job) => job_color(job),
        ViewModel::Shell(shell) => shell_color(shell.shell),
        ViewModel::Placeholder(_) => GREY,
    }
}

pub fn status_glyph(job: &JobView) -> char {
    match job.state {
        widget_core::JobState::Running => '●',
        widget_core::JobState::Exited if job.exit_code == Some(0) => '✓',
        widget_core::JobState::Exited => '✕',
    }
}

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum ShellSymbol {
    Fish,
    Terminal(char),
}

pub fn shell_symbol(shell: ShellKind) -> ShellSymbol {
    match shell {
        ShellKind::Fish => ShellSymbol::Fish,
        ShellKind::Zsh => ShellSymbol::Terminal('%'),
        ShellKind::Bash => ShellSymbol::Terminal('$'),
        ShellKind::Other => ShellSymbol::Terminal('>'),
    }
}

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum Theme {
    Dark,
    Light,
}

#[derive(Debug, Clone, Copy)]
pub struct Palette {
    pub theme: Theme,
    pub band_bg: Color,
    pub band_muted: Color,
    pub surface_text: Color,
    pub surface_muted: Color,
    pub progress_track: Color,
    pub output_bg: Color,
    pub output_text: Color,
    pub symbol: Color,
    pub placeholder_bg: Color,
    pub placeholder_fg: Color,
    pub placeholder_muted: Color,
}

impl Palette {
    /// Text drawn on the dark/light band. The status accent stays the accent in
    /// the dark theme; the light theme uses dark ink so amber/green/red remain
    /// readable on the light band.
    pub fn band_text(&self, accent: Color) -> Color {
        match self.theme {
            Theme::Dark => accent,
            Theme::Light => DARK,
        }
    }
}

pub fn palette(theme: Theme) -> Palette {
    match theme {
        Theme::Dark => Palette {
            theme,
            band_bg: DARK,
            band_muted: LIGHT.with_alpha(0.55),
            surface_text: DARK,
            surface_muted: DARK.with_alpha(0.72),
            progress_track: LIGHT.with_alpha(0.14),
            output_bg: LIGHT.with_alpha(0.06),
            output_text: Color::rgb(201, 212, 226),
            symbol: DARK.with_alpha(0.10),
            placeholder_bg: Color::rgb(18, 22, 26),
            placeholder_fg: LIGHT,
            placeholder_muted: MUTED,
        },
        Theme::Light => Palette {
            theme,
            band_bg: Color::rgb(238, 242, 247),
            band_muted: Color::rgb(100, 116, 139),
            surface_text: DARK,
            surface_muted: DARK.with_alpha(0.66),
            progress_track: DARK.with_alpha(0.12),
            output_bg: DARK.with_alpha(0.06),
            output_text: Color::rgb(51, 65, 85),
            symbol: DARK.with_alpha(0.14),
            placeholder_bg: Color::rgb(241, 245, 249),
            placeholder_fg: DARK,
            placeholder_muted: Color::rgb(100, 116, 139),
        },
    }
}

pub fn branch_color(name: &str) -> Color {
    branch_color_for(Theme::Dark, name)
}

pub fn branch_color_for(theme: Theme, name: &str) -> Color {
    let hue = (branch_hash(name) % 360) as f64;
    let lightness = match theme {
        Theme::Dark => 0.70,
        Theme::Light => 0.38,
    };
    hsl_to_rgb(hue, 0.72, lightness)
}

fn branch_hash(name: &str) -> u32 {
    let mut hash = 2_166_136_261u32;
    for byte in name.as_bytes() {
        hash ^= *byte as u32;
        hash = hash.wrapping_mul(16_777_619);
    }
    hash
}

fn hsl_to_rgb(hue: f64, saturation: f64, lightness: f64) -> Color {
    let c = (1.0 - (2.0 * lightness - 1.0).abs()) * saturation;
    let h = hue / 60.0;
    let x = c * (1.0 - (h % 2.0 - 1.0).abs());
    let (r1, g1, b1) = match h {
        h if h < 1.0 => (c, x, 0.0),
        h if h < 2.0 => (x, c, 0.0),
        h if h < 3.0 => (0.0, c, x),
        h if h < 4.0 => (0.0, x, c),
        h if h < 5.0 => (x, 0.0, c),
        _ => (c, 0.0, x),
    };
    let m = lightness - c / 2.0;
    Color::rgba(r1 + m, g1 + m, b1 + m, 1.0)
}

/// Relative design metrics. There are no absolute window sizes here: every
/// value is derived from the actual logical window size the compositor gives us.
#[derive(Debug, Clone, Copy)]
pub struct Metrics {
    pub width: f64,
    pub height: f64,
    pub unit: f64,
}

impl Metrics {
    pub fn for_size(width: f64, height: f64) -> Self {
        let unit = (width / 480.0).min(height / 300.0).clamp(0.35, 4.0);
        Self {
            width: width.max(1.0),
            height: height.max(1.0),
            unit,
        }
    }

    pub fn pad(&self) -> f64 {
        (self.unit * 26.0).max(8.0)
    }

    pub fn radius(&self) -> f64 {
        (self.unit * 26.0).max(8.0)
    }

    pub fn gap(&self) -> f64 {
        (self.unit * 6.0).max(2.0)
    }

    pub fn status(&self) -> f64 {
        (self.height * 0.080).max(10.0)
    }

    pub fn process(&self) -> f64 {
        (self.height * 0.280).max(14.0)
    }

    pub fn timer(&self) -> f64 {
        (self.height * 0.234).max(12.0)
    }

    pub fn percentage(&self) -> f64 {
        (self.height * 0.093).max(9.0)
    }

    pub fn progress_height(&self) -> f64 {
        (self.height * 0.033).max(3.0)
    }

    pub fn band_pad(&self) -> f64 {
        (self.unit * 14.0).max(4.0)
    }

    pub fn detail(&self) -> f64 {
        (self.height * 0.073).max(11.0)
    }

    pub fn label(&self) -> f64 {
        (self.height * 0.036).max(7.0)
    }

    pub fn output(&self) -> f64 {
        (self.height * 0.056).max(9.0)
    }

    pub fn shell_name(&self) -> f64 {
        (self.height * 0.307).max(16.0)
    }

    pub fn shell_path(&self) -> f64 {
        (self.height * 0.160).max(10.0)
    }

    pub fn shell_branch(&self) -> f64 {
        (self.height * 0.093).max(9.0)
    }

    pub fn symbol(&self) -> f64 {
        (self.height * 0.530).max(28.0)
    }

    pub fn expanded(&self) -> (f64, f64) {
        (
            (self.width * 1.34).max(self.width),
            (self.height * 1.90).max(self.height),
        )
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn branch_colours_are_deterministic_and_theme_aware() {
        let dark = branch_color_for(Theme::Dark, "feat/widget-dark-band");
        let again = branch_color_for(Theme::Dark, "feat/widget-dark-band");
        let light = branch_color_for(Theme::Light, "feat/widget-dark-band");
        assert_eq!(dark, again);
        assert_ne!(dark, light);
    }

    #[test]
    fn metrics_follow_the_actual_size() {
        let small = Metrics::for_size(480.0, 300.0);
        let large = Metrics::for_size(960.0, 600.0);
        assert!(large.process() > small.process());
        assert!(large.timer() > small.timer());
        assert!(large.pad() > small.pad());
    }

    #[test]
    fn light_band_uses_dark_ink() {
        let light = palette(Theme::Light);
        assert_eq!(light.band_text(AMBER), DARK);
        let dark = palette(Theme::Dark);
        assert_eq!(dark.band_text(AMBER), AMBER);
    }
}
