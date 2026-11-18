//! CSS generated from the size-relative music metrics.
//!
//! GTK carries the type sizes; the card structure is ordinary GTK widgets. The
//! stylesheet is rebuilt when the allocated size, theme or accent changes, so
//! the card follows the slot the way the terminal card does.
//!
//! The light theme is deliberately not the terminal light band on a saturated
//! accent. The card is a tinted surface with dark ink and a near-white band;
//! the full accent is reserved for the play button and progress fill so a
//! bright provider colour still has somewhere to be useful.

use widget_design::{Color, Theme as DesignTheme, DARK, LIGHT};

use crate::metrics::MusicMetrics;

/// Colours for the music card, derived from the provider accent and the desktop
/// theme. This is separate from the terminal palette because a now-playing card
/// has different contrast needs: the accent is the card surface in the dark
/// theme, but only a tint in the light theme.
#[derive(Debug, Clone, Copy)]
pub struct MusicPalette {
    pub surface: Color,
    pub text: Color,
    pub text_muted: Color,
    pub text_soft: Color,
    pub band_bg: Color,
    pub band_text: Color,
    pub band_muted: Color,
    pub progress_track: Color,
    pub hover_bg: Color,
    pub art_bg: Color,
    pub ghost: Color,
    pub play_bg: Color,
    pub play_fg: Color,
    pub border: Color,
}

pub fn palette_for(theme: DesignTheme, accent: Color) -> MusicPalette {
    match theme {
        DesignTheme::Dark => MusicPalette {
            surface: accent,
            text: DARK,
            text_muted: DARK.with_alpha(0.74),
            text_soft: DARK.with_alpha(0.68),
            band_bg: DARK,
            band_text: accent,
            band_muted: LIGHT.with_alpha(0.55),
            progress_track: LIGHT.with_alpha(0.14),
            hover_bg: LIGHT.with_alpha(0.06),
            art_bg: DARK.with_alpha(0.18),
            ghost: DARK.with_alpha(0.10),
            play_bg: accent,
            play_fg: DARK,
            border: Color::rgba(0.0, 0.0, 0.0, 0.0),
        },
        DesignTheme::Light => {
            let text = Color::rgb(18, 27, 22);
            MusicPalette {
                surface: blend(accent, LIGHT, 0.64),
                text,
                text_muted: text.with_alpha(0.68),
                text_soft: text.with_alpha(0.62),
                band_bg: blend(accent, LIGHT, 0.93),
                band_text: text,
                band_muted: text.with_alpha(0.55),
                progress_track: text.with_alpha(0.12),
                hover_bg: text.with_alpha(0.06),
                art_bg: text.with_alpha(0.08),
                ghost: text.with_alpha(0.13),
                play_bg: accent,
                play_fg: LIGHT,
                border: text.with_alpha(0.10),
            }
        }
    }
}

pub(crate) fn blend(left: Color, right: Color, amount: f64) -> Color {
    let amount = amount.clamp(0.0, 1.0);
    Color::rgba(
        left.r + (right.r - left.r) * amount,
        left.g + (right.g - left.g) * amount,
        left.b + (right.b - left.b) * amount,
        1.0,
    )
}

pub struct Theme {
    pub accent: Color,
    pub palette: MusicPalette,
    pub metrics: MusicMetrics,
    pub title_size: f64,
    pub artist_size: f64,
    pub album_size: f64,
    pub time_size: f64,
    pub control_size: f64,
    pub play_size: f64,
    pub icon_size: f64,
    pub play_icon_size: f64,
    pub detail_size: f64,
    pub art_size: f64,
    pub ghost_size: f64,
    /// Width available to the title/artist block in the live slot.
    pub text_width: f64,
}

fn px(value: f64) -> String {
    format!("{:.1}px", value.max(1.0))
}

fn shade(color: Color, amount: f64) -> Color {
    let adjust = |channel: f64| {
        if amount >= 0.0 {
            channel + (1.0 - channel) * amount
        } else {
            channel * (1.0 + amount)
        }
        .clamp(0.0, 1.0)
    };
    Color::rgba(adjust(color.r), adjust(color.g), adjust(color.b), color.a)
}

