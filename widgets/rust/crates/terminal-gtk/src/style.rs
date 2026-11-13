//! CSS generated from the design metrics.
//!
//! GTK CSS carries the type sizes; layout is made of ordinary GTK widgets. The
//! stylesheet is rebuilt whenever the allocated window size changes so the card
//! follows the slot instead of the other way round.

use widget_design::{Color, Metrics, Palette};

pub struct Theme {
    pub accent: Color,
    pub metrics: Metrics,
    pub process_size: f64,
    pub shell_name_size: f64,
    pub shell_path_size: f64,
    pub shell_name_lines: usize,
    pub shell_path_lines: usize,
    pub subtitle_size: f64,
    pub subtitle_lines: usize,
    pub timer_size: f64,
    pub status_size: f64,
    pub detail_size: f64,
    pub label_size: f64,
    pub output_size: f64,
    pub branch_color: Color,
    pub palette: Palette,
}

fn px(value: f64) -> String {
    format!("{:.1}px", value.max(1.0))
}

impl Theme {
    pub fn css(&self) -> String {
        let m = self.metrics;
        let accent = self.accent.css();
        let surface = self.palette.surface_text.css();
        let surface_muted = self.palette.surface_muted.css();
        let band_bg = self.palette.band_bg.css();
        let band_text = self.palette.band_text(self.accent).css();
        let muted = self.palette.band_muted.css();
        let branch = self.branch_color.css();
        let symbol = self.palette.symbol.css();
        let output_text = self.palette.output_text.css();
        let output_bg = self.palette.output_bg.css();

        let radius = px(m.radius());
        let pad = px(m.pad());
        let gap = px(m.gap());
        let band_pad = px(m.band_pad());
        let status = px(self.status_size);
        let dot = px(self.status_size * 0.68);
        let status_spacing = px(self.status_size * 0.12);
        let timer_spacing = px(self.timer_size * -0.06);
        let percentage = px(m.percentage());
        let percentage_spacing = px(m.percentage() * -0.04);
        let label = px(self.label_size);
        let label_spacing = px(self.label_size * 0.12);
        let detail = px(self.detail_size);
        let output = px(self.output_size);
        let output_radius = px((m.unit * 8.0).max(4.0));
        let output_pad_v = px((m.unit * 14.0).max(6.0));
        let output_pad_h = px((m.unit * 16.0).max(7.0));
        let process = px(self.process_size);
        let process_spacing = px(self.process_size * -0.05);
        let shell_name = px(self.shell_name_size);
        let shell_name_spacing = px(self.shell_name_size * -0.05);
        let shell_path = px(self.shell_path_size);
        let shell_path_spacing = px(self.shell_path_size * -0.04);
        let shell_branch = px(m.shell_branch());
        let branch_dot = px(m.shell_branch() * 0.52);
        let shell_hint = px(m.shell_branch() * 0.72);
        let subtitle = px(self.subtitle_size);
        let shell_band_pad = px((m.band_pad() * 0.85).max(4.0));
        let timer = px(self.timer_size);

        format!(
            r#"
window.terminal-window {{
    background-color: rgba(0, 0, 0, 0);
}}
.card {{
    background-color: {accent};
    border-radius: {radius};
}}
.accent-area {{
    padding: {pad};
}}
.process {{
    font-family: sans-serif;
    font-size: {process};
    font-weight: 900;
    letter-spacing: {process_spacing};
    color: {surface};
}}
.ghost {{
    color: {symbol};
}}
.subtitle {{
    font-family: monospace;
    font-size: {subtitle};
    font-weight: 800;
    color: {surface_muted};
}}
.band {{
    background-color: {band_bg};
    color: {band_text};
    padding: {band_pad} {pad} {band_pad} {pad};
    border-bottom-left-radius: {radius};
    border-bottom-right-radius: {radius};
}}
.dot {{
    font-family: sans-serif;
    font-size: {dot};
    color: {accent};
}}
.status {{
    font-family: sans-serif;
    font-size: {status};
    font-weight: 900;
    letter-spacing: {status_spacing};
    color: {band_text};
}}
.timer {{
    font-family: monospace;
    font-size: {timer};
    font-weight: 900;
    letter-spacing: {timer_spacing};
    color: {band_text};
}}
.percent {{
    font-family: monospace;
    font-size: {percentage};
    font-weight: 900;
    letter-spacing: {percentage_spacing};
    color: {band_text};
}}
.detail-label {{
    font-family: sans-serif;
    font-size: {label};
    font-weight: 800;
    letter-spacing: {label_spacing};
    color: {muted};
}}
.detail-value {{
    font-family: monospace;
    font-size: {detail};
    font-weight: 600;
    color: {band_text};
}}
.output {{
    font-family: monospace;
    font-size: {output};
    color: {output_text};
    background-color: {output_bg};
    border-radius: {output_radius};
    padding: {output_pad_v} {output_pad_h};
}}
.shell-name {{
    font-family: sans-serif;
    font-size: {shell_name};
    font-weight: 900;
    letter-spacing: {shell_name_spacing};
    color: {surface};
}}
.shell-path {{
    font-family: monospace;
    font-size: {shell_path};
    font-weight: 800;
    letter-spacing: {shell_path_spacing};
    color: {surface};
}}
.shell-band {{
    background-color: {band_bg};
    padding: {shell_band_pad} {pad};
    border-bottom-left-radius: {radius};
    border-bottom-right-radius: {radius};
}}
.branch {{
    font-family: monospace;
    font-size: {shell_branch};
    font-weight: 800;
    color: {branch};
}}
.branch-dot {{
    font-family: sans-serif;
    font-size: {branch_dot};
    color: {branch};
}}
.shell-hint {{
    font-family: monospace;
    font-size: {shell_hint};
    color: {muted};
}}
.placeholder {{
    font-family: sans-serif;
    font-size: {status};
    font-weight: 700;
    color: {surface};
}}
.spacer {{
    min-height: {gap};
}}
"#
        )
    }
}
