//! GTK4 + Cairo/Pango frontend for the terminal card.
//!
//! The card paints its whole surface in a single `Gtk::DrawingArea`. It is a
//! normal Wayland client: the compositor places and scales it like any other
//! window, and there is no compositor-specific code here.

mod card;

use std::cell::RefCell;
use std::rc::Rc;
use std::time::Duration;

use gtk4::glib;
use gtk4::prelude::*;
use gtk4::{DrawingArea, EventControllerKey, EventControllerMotion, Window};
use widget_core::{Options, Provider, ViewModel};
use widget_design::{Metrics, Theme};

const APP_ID: &str = "org.ultrabolic.TerminalWidget";
const BASE_WIDTH: i32 = 480;
const BASE_HEIGHT: i32 = 300;
const TICK_MS: u64 = 500;

struct UiState {
    provider: Provider,
    view: ViewModel,
    theme: Theme,
    hovering: bool,
    /// True when a Nerd Font is installed; otherwise the card uses monograms.
    glyphs: bool,
    /// Size to restore when the pointer leaves the expanded card.
    base_size: Option<(i32, i32)>,
}

fn main() {
    // Must be set before GTK starts. The card uses its own Cairo surface and
    // does not need the desktop portal. A cold or broken portal can add
    // seconds to startup.
    std::env::set_var("GTK_USE_PORTAL", "0");
    // The whole card is painted with Cairo already; skip the GL/Vulkan
    // renderer's context setup and first-frame wait. Explicit user choice wins.
    if std::env::var_os("GSK_RENDERER").is_none() {
        std::env::set_var("GSK_RENDERER", "cairo");
    }

    // With --dump this already printed JSON and never initialises GTK.
    let Some(options) = widget_core::run_cli() else {
        return;
    };

    // A plain `GtkWindow` skips `GApplication`'s session-bus registration. The
    // Wayland app id then comes from the program name; keep the id the
    // compositor rules and the live harness match on.
    glib::set_prgname(Some(APP_ID));
    if gtk4::init().is_err() {
        std::process::exit(1);
    }

    let window = Window::new();
    activate(&window, options);

    let main_loop = glib::MainLoop::new(None, false);
    let quit_loop = main_loop.clone();
    window.connect_destroy(move |_| quit_loop.quit());
    main_loop.run();
}

