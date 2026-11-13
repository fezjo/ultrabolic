//! A zero-minimum container that stacks two children at the full allocation.
//!
//! `GtkOverlay` gives overlay children their natural size, which lets a tall
//! card overflow a short slot. This container reports no minimum and allocates
//! both children the size the compositor actually gave the card: the back child
//! is drawn first (watermark), the front child second (content), both clipped.

use std::cell::RefCell;

use gtk::glib;
use gtk::prelude::*;
use gtk::subclass::prelude::*;
use gtk4 as gtk;

mod imp {
    use super::*;

    #[derive(Default)]
    pub struct Layers {
        pub back: RefCell<Option<gtk::Widget>>,
        pub front: RefCell<Option<gtk::Widget>>,
    }

    #[glib::object_subclass]
    impl ObjectSubclass for Layers {
        const NAME: &'static str = "UltrabolicLayers";
        type Type = super::Layers;
        type ParentType = gtk::Widget;
    }

    impl ObjectImpl for Layers {
        fn constructed(&self) {
            self.parent_constructed();
            self.obj().set_overflow(gtk::Overflow::Hidden);
        }

        fn dispose(&self) {
            if let Some(child) = self.back.borrow_mut().take() {
                child.unparent();
            }
            if let Some(child) = self.front.borrow_mut().take() {
                child.unparent();
            }
        }
    }

    impl WidgetImpl for Layers {
        fn measure(&self, _orientation: gtk::Orientation, _for_size: i32) -> (i32, i32, i32, i32) {
            (0, 0, -1, -1)
        }

        fn size_allocate(&self, width: i32, height: i32, baseline: i32) {
            self.parent_size_allocate(width, height, baseline);
            if let Some(child) = self.back.borrow().as_ref() {
                child.allocate(width, height, baseline, None);
            }
            if let Some(child) = self.front.borrow().as_ref() {
                child.allocate(width, height, baseline, None);
            }
        }

        fn snapshot(&self, snapshot: &gtk::Snapshot) {
            let obj = self.obj();
            if let Some(child) = self.back.borrow().as_ref() {
                obj.snapshot_child(child, snapshot);
            }
            if let Some(child) = self.front.borrow().as_ref() {
                obj.snapshot_child(child, snapshot);
            }
        }
    }
}

glib::wrapper! {
    pub struct Layers(ObjectSubclass<imp::Layers>)
        @extends gtk::Widget,
        @implements gtk::Buildable, gtk::ConstraintTarget;
}

impl Default for Layers {
    fn default() -> Self {
        Self::new()
    }
}

impl Layers {
    pub fn new() -> Self {
        glib::Object::builder().build()
    }

    pub fn set_back(&self, child: Option<&impl IsA<gtk::Widget>>) {
        if let Some(old) = self.imp().back.borrow_mut().take() {
            old.unparent();
        }
        if let Some(child) = child {
            child.set_parent(self);
            self.imp().back.replace(Some(child.clone().upcast()));
        }
        self.queue_resize();
    }

    pub fn set_front(&self, child: Option<&impl IsA<gtk::Widget>>) {
        if let Some(old) = self.imp().front.borrow_mut().take() {
            old.unparent();
        }
        if let Some(child) = child {
            child.set_parent(self);
            self.imp().front.replace(Some(child.clone().upcast()));
        }
        self.queue_resize();
    }
}
