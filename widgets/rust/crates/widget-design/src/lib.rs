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

/// Editors use a fixed violet accent so the card reads as "editing" rather
/// than "running a job" (amber) or "shell" (blue/grey).
pub fn editor_color(_editor: widget_core::EditorKind) -> Color {
    VIOLET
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
        ViewModel::Editor(editor) => editor_color(editor.editor),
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

/// Font family for program marks. Nerd Fonts ships the private-use glyphs for
/// Python, Rust, Vim, Docker and the other tools below, so the marks stay
/// monochrome and font-rendered instead of adding image assets. Pango falls
/// back to any installed font that has the codepoint.
pub const NERD_FONT: &str = "FiraCode Nerd Font Mono";

const PYTHON: char = '\u{e73c}';
const RUST: char = '\u{e7a8}';
const VIM: char = '\u{e62b}';
const NEOVIM: char = '\u{e6ae}';
const NODE: char = '\u{e718}';
const NPM: char = '\u{e71e}';
const BUN: char = '\u{e76f}';
const DENO: char = '\u{e7c0}';
const GO: char = '\u{e724}';
const JAVA: char = '\u{e738}';
const MAVEN: char = '\u{e82c}';
const GRADLE: char = '\u{e7f2}';
const KOTLIN: char = '\u{e81b}';
const SCALA: char = '\u{e737}';
const GIT: char = '\u{e702}';
const GITHUB: char = '\u{e709}';
const DOCKER: char = '\u{e7b0}';
const MAKE: char = '\u{e673}';
const CMAKE: char = '\u{e794}';
const CPP: char = '\u{e7a3}';
const RUBY: char = '\u{e739}';
const PHP: char = '\u{e73d}';
const LUA: char = '\u{e826}';
const NIX: char = '\u{e843}';
const TMUX: char = '\u{e94c}';
const SSH: char = '\u{e8b1}';
const BASH: char = '\u{e760}';
const ZSH: char = '\u{e957}';
const FISH: char = '\u{ee41}';
const EMACS: char = '\u{e632}';
const NANO: char = '\u{e838}';
const VSCODE: char = '\u{e8da}';
const POSTGRES: char = '\u{e76e}';
const MYSQL: char = '\u{e704}';
const REDIS: char = '\u{e76d}';
const SQLITE: char = '\u{e7c4}';
const ELM: char = '\u{e7ce}';
const ELIXIR: char = '\u{e7cd}';
const ERLANG: char = '\u{e7b1}';
const HASKELL: char = '\u{e777}';
const CLOJURE: char = '\u{e768}';
const DART: char = '\u{e798}';
const FLUTTER: char = '\u{e7dd}';
const SWIFT: char = '\u{e755}';
const ZIG: char = '\u{e8ef}';
const NIM: char = '\u{e841}';
const OCAML: char = '\u{e84e}';
const PERL: char = '\u{e769}';
const JULIA: char = '\u{e80d}';
const CRYSTAL: char = '\u{e7ac}';
const TYPESCRIPT: char = '\u{e8ca}';
const VUE: char = '\u{e8dc}';
const SVELTE: char = '\u{e8b7}';
const REACT: char = '\u{e7ba}';
const GODOT: char = '\u{e7ee}';
const BLENDER: char = '\u{e766}';
const SPOTIFY: char = '\u{f1bc}';
const FIREFOX: char = '\u{f269}';
const CHROME: char = '\u{f268}';

/// Program name to Nerd Font glyph. Prefix rules catch versioned and
/// subcommand binaries (`python3.12`, `cargo-nextest`, `docker-compose`);
/// short or ambiguous names are exact matches.
const ICON_RULES: &[(&str, bool, char)] = &[
    ("python", false, PYTHON),
    ("pip", false, PYTHON),
    ("pytest", false, PYTHON),
    ("ipython", false, PYTHON),
    ("jupyter", false, PYTHON),
    ("poetry", false, PYTHON),
    ("pypy", false, PYTHON),
    ("ruff", false, PYTHON),
    ("mypy", false, PYTHON),
    ("conda", false, PYTHON),
    ("uv", true, PYTHON),
    ("cargo", false, RUST),
    ("rust", false, RUST),
    ("clippy", false, RUST),
    ("nvim", false, NEOVIM),
    ("neovim", false, NEOVIM),
    ("vim", false, VIM),
    ("vi", true, VIM),
    ("npm", false, NPM),
    ("npx", false, NPM),
    ("pnpm", false, NPM),
    ("yarn", false, NPM),
    ("bun", true, BUN),
    ("deno", false, DENO),
    ("node", false, NODE),
    ("go", true, GO),
    ("gofmt", false, GO),
    ("goimports", false, GO),
    ("gopls", false, GO),
    ("java", false, JAVA),
    ("javac", false, JAVA),
    ("jshell", false, JAVA),
    ("mvn", false, MAVEN),
    ("gradle", false, GRADLE),
    ("kotlin", false, KOTLIN),
    ("scala", false, SCALA),
    ("git", false, GIT),
    ("gh", true, GITHUB),
    ("docker", false, DOCKER),
    ("make", false, MAKE),
    ("gmake", false, MAKE),
    ("cmake", false, CMAKE),
    ("gcc", false, CPP),
    ("g++", false, CPP),
    ("clang", false, CPP),
    ("cc", true, CPP),
    ("ruby", false, RUBY),
    ("rails", false, RUBY),
    ("bundle", false, RUBY),
    ("rake", false, RUBY),
    ("php", false, PHP),
    ("composer", false, PHP),
    ("lua", false, LUA),
    ("nix", false, NIX),
    ("tmux", false, TMUX),
    ("ssh", false, SSH),
    ("scp", false, SSH),
    ("sftp", false, SSH),
    ("bash", false, BASH),
    ("zsh", false, ZSH),
    ("fish", false, FISH),
    ("emacs", false, EMACS),
    ("nano", false, NANO),
    ("code", true, VSCODE),
    ("codium", false, VSCODE),
    ("psql", false, POSTGRES),
    ("postgres", false, POSTGRES),
    ("mysql", false, MYSQL),
    ("redis", false, REDIS),
    ("sqlite", false, SQLITE),
    ("elm", true, ELM),
    ("elixir", false, ELIXIR),
    ("mix", true, ELIXIR),
    ("erlang", false, ERLANG),
    ("ghc", true, HASKELL),
    ("cabal", true, HASKELL),
    ("stack", true, HASKELL),
    ("clojure", false, CLOJURE),
    ("clj", true, CLOJURE),
    ("dart", false, DART),
    ("flutter", false, FLUTTER),
    ("swift", false, SWIFT),
    ("zig", true, ZIG),
    ("nim", true, NIM),
    ("ocaml", false, OCAML),
    ("perl", false, PERL),
    ("julia", false, JULIA),
    ("crystal", false, CRYSTAL),
    ("tsc", true, TYPESCRIPT),
    ("vue", false, VUE),
    ("svelte", false, SVELTE),
    ("react-scripts", false, REACT),
    ("godot", false, GODOT),
    ("blender", false, BLENDER),
];

/// Normalise a process name to a lookup key: drop the directory, a `.exe`
/// suffix and a trailing version (`python3.12`, `php8.2`, `gcc-13`).
pub fn program_key(program: &str) -> String {
    let base = program.trim();
    let base = base.rsplit('/').next().unwrap_or(base);
    let lower = base.to_ascii_lowercase();
    let lower = lower.strip_suffix(".exe").unwrap_or(&lower).to_string();
    let trimmed = lower.trim_end_matches(|c: char| c.is_ascii_digit() || c == '.' || c == '-');
    if trimmed.is_empty() {
        lower
    } else {
        trimmed.to_string()
    }
}

/// Nerd Font glyph for a program, if one is known.
pub fn program_glyph(program: &str) -> Option<char> {
    let key = program_key(program);
    if key.is_empty() {
        return None;
    }
    ICON_RULES
        .iter()
        .find(|(rule_key, exact, _)| {
            if *exact {
                key == *rule_key
            } else {
                key.starts_with(*rule_key)
            }
        })
        .map(|(_, _, glyph)| *glyph)
}

/// The faint mark painted behind a job's process name.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum JobMark {
    /// A Nerd Font program logo.
    Glyph(char),
    /// A one-letter monogram for a program without a logo.
    Monogram(char),
    /// No usable program name: the job status glyph.
    Status(char),
}

