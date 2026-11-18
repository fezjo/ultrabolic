//! Album-art resolution, caching and procedural fallback art.
//!
//! MPRIS only publishes a URL. `file://` URLs are used in place; `http://` and
//! `https://` URLs are downloaded once into
//! `$XDG_CACHE_HOME/ultrabolic/widgets` and named with
//! [`music_core::artwork_cache_key`]. The cache never stores partial files: the
//! body is written to a temporary name and renamed into place.
//!
//! A track with no artwork (or an unreachable one) gets a generated gradient
//! with a music note. The generated texture is built from the same accent and
//! seed as the track, so every demo track and every offline card looks
//! intentional instead of showing an empty square.

use std::f64::consts::PI;
use std::fs;
use std::path::{Path, PathBuf};
use std::time::Duration;

use gtk::prelude::*;
use gtk::{cairo, gdk, glib};
use gtk4 as gtk;
use music_core::artwork_cache_key;
use widget_design::Color;

const USER_AGENT: &str = "ultrabolic-widget/0.1";
const DOWNLOAD_LIMIT: u64 = 8 * 1024 * 1024;
const TIMEOUT: Duration = Duration::from_secs(8);
const FALLBACK_SIZE: i32 = 160;

/// Directory used for downloaded album art.
pub fn cache_root() -> PathBuf {
    let base = std::env::var_os("XDG_CACHE_HOME")
        .map(PathBuf::from)
        .or_else(|| std::env::var_os("HOME").map(|home| PathBuf::from(home).join(".cache")))
        .unwrap_or_else(std::env::temp_dir);
    base.join("ultrabolic").join("widgets")
}

/// Turn a `file://` URL into a local path. Returns `None` for other schemes.
pub fn file_url_path(url: &str) -> Option<PathBuf> {
    let rest = url
        .strip_prefix("file://")
        .or_else(|| url.strip_prefix("file:"))?;
    let rest = rest.strip_prefix("//").unwrap_or(rest);
    let path = if rest.starts_with('/') {
        rest.to_string()
    } else if let Some(local) = rest.strip_prefix("localhost/") {
        format!("/{local}")
    } else if rest.is_empty() {
        return None;
    } else {
        // A non-local file URL names a host; keep the UNC-style path so the
        // lookup fails cleanly instead of reading a relative file.
        format!("//{rest}")
    };
    Some(PathBuf::from(percent_decode(&path)))
}

fn percent_decode(value: &str) -> String {
    let bytes = value.as_bytes();
    let mut decoded = Vec::with_capacity(bytes.len());
    let mut index = 0;
    while index < bytes.len() {
        if bytes[index] == b'%' && index + 2 < bytes.len() {
            let high = hex_value(bytes[index + 1]);
            let low = hex_value(bytes[index + 2]);
            if let (Some(high), Some(low)) = (high, low) {
                decoded.push(high * 16 + low);
                index += 3;
                continue;
            }
        }
        decoded.push(bytes[index]);
        index += 1;
    }
    String::from_utf8_lossy(&decoded).into_owned()
}

fn hex_value(byte: u8) -> Option<u8> {
    match byte {
        b'0'..=b'9' => Some(byte - b'0'),
        b'a'..=b'f' => Some(byte - b'a' + 10),
        b'A'..=b'F' => Some(byte - b'A' + 10),
        _ => None,
    }
}

/// Resolve a URL to a local image path. `file://` paths are checked directly;
/// HTTP(S) URLs are served from the cache or downloaded.
pub fn resolve(url: &str) -> Option<PathBuf> {
    if let Some(path) = file_url_path(url) {
        return path.is_file().then_some(path);
    }

    let lower = url.to_ascii_lowercase();
    if !(lower.starts_with("http://") || lower.starts_with("https://")) {
        return None;
    }

    let directory = cache_root();
    let key = artwork_cache_key(url);
    if let Some(cached) = find_cached(&directory, &key) {
        return Some(cached);
    }

    let (bytes, content_type) = download(url)?;
    if bytes.is_empty() || bytes.len() as u64 > DOWNLOAD_LIMIT {
        return None;
    }
    let extension = sniff_extension(&bytes)
        .or_else(|| extension_from_content_type(&content_type))
        .or_else(|| extension_from_url(url))
        .unwrap_or("img");

    if fs::create_dir_all(&directory).is_err() {
        return None;
    }
    let final_path = directory.join(format!("{key}.{extension}"));
    let stamp = std::time::SystemTime::now()
        .duration_since(std::time::UNIX_EPOCH)
        .map(|duration| duration.as_nanos())
        .unwrap_or_default();
    let temporary = directory.join(format!("{key}.{}.{stamp}.tmp", std::process::id()));
    if fs::write(&temporary, &bytes).is_err() {
        let _ = fs::remove_file(&temporary);
        return None;
    }
    if fs::rename(&temporary, &final_path).is_err() {
        let _ = fs::remove_file(&temporary);
        return None;
    }
    Some(final_path)
}

