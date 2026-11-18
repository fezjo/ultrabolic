//! Neutral card for the case where no terminal or job state is available.

use gtk::prelude::*;
use gtk4 as gtk;

use crate::style::Theme;

pub struct PlaceholderCard {
    root: gtk::Box,
    message: gtk::Label,
}

impl PlaceholderCard {
    pub fn new() -> Self {
        let root = gtk::Box::new(gtk::Orientation::Vertical, 0);
        root.add_css_class("card");
        let area = gtk::Box::new(gtk::Orientation::Vertical, 0);
        area.add_css_class("accent-area");
        area.set_hexpand(true);
        area.set_vexpand(true);
        area.set_valign(gtk::Align::Center);
        let message = gtk::Label::new(None);
        message.add_css_class("placeholder");
        message.set_xalign(0.5);
        message.set_justify(gtk::Justification::Center);
        message.set_wrap(true);
        message.set_wrap_mode(gtk::pango::WrapMode::Char);
        area.append(&message);
        root.append(&area);
        Self { root, message }
    }

    pub fn root(&self) -> &gtk::Box {
        &self.root
    }

    pub fn update(&self, message: &str, _theme: &Theme) {
        self.message.set_text(message);
    }
}
