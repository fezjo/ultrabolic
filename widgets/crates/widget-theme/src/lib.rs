//! System theme detection for the GTK frontends.
//!
//! GTK exposes the current theme through `GtkSettings`; GNOME/GTK desktops also
//! publish `org.gnome.desktop.interface color-scheme`. Both are watched, with a
//! slow poll as a fallback for desktops that do not emit a change.

use std::cell::RefCell;
use std::rc::Rc;
use std::time::Duration;

use gtk4::gio;
use gtk4::gio::prelude::*;
use gtk4::glib;

pub use widget_design::Theme;

pub fn forced() -> Option<Theme> {
    match std::env::var("WIDGET_THEME").ok()?.to_lowercase().as_str() {
        "dark" => Some(Theme::Dark),
        "light" => Some(Theme::Light),
        _ => None,
    }
}

pub fn current() -> Theme {
    forced().or_else(gsettings_theme).unwrap_or_else(gtk_theme)
}

fn gsettings_theme() -> Option<Theme> {
    let source = gio::SettingsSchemaSource::default()?;
    let schema = source.lookup("org.gnome.desktop.interface", true)?;
    let settings = gio::Settings::new_full(&schema, None::<&gio::SettingsBackend>, None);
    match settings.string("color-scheme").as_str() {
        "prefer-dark" => Some(Theme::Dark),
        "prefer-light" => Some(Theme::Light),
        _ => None,
    }
}

fn gtk_theme() -> Theme {
    if let Some(settings) = gtk4::Settings::default() {
        if settings.is_gtk_application_prefer_dark_theme() {
            return Theme::Dark;
        }
        if let Some(name) = settings.gtk_theme_name() {
            let name = name.to_lowercase();
            if name.contains("dark") {
                return Theme::Dark;
            }
            if name.contains("light") {
                return Theme::Light;
            }
        }
    }
    Theme::Dark
}

/// Call `callback` once with the current theme, then whenever it changes.
pub fn watch<F>(callback: F)
where
    F: Fn(Theme) + 'static,
{
    watch_seeded(current(), callback, true);
}

/// Register `callback` for theme changes when the caller has already applied
/// `initial`. Passing the detected theme avoids a second settings query and a
/// redundant first render during startup.
pub fn watch_seeded<F>(initial: Theme, callback: F, call_now: bool)
where
    F: Fn(Theme) + 'static,
{
    let callback = Rc::new(callback);
    let last = Rc::new(RefCell::new(initial));
    if call_now {
        callback(*last.borrow());
    }

    // An explicit override is static: do not follow the desktop.
    if forced().is_some() {
        return;
    }

    let notify: Rc<dyn Fn()> = {
        let callback = callback.clone();
        let last = last.clone();
        Rc::new(move || {
            let theme = current();
            if *last.borrow() != theme {
                *last.borrow_mut() = theme;
                callback(theme);
            }
        })
    };

    if let Some(settings) = gtk4::Settings::default() {
        for property in ["gtk-application-prefer-dark-theme", "gtk-theme-name"] {
            let notify = notify.clone();
            settings.connect_notify_local(Some(property), move |_, _| notify());
        }
    }

    if let Some(source) = gio::SettingsSchemaSource::default() {
        if let Some(schema) = source.lookup("org.gnome.desktop.interface", true) {
            let settings = gio::Settings::new_full(&schema, None::<&gio::SettingsBackend>, None);
            let notify = notify.clone();
            settings.connect_changed(Some("color-scheme"), move |_, _| notify());
        }
    }

    // Fallback for desktops that do not emit a settings signal.
    glib::timeout_add_local(Duration::from_secs(2), move || {
        notify();
        glib::ControlFlow::Continue
    });
}
