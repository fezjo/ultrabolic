//! Size-relative metrics for the now-playing card.
//!
//! The base design is 200x150, the size the compositor rule uses for the card.
//! Everything derives from the actual logical window size, so the same widget
//! works in a smaller or larger slot without a separate compact layout.

#[derive(Debug, Clone, Copy)]
pub struct MusicMetrics {
    pub width: f64,
    pub height: f64,
    pub unit: f64,
}

impl MusicMetrics {
    pub fn for_size(width: f64, height: f64) -> Self {
        let width = width.max(1.0);
        let height = height.max(1.0);
        Self {
            width,
            height,
            unit: (width / 320.0).min(height / 200.0).clamp(0.35, 4.0),
        }
    }

    pub fn pad(&self) -> f64 {
        (self.unit * 12.0).max(6.0)
    }

    pub fn radius(&self) -> f64 {
        (self.unit * 14.0).max(8.0)
    }

    pub fn gap(&self) -> f64 {
        (self.unit * 6.0).max(2.0)
    }

    pub fn title(&self) -> f64 {
        let ratio = if self.height < 170.0 { 0.100 } else { 0.130 };
        (self.height * ratio).max(13.0)
    }

    pub fn artist(&self) -> f64 {
        (self.height * 0.084).max(11.0)
    }

    pub fn album(&self) -> f64 {
        (self.height * 0.080).max(10.5)
    }

    pub fn time(&self) -> f64 {
        (self.height * 0.068).max(10.0)
    }

    /// Side length of the square cover.
    pub fn art(&self) -> f64 {
        let ratio = if self.height < 170.0 { 0.280 } else { 0.320 };
        (self.height * ratio).clamp(30.0, (self.width * 0.30).max(30.0))
    }

    pub fn control(&self) -> f64 {
        let ratio = if self.height < 170.0 { 0.195 } else { 0.230 };
        (self.height * ratio).clamp(26.0, 54.0)
    }

    pub fn play(&self) -> f64 {
        (self.control() * 1.20).min(self.height * 0.34)
    }

    pub fn icon(&self) -> f64 {
        (self.control() * 0.52).max(12.0)
    }

    pub fn play_icon(&self) -> f64 {
        (self.play() * 0.50).max(14.0)
    }

    /// Size of the faint provider mark behind the body text.
    pub fn logo(&self) -> f64 {
        (self.height * 0.42).clamp(34.0, 100.0)
    }

    pub fn progress_height(&self) -> f64 {
        (self.height * 0.018).max(2.0)
    }

    pub fn band_pad(&self) -> f64 {
        (self.unit * 3.5).max(2.5)
    }

    pub fn detail(&self) -> f64 {
        (self.height * 0.060).max(10.0)
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn metrics_follow_the_allocated_size() {
        let small = MusicMetrics::for_size(320.0, 200.0);
        let large = MusicMetrics::for_size(640.0, 400.0);
        assert!(large.title() > small.title());
        assert!(large.art() > small.art());
        assert!(large.pad() > small.pad());
    }

    #[test]
    fn art_and_controls_stay_inside_a_narrow_slot() {
        let metrics = MusicMetrics::for_size(200.0, 140.0);
        assert!(metrics.art() <= metrics.width * 0.34 + 0.001);
        assert!(metrics.control() <= metrics.height * 0.40);
    }
}
