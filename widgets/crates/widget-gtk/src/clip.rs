//! A zero-minimum container that gives its child the whole allocation.
//!
//! A [`gtk::Window`] derives its minimum size from its child. A card full of
//! text then refuses to shrink below the current text minimum, which blocks
//! the compositor's slot resize before the font fit for the smaller size can
//! run. This container reports no minimum and clips its child, so the window
//! slot is always authoritative and the card lays its text out for the size it
//! actually gets.

use gtk::glib;
use gtk::prelude::*;
use gtk::subclass::prelude::*;
use gtk4 as gtk;

glib::wrapper! {
    pub struct Clip(ObjectSubclass<imp::Clip>)
        @extends gtk::Widget,
        @implements gtk::Buildable, gtk::ConstraintTarget;
}

impl Default for Clip {
    fn default() -> Self {
        glib::Object::new()
    }
}

impl Clip {
    pub fn set_child(&self, child: Option<&impl IsA<gtk::Widget>>) {
        if let Some(old) = self.first_child() {
            old.unparent();
        }
        if let Some(child) = child {
            child.set_parent(self);
        }
    }
}

mod imp {
    use super::*;

    #[derive(Default)]
    pub struct Clip;

    #[glib::object_subclass]
    impl ObjectSubclass for Clip {
        const NAME: &'static str = "UltrabolicClip";
        type Type = super::Clip;
        type ParentType = gtk::Widget;
    }

    impl ObjectImpl for Clip {
        fn constructed(&self) {
            self.parent_constructed();
            self.obj().set_overflow(gtk::Overflow::Hidden);
        }

        fn dispose(&self) {
            if let Some(child) = self.obj().first_child() {
                child.unparent();
            }
        }
    }

    impl WidgetImpl for Clip {
        fn measure(&self, _orientation: gtk::Orientation, _for_size: i32) -> (i32, i32, i32, i32) {
            (0, 0, -1, -1)
        }

        fn size_allocate(&self, width: i32, height: i32, baseline: i32) {
            self.parent_size_allocate(width, height, baseline);
            if let Some(child) = self.obj().first_child() {
                // Never allocate below the child's minimum: the overflow is
                // clipped, instead of a vexpand child receiving a negative
                // height for a frame.
                let (min_width, _, _, _) = child.measure(gtk::Orientation::Horizontal, height);
                let width = width.max(min_width);
                let (min_height, _, _, _) = child.measure(gtk::Orientation::Vertical, width);
                let height = height.max(min_height);
                child.allocate(width, height, baseline, None);
            }
        }
    }
}