impl Theme {
    pub fn css(&self) -> String {
        let m = self.metrics;
        let p = self.palette;
        let play_bg = p.play_bg.css();
        let play_hover = shade(p.play_bg, 0.12).css();
        let play_active = shade(p.play_bg, -0.10).css();
        let surface = p.surface.css();
        let text = p.text.css();
        let text_muted = p.text_muted.css();
        let text_soft = p.text_soft.css();
        let band_bg = p.band_bg.css();
        let band_text = p.band_text.css();
        let band_muted = p.band_muted.css();
        let hover_bg = p.hover_bg.css();
        let art_bg = p.art_bg.css();
        let play_fg = p.play_fg.css();
        let border = p.border.css();

        let radius = px(m.radius());
        let pad = px(m.pad());
        let title = px(self.title_size);
        let artist = px(self.artist_size);
        let album = px(self.album_size);
        let time = px(self.time_size);
        let control = px(self.control_size);
        let control_radius = px(self.control_size / 2.0);
        let play = px(self.play_size);
        let play_radius = px(self.play_size / 2.0);
        let band_pad = px(m.band_pad());
        let band_bottom = px(m.band_pad());
        let detail = px(self.detail_size);
        let art_radius = px(m.radius() * 0.55);
        let body_top = px(m.gap() * 0.8);
        let body_bottom = px(m.gap() * 0.6);
        let controls_gap = px(m.gap() * 0.5);
        let progress_gap = px(m.gap() * 0.8);
        let volume_button = px((self.detail_size * 2.2).max(22.0));

        format!(
            r#"
window.music-window {{
    background-color: rgba(0, 0, 0, 0);
}}
.card {{
    background-color: {surface};
    background-clip: padding-box;
    border: 1px solid {border};
    border-radius: {radius};
}}
.music-body {{
    padding: {body_top} {pad} {body_bottom} {pad};
}}
.art-frame {{
    background-color: {art_bg};
    border-radius: {art_radius};
}}
.title {{
    font-family: sans-serif;
    font-size: {title};
    font-weight: 700;
    line-height: normal;
    color: {text};
}}
.artist {{
    font-family: sans-serif;
    font-size: {artist};
    font-weight: 700;
    line-height: normal;
    color: {text_muted};
}}
.album {{
    font-family: sans-serif;
    font-size: {album};
    font-weight: 600;
    line-height: normal;
    color: {text_soft};
}}
.band {{
    background-color: {band_bg};
    padding: {band_pad} {pad} {band_bottom} {pad};
    border-bottom-left-radius: {radius};
    border-bottom-right-radius: {radius};
}}
.time {{
    font-family: monospace;
    font-size: {time};
    font-weight: 800;
    color: {band_text};
}}
.media-button {{
    min-width: {control};
    min-height: {control};
    padding: 0;
    border: none;
    border-radius: {control_radius};
    background-color: rgba(0, 0, 0, 0);
    box-shadow: none;
    color: {band_text};
}}
.media-button:hover {{
    background-color: {hover_bg};
}}
.media-button:active {{
    background-color: {hover_bg};
}}
.media-button:disabled {{
    opacity: 0.32;
}}
.play-button {{
    min-width: {play};
    min-height: {play};
    border-radius: {play_radius};
    background-color: {play_bg};
    color: {play_fg};
}}
.play-button:hover {{
    background-color: {play_hover};
}}
.play-button:active {{
    background-color: {play_active};
}}
.play-button:disabled {{
    background-color: {hover_bg};
    color: {band_muted};
}}
.controls {{
    margin-top: {controls_gap};
}}
.progress-row {{
    margin-top: {progress_gap};
}}
.volume-open {{
    min-width: {volume_button};
    min-height: {volume_button};
    padding: 0;
    border: none;
    background-color: rgba(0, 0, 0, 0);
    box-shadow: none;
    border-radius: {volume_button};
    color: {band_muted};
}}
.volume-open:hover,
.volume-open:checked {{
    background-color: {hover_bg};
}}
.volume-open button {{
    min-width: {volume_button};
    min-height: {volume_button};
    padding: 0;
    border: none;
    background-color: rgba(0, 0, 0, 0);
    box-shadow: none;
    border-radius: {volume_button};
    color: {band_muted};
}}
.volume-open button:hover,
.volume-open button:checked {{
    background-color: {hover_bg};
}}
.volume-open:disabled {{
    opacity: 0.4;
}}
.volume-popover > contents {{
    background-color: {band_bg};
    color: {band_text};
    border: 1px solid {border};
    border-radius: 8px;
    padding: 6px 8px;
}}
.volume-popover .volume-value {{
    font-family: monospace;
    font-size: {detail};
    font-weight: 700;
    color: {band_text};
}}
.volume-icon {{
    color: {band_muted};
}}
.volume-mute {{
    min-width: {volume_button};
    min-height: {volume_button};
    padding: 0;
    border: none;
    background-color: rgba(0, 0, 0, 0);
    box-shadow: none;
    border-radius: {volume_button};
    color: {band_muted};
}}
.volume-mute:hover {{
    background-color: {hover_bg};
}}
.volume-mute:disabled {{
    opacity: 0.4;
}}
"#
        )
    }
}
