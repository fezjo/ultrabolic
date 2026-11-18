//! A single-line container that scrolls its child when it is wider.
//!
//! The child is measured at its natural width and allocated that wide; the
//! container clips to its own bounds and draws the child shifted left. A second
//! copy follows one gap behind, so the text loops without a visible jump.
//! Titles that fit stay still, so a calm card costs nothing.

use std::cell::{Cell, RefCell};

use gtk::glib;
use gtk::prelude::*;
use gtk::subclass::prelude::*;
use gtk4 as gtk;

const TICK_MS: u64 = 33;
const SPEED: f64 = 1.0;
const HOLD_TICKS: u32 = 45;
const GAP: f64 = 28.0;

mod imp {
    use super::*;

    #[derive(Default)]
    pub struct Marquee {
        pub child: RefCell<Option<gtk::Widget>>,
        pub offset: Cell<f64>,
        pub overflow: Cell<f64>,
        pub span: Cell<f64>,
        pub serial: Cell<u64>,
        pub running: Cell<bool>,
        pub hold: Cell<u32>,
        pub node: RefCell<Option<gtk::gsk::RenderNode>>,
    }

    #[glib::object_subclass]
    impl ObjectSubclass for Marquee {
        const NAME: &'static str = "UltrabolicMarquee";
        type Type = super::Marquee;
        type ParentType = gtk::Widget;
    }

    impl ObjectImpl for Marquee {
        fn constructed(&self) {
            self.parent_constructed();
            self.obj().set_overflow(gtk::Overflow::Hidden);
            let weak = self.obj().downgrade();
            self.obj().connect_map(move |_| {
                if let Some(widget) = weak.upgrade() {
                    let imp = widget.imp();
                    if imp.overflow.get() > 0.0 {
                        imp.ensure_running();
                    }
                }
            });
        }

        fn dispose(&self) {
            if let Some(child) = self.child.borrow_mut().take() {
                child.unparent();
            }
        }
    }

    impl WidgetImpl for Marquee {
        fn measure(&self, orientation: gtk::Orientation, for_size: i32) -> (i32, i32, i32, i32) {
            if orientation == gtk::Orientation::Vertical {
                let child = self.child.borrow();
                if let Some(child) = child.as_ref() {
                    return child.measure(orientation, for_size);
                }
            }
            (0, 0, -1, -1)
        }

        fn size_allocate(&self, width: i32, height: i32, baseline: i32) {
            self.parent_size_allocate(width, height, baseline);
            let Some(child) = self.child.borrow().clone() else {
                self.overflow.set(0.0);
                return;
            };
            let natural = child.measure(gtk::Orientation::Horizontal, height).1;
            let natural = natural.max(width);
            child.allocate(natural, height, baseline, None);
            self.span.set(f64::from(natural));
            *self.node.borrow_mut() = None;
            self.overflow.set(f64::from((natural - width).max(0)));
            if self.overflow.get() <= 0.0 {
                self.offset.set(0.0);
                self.serial.set(self.serial.get() + 1);
                self.running.set(false);
            } else {
                let period = self.span.get() + GAP;
                self.offset.set(self.offset.get().rem_euclid(period));
                self.ensure_running();
            }
        }

        fn snapshot(&self, snapshot: &gtk::Snapshot) {
            let Some(child) = self.child.borrow().clone() else {
                return;
            };
            let width = self.obj().width().max(1) as f32;
            let height = self.obj().height().max(1) as f32;
            let clip = gtk::graphene::Rect::new(0.0, 0.0, width, height);
            snapshot.push_clip(&clip);

            let offset = self.offset.get() as f32;
            // Record the label once and reuse the node; only the transforms
            // change from frame to frame.
            {
                let mut cached = self.node.borrow_mut();
                if cached.is_none() {
                    let recording = gtk::Snapshot::new();
                    self.obj().snapshot_child(&child, &recording);
                    *cached = recording.to_node();
                }
            }
            let node = self.node.borrow();
            let Some(node) = node.as_ref() else {
                snapshot.pop();
                return;
            };
            snapshot.save();
            snapshot.translate(&gtk::graphene::Point::new(-offset, 0.0));
            snapshot.append_node(node);
            snapshot.restore();
            if self.overflow.get() > 0.0 {
                let period = self.span.get() as f32 + GAP as f32;
                snapshot.save();
                snapshot.translate(&gtk::graphene::Point::new(period - offset, 0.0));
                snapshot.append_node(node);
                snapshot.restore();
            }
            snapshot.pop();
        }
    }

    impl Marquee {
        fn ensure_running(&self) {
            if self.running.get() {
                return;
            }
            self.running.set(true);
            self.serial.set(self.serial.get() + 1);
            self.hold.set(HOLD_TICKS);
            let serial = self.serial.get();
            let weak = self.obj().downgrade();
            glib::timeout_add_local(std::time::Duration::from_millis(TICK_MS), move || {
                let Some(widget) = weak.upgrade() else {
                    return glib::ControlFlow::Break;
                };
                let imp = widget.imp();
                if imp.serial.get() != serial {
                    return glib::ControlFlow::Break;
                }
                if !widget.is_mapped() || imp.overflow.get() <= 0.0 {
                    imp.running.set(false);
                    return glib::ControlFlow::Break;
                }
                if imp.hold.get() > 0 {
                    imp.hold.set(imp.hold.get() - 1);
                    return glib::ControlFlow::Continue;
                }
                let period = imp.span.get() + GAP;
                imp.offset
                    .set((imp.offset.get() + SPEED).rem_euclid(period));
                widget.queue_draw();
                glib::ControlFlow::Continue
            });
        }
    }
}

glib::wrapper! {
    pub struct Marquee(ObjectSubclass<imp::Marquee>)
        @extends gtk::Widget,
        @implements gtk::Buildable, gtk::ConstraintTarget;
}

impl Default for Marquee {
    fn default() -> Self {
        Self::new()
    }
}

impl Marquee {
    pub fn new() -> Self {
        glib::Object::builder().build()
    }

    pub fn set_child(&self, child: &impl IsA<gtk::Widget>) {
        if let Some(old) = self.imp().child.borrow_mut().take() {
            old.unparent();
        }
        child.set_parent(self);
        self.imp().child.replace(Some(child.clone().upcast()));
        self.reset();
    }

    /// Restart at the beginning, e.g. after the text changed.
    pub fn reset(&self) {
        self.invalidate();
        self.imp().offset.set(0.0);
        self.imp().serial.set(self.imp().serial.get() + 1);
        self.imp().running.set(false);
        self.queue_allocate();
    }

    /// Drop the cached render node, e.g. after a theme or style change.
    pub fn invalidate(&self) {
        *self.imp().node.borrow_mut() = None;
        self.queue_draw();
    }
}