fn find_cached(directory: &Path, key: &str) -> Option<PathBuf> {
    let entries = fs::read_dir(directory).ok()?;
    let prefix = format!("{key}.");
    for entry in entries.flatten() {
        let path = entry.path();
        let Some(name) = path.file_name().map(|name| name.to_string_lossy()) else {
            continue;
        };
        if name.starts_with(&prefix)
            && !name.ends_with(".tmp")
            && entry.metadata().map(|meta| meta.len() > 0).unwrap_or(false)
        {
            return Some(path);
        }
    }
    None
}

fn download(url: &str) -> Option<(Vec<u8>, String)> {
    let config = ureq::Agent::config_builder()
        .timeout_global(Some(TIMEOUT))
        .user_agent(USER_AGENT)
        .build();
    let agent: ureq::Agent = config.into();

    let mut response = agent.get(url).call().ok()?;
    let content_type = response
        .headers()
        .get("content-type")
        .and_then(|value| value.to_str().ok())
        .unwrap_or_default()
        .to_string();
    let bytes = response
        .body_mut()
        .with_config()
        .limit(DOWNLOAD_LIMIT + 1)
        .read_to_vec()
        .ok()?;
    Some((bytes, content_type))
}

fn sniff_extension(bytes: &[u8]) -> Option<&'static str> {
    if bytes.starts_with(b"\x89PNG\r\n\x1a\n") {
        Some("png")
    } else if bytes.starts_with(b"\xff\xd8\xff") {
        Some("jpg")
    } else if bytes.len() >= 12 && &bytes[0..4] == b"RIFF" && &bytes[8..12] == b"WEBP" {
        Some("webp")
    } else if bytes.starts_with(b"GIF87a") || bytes.starts_with(b"GIF89a") {
        Some("gif")
    } else if bytes.starts_with(b"BM") {
        Some("bmp")
    } else if bytes.len() >= 12 && &bytes[4..8] == b"ftyp" {
        let brand = &bytes[8..12];
        if brand == b"avif" || brand == b"avis" {
            Some("avif")
        } else {
            None
        }
    } else {
        None
    }
}

fn extension_from_content_type(content_type: &str) -> Option<&'static str> {
    let mime = content_type
        .split(';')
        .next()
        .unwrap_or_default()
        .trim()
        .to_ascii_lowercase();
    match mime.as_str() {
        "image/png" => Some("png"),
        "image/jpeg" | "image/jpg" => Some("jpg"),
        "image/webp" => Some("webp"),
        "image/gif" => Some("gif"),
        "image/bmp" => Some("bmp"),
        "image/avif" => Some("avif"),
        _ => None,
    }
}

fn extension_from_url(url: &str) -> Option<&'static str> {
    let path = url
        .split(['?', '#'])
        .next()
        .unwrap_or_default()
        .rsplit('/')
        .next()
        .unwrap_or_default();
    let extension = path.rsplit_once('.')?.1.to_ascii_lowercase();
    match extension.as_str() {
        "png" => Some("png"),
        "jpg" | "jpeg" => Some("jpg"),
        "webp" => Some("webp"),
        "gif" => Some("gif"),
        "bmp" => Some("bmp"),
        "avif" => Some("avif"),
        _ => None,
    }
}

/// Paint a deterministic fallback cover.
///
/// The seed hashes to a hue, so a track change is visible even when the player
/// publishes no art. The accent tints the top of the gradient; the note and
/// rings stay light in both themes.
pub fn fallback_texture(seed: &str, accent: Color) -> gdk::Texture {
    let (size, rgba) = fallback_rgba(seed, accent);
    let bytes = glib::Bytes::from_owned(rgba);
    gdk::MemoryTexture::new(
        size,
        size,
        gdk::MemoryFormat::R8g8b8a8,
        &bytes,
        size as usize * 4,
    )
    .upcast()
}

fn fallback_rgba(seed: &str, accent: Color) -> (i32, Vec<u8>) {
    let size = FALLBACK_SIZE;
    let mut surface =
        cairo::ImageSurface::create(cairo::Format::Rgb24, size, size).expect("cairo RGB surface");
    {
        let context = cairo::Context::new(&surface).expect("cairo context");
        let hash = seed_hash(seed);
        let hue = (hash % 360) as f64;
        let top = mix(accent, hsl_to_rgb(hue, 0.58, 0.48), 0.55);
        let bottom = hsl_to_rgb((hue + 38.0) % 360.0, 0.55, 0.10);

        let gradient = cairo::LinearGradient::new(0.0, 0.0, f64::from(size), f64::from(size));
        gradient.add_color_stop_rgb(0.0, top.0, top.1, top.2);
        gradient.add_color_stop_rgb(1.0, bottom.0, bottom.1, bottom.2);
        context.set_source(&gradient).expect("gradient source");
        let _ = context.paint();

        let center = f64::from(size) / 2.0;
        for radius in [0.36, 0.47, 0.58] {
            let radius = f64::from(size) * radius;
            context.new_path();
            context.set_source_rgba(1.0, 1.0, 1.0, 0.09);
            context.set_line_width(1.4);
            context.arc(center, center, radius, 0.0, 2.0 * PI);
            let _ = context.stroke();
        }

        draw_record(&context, f64::from(size), accent);
    }
    surface.flush();

    let width = surface.width() as usize;
    let height = surface.height() as usize;
    let stride = surface.stride() as usize;
    let data = surface.data().expect("cairo surface data");
    let mut rgba = vec![0u8; width * height * 4];
    for y in 0..height {
        for x in 0..width {
            let source = y * stride + x * 4;
            let target = (y * width + x) * 4;
            // Cairo's RGB24 is B, G, R, X in memory on little-endian hosts.
            let (red, green, blue) = if cfg!(target_endian = "little") {
                (data[source + 2], data[source + 1], data[source])
            } else {
                (data[source + 1], data[source + 2], data[source + 3])
            };
            rgba[target] = red;
            rgba[target + 1] = green;
            rgba[target + 2] = blue;
            rgba[target + 3] = 255;
        }
    }
    (size, rgba)
}