impl JobMark {
    pub fn text(self) -> char {
        match self {
            Self::Glyph(text) | Self::Monogram(text) | Self::Status(text) => text,
        }
    }

    pub fn uses_nerd_font(self) -> bool {
        matches!(self, Self::Glyph(_))
    }
}

/// Resolve a program mark without a job status. Editor cards use this: a
/// known editor gets its logo, anything else its initial.
pub fn program_mark(program: &str, glyphs: bool) -> JobMark {
    if glyphs {
        if let Some(glyph) = program_glyph(program) {
            return JobMark::Glyph(glyph);
        }
    }
    if let Some(first) = program.trim().chars().find(|c| c.is_alphanumeric()) {
        return JobMark::Monogram(first.to_ascii_uppercase());
    }
    JobMark::Status('●')
}

/// Resolve a job's background mark. Known programs get their logo, other
/// programs get their initial, and a job with no process name falls back to
/// the status glyph. Pass `glyphs = false` when no Nerd Font is installed;
/// the private-use codepoints would otherwise render as boxes.
pub fn job_mark(job: &JobView, glyphs: bool) -> JobMark {
    if glyphs {
        if let Some(glyph) = program_glyph(&job.process) {
            return JobMark::Glyph(glyph);
        }
    }
    if let Some(first) = job.process.trim().chars().find(|c| c.is_alphanumeric()) {
        return JobMark::Monogram(first.to_ascii_uppercase());
    }
    JobMark::Status(status_glyph(job))
}

