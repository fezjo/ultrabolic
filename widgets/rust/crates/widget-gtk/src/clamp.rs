//! A tiny container that caps the natural width of its child.
//!
//! GTK toplevels size themselves from their child's natural width. A wrapped
//! process name or path still reports the full unwrapped width as its natural
//! width, which would make a Wayland window grow sideways instead of wrapping.
//! This box reports the normal minimum but clamps the natural width to the
//! width the current slot actually has.

use std::cell::Cell;

use gtk::glib;
use gtk::prelude::*;
use gtk::subclass::prelude::*;
use gtk4 as gtk;

mod imp {
    use super::*;
    use gtk4 as gtk;

    #[derive(Default)]
    pub struct WidthClamp {
        pub max_width: Cell<i32>,
    }

    #[glib::object_subclass]
    impl ObjectSubclass for WidthClamp {
        const NAME: &'static str = "UltrabolicWidthClamp";
        type Type = super::WidthClamp;
        type ParentType = gtk::Box;
    }

    impl ObjectImpl for WidthClamp {}

    impl WidgetImpl for WidthClamp {
        fn measure(&self, orientation: gtk::Orientation, for_size: i32) -> (i32, i32, i32, i32) {
            let (minimum, natural, min_baseline, natural_baseline) =
                self.parent_measure(orientation, for_size);
            if orientation == gtk::Orientation::Horizontal {
                let cap = self.max_width.get();
                if cap > 0 {
                    return (
                        minimum.min(cap),
                        natural.min(cap),
                        min_baseline,
                        natural_baseline,
                    );
                }
            }
            (minimum, natural, min_baseline, natural_baseline)
        }
    }

    impl BoxImpl for WidthClamp {}
}

glib::wrapper! {
    pub struct WidthClamp(ObjectSubclass<imp::WidthClamp>)
        @extends gtk::Box, gtk::Widget,
        @implements gtk::Buildable, gtk::ConstraintTarget, gtk::Orientable;
}

impl WidthClamp {
    pub fn new() -> Self {
        glib::Object::builder().build()
    }

    pub fn set_max_width(&self, width: i32) {
        let width = width.max(1);
        if self.imp().max_width.get() != width {
            self.imp().max_width.set(width);
            self.queue_resize();
        }
    }
}
