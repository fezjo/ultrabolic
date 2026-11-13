//! A tiny container that caps the width of its child.
//!
//! A wrapped process name still reports the full unwrapped string as its
//! natural width, which would make a Wayland window grow sideways instead of
//! wrapping. This container reports the child's measurements with the width
//! capped, and — importantly — allocates the child at the cap too, so the text
//! cannot re-wrap when the card grows on hover.

use std::cell::{Cell, RefCell};

use gtk::glib;
use gtk::prelude::*;
use gtk::subclass::prelude::*;
use gtk4 as gtk;

mod imp {
    use super::*;
    use gtk4 as gtk;

    #[derive(Default)]
    pub struct WidthClamp {
        pub child: RefCell<Option<gtk::Widget>>,
        pub max_width: Cell<i32>,
    }

    #[glib::object_subclass]
    impl ObjectSubclass for WidthClamp {
        const NAME: &'static str = "UltrabolicWidthClamp";
        type Type = super::WidthClamp;
        type ParentType = gtk::Widget;
    }

    impl ObjectImpl for WidthClamp {
        fn constructed(&self) {
            self.parent_constructed();
            self.obj().set_overflow(gtk::Overflow::Hidden);
        }

        fn dispose(&self) {
            if let Some(child) = self.child.borrow_mut().take() {
                child.unparent();
            }
        }
    }

    impl WidgetImpl for WidthClamp {
        fn request_mode(&self) -> gtk::SizeRequestMode {
            // The child is a wrapped label: its height depends on the width.
            gtk::SizeRequestMode::HeightForWidth
        }

        fn measure(&self, orientation: gtk::Orientation, for_size: i32) -> (i32, i32, i32, i32) {
            let child = self.child.borrow();
            let Some(child) = child.as_ref() else {
                return (0, 0, -1, -1);
            };
            let cap = self.max_width.get();
            // A wrapped child's height depends on the width it is measured
            // at. During the size animation the surface is narrower than the
            // width the child will be allocated (the cap), so measure it at
            // the cap instead of wrapping details into a very tall block.
            let for_child = if orientation == gtk::Orientation::Vertical && cap > 0 && for_size >= 0
            {
                for_size.min(cap)
            } else {
                for_size
            };
            let (minimum, natural, min_baseline, natural_baseline) =
                child.measure(orientation, for_child);
            if orientation == gtk::Orientation::Horizontal && cap > 0 {
                return (
                    minimum.min(cap),
                    natural.min(cap),
                    min_baseline,
                    natural_baseline,
                );
            }
            (minimum, natural, min_baseline, natural_baseline)
        }

        fn size_allocate(&self, width: i32, height: i32, baseline: i32) {
            self.parent_size_allocate(width, height, baseline);
            let child = self.child.borrow();
            if let Some(child) = child.as_ref() {
                // Allocate at the cap, not at the shrinking surface width, so
                // hovered text keeps its layout while the card animates.
                let cap = self.max_width.get();
                let child_width = if cap > 0 { cap } else { width };
                child.allocate(child_width.max(1), height, baseline, None);
            }
        }
    }
}

glib::wrapper! {
    pub struct WidthClamp(ObjectSubclass<imp::WidthClamp>)
        @extends gtk::Widget,
        @implements gtk::Buildable, gtk::ConstraintTarget;
}

impl Default for WidthClamp {
    fn default() -> Self {
        Self::new()
    }
}

impl WidthClamp {
    pub fn new() -> Self {
        glib::Object::builder().build()
    }

    /// Set the single child. The clamp owns it and unparents it on dispose.
    pub fn set_child(&self, child: &impl IsA<gtk::Widget>) {
        if let Some(old) = self.imp().child.borrow_mut().take() {
            old.unparent();
        }
        child.set_parent(self);
        self.imp().child.replace(Some(child.clone().upcast()));
        self.queue_resize();
    }

    pub fn set_max_width(&self, width: i32) {
        let width = width.max(1);
        if self.imp().max_width.get() != width {
            self.imp().max_width.set(width);
            self.queue_resize();
        }
    }
}