/// Nerd Font glyph for a now-playing provider key, if one is known.
///
/// Provider keys come from `music-core` (`spotify`, `firefox`, `chromium`, ...).
/// Unknown providers fall back to a monogram in [`provider_mark`].
pub fn provider_glyph(key: &str) -> Option<char> {
    match key {
        "spotify" => Some(SPOTIFY),
        "firefox" => Some(FIREFOX),
        "chromium" | "chrome" => Some(CHROME),
        _ => None,
    }
}

/// Resolve the faint mark painted behind a now-playing card's text.
pub fn provider_mark(key: &str, glyphs: bool) -> JobMark {
    if glyphs {
        if let Some(glyph) = provider_glyph(key) {
            return JobMark::Glyph(glyph);
        }
    }
    if let Some(first) = key.trim().chars().find(|c| c.is_alphanumeric()) {
        return JobMark::Monogram(first.to_ascii_uppercase());
    }
    JobMark::Status('●')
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

    fn job(process: &str) -> JobView {
        JobView {
            process: process.to_string(),
            command: String::new(),
            state: widget_core::JobState::Running,
            pid: None,
            started: None,
            elapsed: None,
            exit_code: None,
            progress: None,
            details: widget_core::Details::default(),
            output: Vec::new(),
        }
    }

    #[test]
    fn provider_marks_use_known_logos_then_monograms() {
        assert_eq!(provider_glyph("spotify"), Some(SPOTIFY));
        assert_eq!(provider_mark("spotify", true), JobMark::Glyph(SPOTIFY));
        assert_eq!(provider_mark("spotify", false), JobMark::Monogram('S'));
        assert_eq!(provider_mark("mpv", true), JobMark::Monogram('M'));
        assert_eq!(provider_mark("", true), JobMark::Status('●'));
    }

    #[test]
    fn process_names_normalise_to_one_key() {
        assert_eq!(program_key("/usr/bin/Python3.12"), "python");
        assert_eq!(program_key("php8.2.exe"), "php");
        assert_eq!(program_key("gcc-13"), "gcc");
        assert_eq!(program_key("g++"), "g++");
        assert_eq!(program_key("cargo"), "cargo");
        assert_eq!(program_key("   "), "");
    }

    #[test]
    fn common_programs_get_their_own_icon() {
        assert_eq!(program_glyph("python3.12"), Some(PYTHON));
        assert_eq!(program_glyph("pip3"), Some(PYTHON));
        assert_eq!(program_glyph("cargo"), Some(RUST));
        assert_eq!(program_glyph("cargo-nextest"), Some(RUST));
        assert_eq!(program_glyph("nvim"), Some(NEOVIM));
        assert_eq!(program_glyph("vim"), Some(VIM));
        assert_ne!(program_glyph("vim"), program_glyph("nvim"));
        assert_eq!(program_glyph("bundle"), Some(RUBY));
        assert_eq!(program_glyph("bun"), Some(BUN));
        assert_eq!(program_glyph("hx"), None);
        assert_eq!(program_glyph("helix"), None);
        assert_eq!(program_glyph("htop"), None);
    }

    #[test]
    fn job_mark_prefers_the_logo_then_the_monogram() {
        assert_eq!(job_mark(&job("python3"), true), JobMark::Glyph(PYTHON));
        assert_eq!(job_mark(&job("python3"), false), JobMark::Monogram('P'));
        assert_eq!(job_mark(&job("helix"), true), JobMark::Monogram('H'));
        assert_eq!(job_mark(&job("hx"), true), JobMark::Monogram('H'));
        assert_eq!(job_mark(&job("htop"), true), JobMark::Monogram('H'));

        let mut exited = job("");
        exited.state = widget_core::JobState::Exited;
        exited.exit_code = Some(0);
        assert_eq!(job_mark(&exited, true), JobMark::Status('✓'));
    }
}