fn draw_record(context: &cairo::Context, size: f64, accent: Color) {
    let center = size / 2.0;
    let radius = size * 0.335;

    // A soft dark disc separates the record from the gradient.
    context.new_path();
    context.set_source_rgba(0.0, 0.0, 0.0, 0.22);
    context.arc(center, center, radius, 0.0, 2.0 * PI);
    let _ = context.fill();

    context.set_line_width((size * 0.008).max(1.0));
    for scale in [0.94, 0.82, 0.70, 0.58] {
        context.new_path();
        context.set_source_rgba(1.0, 1.0, 1.0, 0.16);
        context.arc(center, center, radius * scale, 0.0, 2.0 * PI);
        let _ = context.stroke();
    }

    // A highlight arc keeps the disc from reading as a flat circle.
    context.new_path();
    context.set_source_rgba(1.0, 1.0, 1.0, 0.25);
    context.set_line_width((size * 0.012).max(1.5));
    context.arc(center, center, radius * 1.01, 1.12 * PI, 1.38 * PI);
    let _ = context.stroke();

    // The label uses the provider accent, with a small spindle hole.
    context.new_path();
    context.set_source_rgba(accent.r, accent.g, accent.b, 0.92);
    context.arc(center, center, radius * 0.30, 0.0, 2.0 * PI);
    let _ = context.fill();

    context.new_path();
    context.set_source_rgba(0.03, 0.05, 0.04, 0.85);
    context.arc(center, center, radius * 0.055, 0.0, 2.0 * PI);
    let _ = context.fill();
}

fn seed_hash(seed: &str) -> u32 {
    let mut hash = 2_166_136_261u32;
    for byte in seed.as_bytes() {
        hash ^= u32::from(*byte);
        hash = hash.wrapping_mul(16_777_619);
    }
    hash
}

fn mix(left: Color, right: (f64, f64, f64), amount: f64) -> (f64, f64, f64) {
    let amount = amount.clamp(0.0, 1.0);
    (
        left.r + (right.0 - left.r) * amount,
        left.g + (right.1 - left.g) * amount,
        left.b + (right.2 - left.b) * amount,
    )
}

fn hsl_to_rgb(hue: f64, saturation: f64, lightness: f64) -> (f64, f64, f64) {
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
    (r1 + m, g1 + m, b1 + m)
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn file_urls_decode_to_paths() {
        assert_eq!(
            file_url_path("file:///tmp/a%20b.png"),
            Some(PathBuf::from("/tmp/a b.png"))
        );
        assert_eq!(
            file_url_path("file://localhost/tmp/a.png"),
            Some(PathBuf::from("/tmp/a.png"))
        );
        assert_eq!(file_url_path("https://example.com/a.png"), None);
    }

    #[test]
    fn image_extensions_are_sniffed_from_content() {
        assert_eq!(sniff_extension(b"\x89PNG\r\n\x1a\nrest"), Some("png"));
        assert_eq!(sniff_extension(b"\xff\xd8\xffrest"), Some("jpg"));
        assert_eq!(sniff_extension(b"RIFF0000WEBPrest"), Some("webp"));
        assert_eq!(sniff_extension(b"nope"), None);
    }

    #[test]
    fn content_types_map_to_extensions() {
        assert_eq!(
            extension_from_content_type("image/jpeg; charset=binary"),
            Some("jpg")
        );
        assert_eq!(extension_from_content_type("text/html"), None);
    }

    #[test]
    fn fallback_art_paints_opaque_and_seed_dependent_pixels() {
        let (size, first) = fallback_rgba("demo:0", Color::rgb(29, 185, 84));
        let (_, second) = fallback_rgba("demo:1", Color::rgb(29, 185, 84));
        assert_eq!(first.len(), (size * size * 4) as usize);
        assert!(first.chunks_exact(4).all(|pixel| pixel[3] == 255));
        // The record label and grooves must actually be painted.
        assert!(first
            .chunks_exact(4)
            .any(|pixel| pixel[0] > 120 || pixel[1] > 120 || pixel[2] > 120));
        // A different track seed must produce a different cover.
        assert_ne!(first, second);
    }
}
