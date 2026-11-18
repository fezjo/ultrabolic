//! GTK helpers shared by the Ultrabolic widget frontends.
//!
//! These modules are deliberately small and UI-agnostic where possible:
//! [`clip`] makes the compositor's slot authoritative, [`clamp`] caps a child's
//! natural width, and [`fit`] measures text with Pango so a card can shrink its
//! type instead of overflowing.
//!
//! The terminal and music frontends both need the same behaviour; keeping it in
//! one crate means a fix to the slot layout or the text fit reaches both.

pub mod clamp;
pub mod clip;
pub mod fit;
pub mod layers;
pub mod marquee;