fn activate(window: &Window, options: Options) {
    install_css();

    let provider = Provider::new(options);
    let view = provider.snapshot();
    let title = card::title(&view);
    let theme = widget_theme::current();
    let state = Rc::new(RefCell::new(UiState {
        provider,
        view,
        theme,
        hovering: false,
        glyphs: true,
        base_size: None,
    }));

    let window = window.clone();
    window.set_title(Some(&title));
    window.set_decorated(false);
    window.set_resizable(true);
    window.set_default_size(BASE_WIDTH, BASE_HEIGHT);
    window.add_css_class("ultrabolic-card");

    // Some compositors map a new toplevel at its minimum size. Request the
    // card size for the first frame; relax the request after mapping so the
    // compositor can resize the window afterwards.
    window.set_size_request(BASE_WIDTH, BASE_HEIGHT);
    let map_window = window.clone();
    window.connect_map(move |_| {
        let map_window = map_window.clone();
        glib::timeout_add_local_once(Duration::from_millis(250), move || {
            map_window.set_size_request(-1, -1);
        });
    });

    let glyphs = window
        .pango_context()
        .list_families()
        .iter()
        .any(|family| family.name().as_str().contains("Nerd Font"));
    if let Ok(mut state) = state.try_borrow_mut() {
        state.glyphs = glyphs;
    }

    let area = DrawingArea::new();
    area.set_hexpand(true);
    area.set_vexpand(true);

    let draw_state = state.clone();
    area.set_draw_func(move |_, cr, width, height| {
        let state = draw_state.borrow();
        card::draw(
            cr,
            width as f64,
            height as f64,
            &state.view,
            state.hovering,
            state.theme,
            state.glyphs,
        );
    });
    window.set_child(Some(&area));

    // Follow the desktop light/dark preference and redraw on change. The
    // initial theme is already in `state`, so do not repeat the settings query
    // or queue a redundant first draw.
    let theme_state = state.clone();
    let theme_area = area.clone();
    widget_theme::watch_seeded(
        theme,
        move |theme| {
            theme_state.borrow_mut().theme = theme;
            theme_area.queue_draw();
        },
        false,
    );

    // Poll the shared provider on a GLib timeout.
    let tick_state = state.clone();
    let tick_area = area.clone();
    let tick_window = window.clone();
    glib::timeout_add_local(Duration::from_millis(TICK_MS), move || {
        let title = {
            let mut state = tick_state.borrow_mut();
            state.view = state.provider.snapshot();
            card::title(&state.view)
        };
        tick_window.set_title(Some(&title));
        tick_area.queue_draw();
        glib::ControlFlow::Continue
    });

    // Grow on hover and restore on leave. `set_default_size` is the API that
    // asks the toplevel for a new size without pinning a minimum; the draw
    // function always uses the size actually allocated.
    let motion = EventControllerMotion::new();
    let enter_state = state.clone();
    let enter_area = area.clone();
    let enter_window = window.clone();
    motion.connect_enter(move |_, _, _| {
        let mut state = enter_state.borrow_mut();
        if state.hovering || !matches!(state.view, ViewModel::Job(_)) {
            // Shell and editor cards have no expanded detail block.
            return;
        }
        let (current_w, current_h) = current_card_size(&enter_area);
        let metrics = Metrics::for_size(current_w as f64, current_h as f64);
        let (expanded_w, expanded_h) = metrics.expanded();
        state.hovering = true;
        state.base_size = Some((current_w, current_h));
        drop(state);
        request_size(&enter_window, expanded_w, expanded_h, true);
        enter_area.queue_draw();
    });

    let leave_state = state.clone();
    let leave_area = area.clone();
    let leave_window = window.clone();
    motion.connect_leave(move |_| {
        let mut state = leave_state.borrow_mut();
        if !state.hovering {
            return;
        }
        state.hovering = false;
        let (base_w, base_h) = state.base_size.take().unwrap_or((BASE_WIDTH, BASE_HEIGHT));
        drop(state);
        request_size(&leave_window, base_w as f64, base_h as f64, false);
        leave_area.queue_draw();
    });
    area.add_controller(motion);

    let key = EventControllerKey::new();
    let key_window = window.clone();
    key.connect_key_pressed(move |_, keyval, _, _| {
        if keyval == gtk4::gdk::Key::Escape {
            key_window.close();
            glib::Propagation::Stop
        } else {
            glib::Propagation::Proceed
        }
    });
    window.add_controller(key);

    window.present();
}

fn current_card_size(area: &DrawingArea) -> (i32, i32) {
    let width = area.width();
    let height = area.height();
    if width > 1 && height > 1 {
        (width, height)
    } else {
        (BASE_WIDTH, BASE_HEIGHT)
    }
}

fn request_size(window: &Window, width: f64, height: f64, pin_min: bool) {
    let width = width.round().max(1.0) as i32;
    let height = height.round().max(1.0) as i32;

    // `set_default_size` is the normal way to ask a toplevel for a new size.
    // Pinning the size request as well makes the expansion reliable on
    // compositors that only enforce the minimum size, and it is released on
    // leave so the card can shrink again. The request can still be refused
    // (tiling, maximised, or a compositor policy); drawing always follows the
    // allocation actually handed to the drawing area.
    if pin_min {
        window.set_size_request(width, height);
    } else {
        window.set_size_request(-1, -1);
    }
    window.set_default_size(width, height);
    window.queue_resize();
}

fn install_css() {
    let provider = gtk4::CssProvider::new();
    provider.load_from_data(
        "window.ultrabolic-card { background: transparent; }\n\
         window.ultrabolic-card drawingarea { background: transparent; }",
    );
    if let Some(display) = gtk4::gdk::Display::default() {
        gtk4::style_context_add_provider_for_display(
            &display,
            &provider,
            gtk4::STYLE_PROVIDER_PRIORITY_APPLICATION,
        );
    }
}
