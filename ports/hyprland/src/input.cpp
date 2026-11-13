#include "common.hpp"
#include "window_box.hpp"

#include <hyprland/src/desktop/state/ViewHitTester.hpp>
#include <hyprland/src/desktop/state/ViewState.hpp>
#include <hyprland/src/desktop/view/Popup.hpp>
#include <hyprland/src/desktop/view/View.hpp>
#include <hyprland/src/desktop/view/WLSurface.hpp>
#include <hyprland/src/layout/LayoutManager.hpp>
#include <hyprland/src/managers/SeatManager.hpp>
#include <hyprland/src/managers/fullscreen/FullscreenController.hpp>
#include <hyprland/src/config/ConfigManager.hpp>
#include <hyprland/src/managers/input/InputManager.hpp>
#include <hyprland/src/protocols/core/DataDevice.hpp>
#include <hyprland/src/protocols/core/Seat.hpp>
#include <hyprland/src/protocols/core/Subcompositor.hpp>
#include <hyprland/src/protocols/XDGShell.hpp>
#include <hyprland/src/protocols/types/SurfaceRole.hpp>

#include <linux/input-event-codes.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <format>
#include <optional>
#include <unordered_map>
#include <vector>
#include <utility>

namespace ultrabolic {

    namespace {

        SP<CWLSurfaceResource> rootSurface(SP<CWLSurfaceResource> surface) {
            int guard = 0;
            while (surface && guard++ < 32) {
                if (!surface->m_role || surface->m_role->role() != SURFACE_ROLE_SUBSURFACE)
                    break;

                const auto ROLE = dynamicPointerCast<CSubsurfaceRole>(surface->m_role);
                if (!ROLE)
                    break;

                const auto SUBSURFACE = ROLE->m_subsurface.lock();
                if (!SUBSURFACE)
                    break;

                surface = SUBSURFACE->m_parent.lock();
            }
            return surface;
        }

        PHLWINDOW windowForSurface(SP<CWLSurfaceResource> surface) {
            surface = rootSurface(surface);
            if (!surface)
                return nullptr;

            const auto HL_SURFACE = surface->m_hlSurface.lock();
            if (!HL_SURFACE)
                return nullptr;

            const auto VIEW = HL_SURFACE->view();
            return VIEW ? Desktop::View::CWindow::fromView(VIEW) : nullptr;
        }

        Vector2D surfaceOffsetWithinWindow(PHLWINDOW window, const SP<CWLSurfaceResource>& target) {
            Vector2D result = {0, 0};
            window->wlSurface()->resource()->breadthfirst(
                [&result, &target](SP<CWLSurfaceResource> surface, const Vector2D& offset, void*) {
                    if (surface == target)
                        result = offset;
                },
                nullptr);
            return result;
        }

        // Maps a real surface-local point to the point the client should see on
        // the drawn window. `local` is relative to the real surface; `goal` and
        // `current` reconcile the hit-test position with the animated drawn one.
        Vector2D toVisualSurfaceLocal(PHLWINDOW window, const SP<CWLSurfaceResource>& surface, const Vector2D& local) {
            if (!window->isFloating() || Fullscreen::controller()->isFullscreen(window))
                return local;

            const double scale = windowScale(window);
            if (scale >= 0.999)
                return local;

            const Vector2D goal    = window->position(Desktop::View::IGeometric::GEOMETRIC_GOAL);
            const Vector2D current = window->position(Desktop::View::IGeometric::GEOMETRIC_CURRENT);
            const Vector2D centre  = windowFieldBox(window).middle();

            const bool     mainSurface = surface == window->wlSurface()->resource();
            const Vector2D offset      = mainSurface ? Vector2D{0, 0} : surfaceOffsetWithinWindow(window, surface);

            const Vector2D drawnLocal  = local + (goal - current);
            const Vector2D windowLocal = drawnLocal + offset;
            const Vector2D visual      = windowLocal * (1.0 / scale) + (current - centre) * (1.0 / scale - 1.0);
            return visual - offset;
        }

        void logPointerMapping(PHLWINDOW window, const Vector2D& real, const Vector2D& visual) {
            static auto LAST = std::chrono::steady_clock::time_point{};
            const auto  NOW  = std::chrono::steady_clock::now();
            if (NOW - LAST < std::chrono::milliseconds(400) || visual == real)
                return;
            LAST = NOW;

            const auto MONITOR = window->m_monitor.lock();
            const auto CENTRE  = windowFieldBox(window).middle();
            dbg(std::format("pointer: win={:x} s={:.3f} centre=({:.0f},{:.0f}) real=({:.1f},{:.1f}) visual=({:.1f},{:.1f})",
                            reinterpret_cast<uintptr_t>(window.get()),
                            windowScale(window), CENTRE.x, CENTRE.y, real.x, real.y, visual.x,
                            visual.y));
        }

        using FnSetPointerFocus = void (*)(CSeatManager*, SP<CWLSurfaceResource>, const Vector2D&);
        FnSetPointerFocus g_origSetPointerFocus = nullptr;

        void hookSetPointerFocus(CSeatManager* self, SP<CWLSurfaceResource> surface, const Vector2D& local) {
            Vector2D out = local;
            if (g_enabled) {
                if (const auto WINDOW = windowForSurface(surface)) {
                    out = toVisualSurfaceLocal(WINDOW, surface, local);
                    logPointerMapping(WINDOW, local, out);
                }
            }
            g_origSetPointerFocus(self, surface, out);
        }

        // setPointerFocus only emits wl_pointer.enter. Every motion event goes
        // through the pointer resource, which must be mapped as well.
        using FnPointerSendMotion = void (*)(CWLPointerResource*, uint32_t, const Vector2D&);
        FnPointerSendMotion g_origPointerSendMotion = nullptr;
        PHLWINDOWREF        g_lastRaisedHover;

        void hookPointerSendMotion(CWLPointerResource* self, uint32_t time, const Vector2D& local) {
            Vector2D out = local;
            if (g_enabled && g_pSeatManager) {
                const auto SURFACE = g_pSeatManager->m_state.pointerFocus.lock();
                if (const auto WINDOW = windowForSurface(SURFACE)) {
                    out = toVisualSurfaceLocal(WINDOW, SURFACE, local);
                    logPointerMapping(WINDOW, local, out);
                    // Raise on real pointer motion, not on the focus change
                    // that the raise itself can cause. Overlapping widgets
                    // otherwise ping-pong between each other.
                    if (WINDOW != g_lastRaisedHover.lock()) {
                        g_lastRaisedHover = WINDOW;
                        if (widgetsIsWidget(WINDOW))
                            widgetsRaise(WINDOW);
                    }
                } else {
                    g_lastRaisedHover = {};
                }
            }
            g_origPointerSendMotion(self, time, out);
        }

        bool pointInVisualBox(PHLWINDOW window, const Vector2D& pos) {
            if (window->hasPopupAt(pos))
                return true;

            if (!window->isFloating() || Fullscreen::controller()->isFullscreen(window))
                return true;

            const double scale = windowScale(window);
            if (scale >= 0.999)
                return true;

            const CBox     box    = windowFieldBox(window);
            const Vector2D centre = box.middle();
            return CBox{centre.x - box.w * scale / 2.0, centre.y - box.h * scale / 2.0, box.w * scale, box.h * scale}.containsPoint(pos);
        }

        using FnWindowAt = PHLWINDOW (*)(const Desktop::CViewHitTester*, const Vector2D&, uint16_t, PHLWINDOW);
        std::unordered_map<const Desktop::View::CPopup*, Vector2D> g_popupAnchors;
        std::unordered_map<const CXDGPopupResource*, Vector2D>       g_popupResourceAnchors;

        using FnPopupApplyPositioning = void (*)(CXDGPopupResource*, const CBox&, const Vector2D&);
        FnPopupApplyPositioning g_origPopupApplyPositioning = nullptr;

        void hookPopupApplyPositioning(CXDGPopupResource* self, const CBox& box, const Vector2D& t1coord) {
            g_origPopupApplyPositioning(self, box, t1coord);
            if (!g_enabled || !g_pInputManager || !self)
                return;
            const CXDGPopupResource* top = self;
            auto                     parent = self->m_parent.lock();
            while (parent) {
                const auto PARENT_POPUP = parent->m_popup.lock();
                if (!PARENT_POPUP)
                    break;
                top    = PARENT_POPUP.get();
                parent = PARENT_POPUP->m_parent.lock();
            }
            if (!g_popupResourceAnchors.contains(top))
                g_popupResourceAnchors[top] = g_pInputManager->getMouseCoordsInternal();
        }

        const Desktop::View::CPopup* topPopupFor(const Desktop::View::CPopup* self) {
            if (!self)
                return nullptr;
            const auto SURFACE = self->wlSurface();
            if (!SURFACE || !SURFACE->resource())
                return nullptr;
            const auto ROLE = dynamicPointerCast<CXDGSurfaceRole>(SURFACE->resource()->m_role);
            const auto XDG  = ROLE ? ROLE->m_xdgSurface.lock() : nullptr;
            if (!XDG)
                return nullptr;
            const auto WINDOW = self->windowOwner();
            if (!WINDOW)
                return nullptr;
            const auto WINDOW_ROLE = dynamicPointerCast<CXDGSurfaceRole>(WINDOW->wlSurface()->resource()->m_role);
            const auto WINDOW_XDG  = WINDOW_ROLE ? WINDOW_ROLE->m_xdgSurface.lock() : nullptr;
            if (!WINDOW_XDG)
                return nullptr;

            SP<CXDGSurfaceResource> current = XDG;
            auto                    parent  = XDG->m_popup.lock() ? XDG->m_popup.lock()->m_parent.lock() : nullptr;
            while (parent && parent != WINDOW_XDG) {
                const auto PARENT_POPUP = parent->m_popup.lock();
                if (!PARENT_POPUP)
                    break;
                current = parent;
                parent  = PARENT_POPUP->m_parent.lock();
            }
            if (current == XDG)
                return self;

            const auto TOP_SURFACE = Desktop::View::CWLSurface::fromResource(current->m_surface.lock());
            const auto TOP_VIEW    = TOP_SURFACE ? TOP_SURFACE->view() : nullptr;
            const auto TOP_POPUP   = TOP_VIEW ? Desktop::View::CPopup::fromView(TOP_VIEW) : nullptr;
            return TOP_POPUP.get();
        }

        using FnPopupMap = void (*)(Desktop::View::CPopup*);
        FnPopupMap g_origPopupOnMap = nullptr;
        FnPopupMap g_origPopupOnUnmap = nullptr;

        void hookPopupOnMap(Desktop::View::CPopup* self) {
            g_origPopupOnMap(self);
            if (!g_enabled || !self)
                return;
            const auto WINDOW = self->windowOwner();
            if (!WINDOW || !WINDOW->isFloating() || Fullscreen::controller()->isFullscreen(WINDOW) || windowScale(WINDOW) >= 0.999)
                return;
            const auto TOP = topPopupFor(self);
            if (!TOP || g_popupAnchors.contains(TOP))
                return;
            if (g_pInputManager)
                g_popupAnchors[TOP] = g_pInputManager->getMouseCoordsInternal();
        }

        void hookPopupOnUnmap(Desktop::View::CPopup* self) {
            g_popupAnchors.erase(self);
            g_origPopupOnUnmap(self);
        }

        // Popups are not scaled. A top-level popup belongs to the window's
        // surface, so it must open at the point that surface occupies in the
        // drawn window, not at the real parent coordinate. Nested popups are
        // relative to their parent popup and inherit its shift automatically.
        using FnCoordsRelativeToParent = Vector2D (*)(const Desktop::View::CPopup*);
        FnCoordsRelativeToParent g_origCoordsRelativeToParent = nullptr;

        Vector2D hookCoordsRelativeToParent(const Desktop::View::CPopup* self) {
            Vector2D out = g_origCoordsRelativeToParent(self);
            if (!g_enabled || !self)
                return out;

            const auto WINDOW = self->windowOwner();
            if (!WINDOW || !WINDOW->isFloating() || Fullscreen::controller()->isFullscreen(WINDOW))
                return out;

            const double scale = windowScale(WINDOW);
            if (scale >= 0.999)
                return out;

            // Popups are not scaled. The whole popup tree is translated by the
            // shift of its *top-level* popup: a top-level popup anchors on the
            // scaled window, while nested popups keep their unscaled offset
            // from their parent. Hyprland renders popups breadth-first by
            // adding each popup's accumulated real offset to the window base,
            // so applying the same top-level shift to every node is correct.
            const auto SURFACE = self->wlSurface();
            if (!SURFACE || !SURFACE->resource())
                return out;
            const auto ROLE = dynamicPointerCast<CXDGSurfaceRole>(SURFACE->resource()->m_role);
            const auto XDG  = ROLE ? ROLE->m_xdgSurface.lock() : nullptr;
            const auto POPUP = XDG ? XDG->m_popup.lock() : nullptr;
            if (!XDG || !POPUP)
                return out;

            const auto WINDOW_ROLE = dynamicPointerCast<CXDGSurfaceRole>(WINDOW->wlSurface()->resource()->m_role);
            const auto WINDOW_XDG  = WINDOW_ROLE ? WINDOW_ROLE->m_xdgSurface.lock() : nullptr;
            if (!WINDOW_XDG)
                return out;

            auto                       topXdg    = XDG;
            auto                       parentXdg = POPUP->m_parent.lock();
            SP<CXDGSurfaceResource>     current   = XDG;
            while (parentXdg && parentXdg != WINDOW_XDG) {
                const auto PARENT_POPUP = parentXdg->m_popup.lock();
                if (!PARENT_POPUP)
                    break;
                current   = parentXdg;
                parentXdg = PARENT_POPUP->m_parent.lock();
            }
            topXdg = current;

            Vector2D topOffset = out;
            if (topXdg != XDG) {
                const auto TOP_SURFACE = Desktop::View::CWLSurface::fromResource(topXdg->m_surface.lock());
                const auto TOP_VIEW    = TOP_SURFACE ? TOP_SURFACE->view() : nullptr;
                const auto TOP_POPUP   = TOP_VIEW ? Desktop::View::CPopup::fromView(TOP_VIEW) : nullptr;
                if (TOP_POPUP)
                    topOffset = g_origCoordsRelativeToParent(TOP_POPUP.get());
            }

            const CBox FIELD = windowFieldBox(WINDOW);
            // Prefer the pointer position captured when the top-level popup
            // mapped: this is the positioner's anchor point, which can differ
            // from the popup origin after a flip/slide. Mapping the anchor keeps
            // flipped menus at the drawn cursor instead of applying the real
            // constraint offset twice.
            const CXDGPopupResource* TOP_RES = POPUP.get();
            auto                     topParent = POPUP->m_parent.lock();
            while (topParent) {
                const auto PARENT_POPUP = topParent->m_popup.lock();
                if (!PARENT_POPUP)
                    break;
                TOP_RES    = PARENT_POPUP.get();
                topParent = PARENT_POPUP->m_parent.lock();
            }
            const auto RES_ANCHOR = g_popupResourceAnchors.find(TOP_RES);
            const bool HAVE_ANCHOR = RES_ANCHOR != g_popupResourceAnchors.end() && FIELD.copy().expand(96.0).containsPoint(RES_ANCHOR->second);
            const Vector2D REAL_ANCHOR = HAVE_ANCHOR ? RES_ANCHOR->second :
                                         WINDOW->position(Desktop::View::IGeometric::GEOMETRIC_CURRENT) + WINDOW->presentation().floatingOffset() -
                                             WINDOW->backend().geometry().box.pos() + topOffset;
            const Vector2D CENTRE = FIELD.middle();
            const Vector2D SHIFT  = (REAL_ANCHOR - CENTRE) * (scale - 1.0);

            static auto LAST = std::chrono::steady_clock::time_point{};
            const auto  NOW  = std::chrono::steady_clock::now();
            if (NOW - LAST > std::chrono::milliseconds(250)) {
                LAST = NOW;
                const auto WINPOS = WINDOW->position(Desktop::View::IGeometric::GEOMETRIC_CURRENT);
                const auto FLOAT  = WINDOW->presentation().floatingOffset();
                const auto GEOM   = WINDOW->backend().geometry().box.pos();
                dbg(std::format("popup: win={:x} s={:.3f} winpos=({:.1f},{:.1f}) field=({:.1f},{:.1f},{:.1f},{:.1f}) float=({:.1f},{:.1f}) geom=({:.1f},{:.1f}) out=({:.1f},{:.1f}) top=({:.1f},{:.1f}) real=({:.1f},{:.1f}) centre=({:.1f},{:.1f}) shift=({:.1f},{:.1f})", reinterpret_cast<uintptr_t>(WINDOW.get()),
                                scale, WINPOS.x, WINPOS.y, FIELD.x, FIELD.y, FIELD.w, FIELD.h, FLOAT.x, FLOAT.y, GEOM.x, GEOM.y, out.x, out.y, topOffset.x, topOffset.y,
                                REAL_ANCHOR.x, REAL_ANCHOR.y, CENTRE.x, CENTRE.y, SHIFT.x, SHIFT.y));
            }
            return out + SHIFT;
        }

        FnWindowAt g_origWindowAt = nullptr;

        PHLWINDOW hookWindowAt(const Desktop::CViewHitTester* self, const Vector2D& pos, uint16_t properties, PHLWINDOW ignore) {
            PHLWINDOW window = g_origWindowAt(self, pos, properties, ignore);
            if (!g_enabled || !window)
                return window;
            if (window == ignore)
                return nullptr;

            // The compositor's hit is either drawn where it is, or it is not a
            // floating window this plugin scales: nothing to fall through.
            if (!window->isFloating() || pointInVisualBox(window, pos))
                return window;

            // A priority dialog is the only thing that call may return.
            if (properties & Desktop::View::FOCUS_PRIORITY)
                return window;

            // The top hit only proves its *real* box contains the point; where
            // a scaled window is not drawn, the press belongs to the window
            // below it. windowAt(pos, ignore) can only exclude one window, so
            // two overlapping dead areas make it return the same pair forever
            // (A, B, A, B, ...) and the window below is never reached. Walk the
            // view order below the first hit instead.
            const auto& WINDOWS = Desktop::windowState()->windows();
            auto        it      = std::find(WINDOWS.begin(), WINDOWS.end(), window);
            if (it == WINDOWS.end())
                return nullptr;

            while (it != WINDOWS.begin()) {
                --it;
                const auto CANDIDATE = *it;
                if (!CANDIDATE || CANDIDATE == ignore || !CANDIDATE->mapped() || !CANDIDATE->acceptsInput() || CANDIDATE->isHidden())
                    continue;
                if (CANDIDATE->m_ruleApplicator->noFocus().valueOrDefault())
                    continue;
                // Same modal blocking as CViewHitTester::windowAt(): a parent
                // shadowed by a modal child is not interactive and must not be
                // returned just because it is below a dead area.
                if (!CANDIDATE->backend().isX11() && CANDIDATE->backend().traits().hasModalChild)
                    continue;
                if (!CANDIDATE->m_workspace || !CANDIDATE->m_workspace->visible())
                    continue;

                if (!CANDIDATE->isFloating()) {
                    if (properties & Desktop::View::FLOATING_ONLY)
                        continue;
                    if (!CANDIDATE->layoutBox().containsPoint(pos))
                        continue;
                    return CANDIDATE;
                }

                if ((CANDIDATE->m_state & Desktop::View::WINDOW_STATE_PINNED) && !(properties & Desktop::View::ALLOW_FLOATING))
                    continue;
                if (!CANDIDATE->getWindowBoxUnified(properties).containsPoint(pos) && !CANDIDATE->hasPopupAt(pos))
                    continue;
                if (pointInVisualBox(CANDIDATE, pos))
                    return CANDIDATE;
            }

            return nullptr;
        }

        // Touch and drag-and-drop carry surface-local coordinates too.
        using FnTouchDown = void (*)(CWLTouchResource*, SP<CWLSurfaceResource>, uint32_t, int32_t, const Vector2D&);
        FnTouchDown g_origTouchDown = nullptr;

        void hookTouchDown(CWLTouchResource* self, SP<CWLSurfaceResource> surface, uint32_t time, int32_t id, const Vector2D& local) {
            Vector2D out = local;
            if (g_enabled) {
                if (const auto WINDOW = windowForSurface(surface))
                    out = toVisualSurfaceLocal(WINDOW, surface, local);
            }
            g_origTouchDown(self, surface, time, id, out);
        }

        using FnTouchMotion = void (*)(CWLTouchResource*, uint32_t, int32_t, const Vector2D&);
        FnTouchMotion g_origTouchMotion = nullptr;

        void hookTouchMotion(CWLTouchResource* self, uint32_t time, int32_t id, const Vector2D& local) {
            Vector2D out = local;
            if (g_enabled && g_pSeatManager) {
                const auto SURFACE = g_pSeatManager->m_state.touchFocus.lock();
                if (const auto WINDOW = windowForSurface(SURFACE))
                    out = toVisualSurfaceLocal(WINDOW, SURFACE, local);
            }
            g_origTouchMotion(self, time, id, out);
        }

        std::unordered_map<CWLDataDeviceResource*, WP<CWLSurfaceResource>> g_dataEntered;

        using FnDataEnter = void (*)(CWLDataDeviceResource*, uint32_t, SP<CWLSurfaceResource>, const Vector2D&, SP<IDataOffer>);
        FnDataEnter g_origDataEnter = nullptr;

        void hookDataEnter(CWLDataDeviceResource* self, uint32_t serial, SP<CWLSurfaceResource> surface, const Vector2D& local, SP<IDataOffer> offer) {
            g_dataEntered[self] = surface;

            Vector2D out = local;
            if (g_enabled) {
                if (const auto WINDOW = windowForSurface(surface))
                    out = toVisualSurfaceLocal(WINDOW, surface, local);
            }
            g_origDataEnter(self, serial, surface, out, offer);
        }

        using FnDataMotion = void (*)(CWLDataDeviceResource*, uint32_t, const Vector2D&);
        FnDataMotion g_origDataMotion = nullptr;

        void hookDataMotion(CWLDataDeviceResource* self, uint32_t time, const Vector2D& local) {
            Vector2D out = local;
            if (g_enabled) {
                if (const auto ENTERED = g_dataEntered.find(self); ENTERED != g_dataEntered.end()) {
                    if (const auto SURFACE = ENTERED->second.lock()) {
                        if (const auto WINDOW = windowForSurface(SURFACE))
                            out = toVisualSurfaceLocal(WINDOW, SURFACE, local);
                    }
                }
            }
            g_origDataMotion(self, time, out);
        }

        using FnDataLeave = void (*)(CWLDataDeviceResource*);
        FnDataLeave g_origDataLeave = nullptr;

        void hookDataLeave(CWLDataDeviceResource* self) {
            g_dataEntered.erase(self);
            g_origDataLeave(self);
        }

        // Only the horizontal screen edges are protected, and only on a side
        // that actually has a stash band. Vertical movement and the focus band
        // keep the compositor's normal behaviour.
        Vector2D clampDrawnX(PHLWINDOW window, const Vector2D& pos, const Vector2D& mousePos) {
            const auto MONITOR = window->m_monitor.lock();
            if (!MONITOR)
                return pos;

            if (windowScale(window) >= 0.999)
                return pos;

            // Let the drag leave the monitor horizontally when the cursor does,
            // so moving a window to an adjacent output still works.
            if (mousePos.x < MONITOR->m_position.x || mousePos.x > MONITOR->m_position.x + MONITOR->m_size.x)
                return pos;

            const CBox FIELD = windowFieldBox(window);
            if (FIELD.w <= 0)
                return pos;

            const SUsableEdges EDGES = horizontalUsable(MONITOR);
            if (!EDGES.clampLeft && !EDGES.clampRight)
                return pos;

            // The effective scale keeps the drawn box inside the usable edge by
            // pinning its outer edge and shrinking it. Stop the real centre when
            // even the minimum scale can no longer fit; this is the fully
            // squeezed position at the edge, not the old 1:1 position.
            const Vector2D CURRENT     = window->position(Desktop::View::IGeometric::GEOMETRIC_CURRENT);
            const double   fieldOffset = CURRENT.x - FIELD.x;
            const double   minS        = math::minScale(g_cfg.shape, MONITOR->m_size.x);
            const double   centreLocal = pos.x - MONITOR->m_position.x - fieldOffset + FIELD.w / 2.0;
            const double   minCentre   = EDGES.left + FIELD.w * minS / 2.0;
            const double   maxCentre   = EDGES.right - FIELD.w * minS / 2.0;

            double clampedCentre = centreLocal;
            if (EDGES.clampLeft && EDGES.clampRight)
                clampedCentre = maxCentre < minCentre ? (minCentre + maxCentre) / 2.0 : std::clamp(centreLocal, minCentre, maxCentre);
            else if (EDGES.clampLeft)
                clampedCentre = std::max(centreLocal, minCentre);
            else
                clampedCentre = std::min(centreLocal, maxCentre);

            Vector2D out = pos;
            out.x        = clampedCentre + MONITOR->m_position.x + fieldOffset - FIELD.w / 2.0;
            return out;
        }

        using FnDragMouseMove = void (*)(Layout::Supplementary::CDragStateController*, const Vector2D&);
        FnDragMouseMove g_origDragMouseMove = nullptr;

        // The point under the cursor on the *drawn* window, in full-box-local
        // coordinates. The real drag hotspot is in real-geometry coordinates;
        // using it would make the cursor slide off the grabbed pixel as the
        // window scales.
        struct SDragGrab {
            PHLWINDOWREF window;
            Vector2D     hotspot;
            double       scale = 1.0;
            bool         valid = false;
        };

        SDragGrab g_dragGrab;

        double solveFieldScale(double anchorX, double a, PHLMONITOR monitor, double previous, double fieldWidth) {
            const SUsableEdges EDGES = horizontalUsable(monitor);
            return math::solveDragScale(g_cfg.shape, anchorX - monitor->m_position.x, a, monitor->m_size.x, previous, fieldWidth, EDGES.left, EDGES.right,
                                        EDGES.clampLeft, EDGES.clampRight);
        }

        void storeDragHotspot(PHLWINDOW window) {
            // Drop any previous drag override before reading the box or scale,
            // otherwise the hotspot is computed for one size and drawn at
            // another on the first move.
            clearWindowScaleOverride(window);

            const CBox     box   = windowFieldBox(window);
            const Vector2D mouse = g_pInputManager ? g_pInputManager->getMouseCoordsInternal() : Vector2D{};
            const double   scale = windowScale(window);
            if (scale <= 0.001) {
                g_dragGrab = {};
                return;
            }

            const Vector2D drawnTopLeft = box.pos() + box.size() * (1.0 - scale) / 2.0;
            g_dragGrab = {.window  = window,
                          .hotspot = (mouse - drawnTopLeft) * (1.0 / scale),
                          .scale   = scale,
                          .valid   = true};
        }

        CBox drawnFieldBox(PHLWINDOW window) {
            const CBox   field = windowFieldBox(window);
            const double scale = windowScale(window);
            CBox         out   = field;
            out.x += (1.0 - scale) * field.w / 2.0;
            out.y += (1.0 - scale) * field.h / 2.0;
            out.w = field.w * scale;
            out.h = field.h * scale;
            return out;
        }

        constexpr double DRAWN_GRAB_AREA = 12.0;

        PHLWINDOW scaledWindowNearDrawnBorder(const Vector2D& pos) {
            const auto&            ALL = Desktop::windowState()->windows();
            std::vector<PHLWINDOW> windows(ALL.begin(), ALL.end());
            for (auto it = windows.rbegin(); it != windows.rend(); ++it) {
                const auto W = *it;
                if (!W || !W->mapped() || W->isHidden() || !W->isFloating())
                    continue;
                // A widget is often only a few dozen logical pixels at its
                // stash scale, so the whole drawn box is inside the resize
                // ring. Resizing it there would make it impossible to drag
                // back out; widgets are moved, not edge-resized.
                if (widgetsIsWidget(W))
                    continue;
                if (Fullscreen::controller()->isFullscreen(W))
                    continue;
                const auto MONITOR = W->m_monitor.lock();
                if (!MONITOR || !CBox{MONITOR->m_position, MONITOR->m_size}.containsPoint(pos))
                    continue;
                const double scale = windowScale(W);
                if (scale >= 0.999)
                    continue;

                const CBox drawn = drawnFieldBox(W);
                const CBox grab  = drawn.copy().expand(DRAWN_GRAB_AREA);
                if (!grab.containsPoint(pos))
                    continue;
                if (W->hasPopupAt(pos))
                    continue;
                return W;
            }
            return nullptr;
        }

        Layout::eRectCorner drawnCorner(const CBox& drawn, const Vector2D& pos) {
            int corner = Layout::CORNER_NONE;
            if (std::abs(pos.x - drawn.x) <= DRAWN_GRAB_AREA)
                corner |= Layout::CORNER_LEFT;
            if (std::abs(pos.x - (drawn.x + drawn.w)) <= DRAWN_GRAB_AREA)
                corner |= Layout::CORNER_RIGHT;
            if (std::abs(pos.y - drawn.y) <= DRAWN_GRAB_AREA)
                corner |= Layout::CORNER_TOP;
            if (std::abs(pos.y - (drawn.y + drawn.h)) <= DRAWN_GRAB_AREA)
                corner |= Layout::CORNER_BOTTOM;
            return static_cast<Layout::eRectCorner>(corner);
        }

        struct SDragResize {
            PHLWINDOWREF             window;
            CBox                     startDrawn;
            Vector2D                 startMouse;
            Layout::eRectCorner      corner = Layout::CORNER_NONE;
            bool                     valid  = false;
        };

        SDragResize g_dragResize;

        int configInt(const char* name, int fallback) {
            if (!Config::mgr())
                return fallback;
            const auto REPLY = Config::mgr()->getConfigValue(name);
            if (!REPLY.dataptr || !REPLY.type)
                return fallback;
            if (*REPLY.type == typeid(bool)) {
                const auto VALUE = *reinterpret_cast<const bool* const*>(REPLY.dataptr);
                return VALUE && *VALUE ? 1 : 0;
            }
            if (*REPLY.type == typeid(Config::INTEGER)) {
                const auto VALUE = *reinterpret_cast<const Config::INTEGER* const*>(REPLY.dataptr);
                return VALUE ? static_cast<int>(*VALUE) : fallback;
            }
            return fallback;
        }

        using FnMouseDownNormal = void (*)(CInputManager*, const IPointer::SButtonEvent&, SP<IPointer>);
        FnMouseDownNormal g_origMouseDownNormal = nullptr;

        void hookMouseDownNormal(CInputManager* self, const IPointer::SButtonEvent& e, SP<IPointer> mouse) {
            if (g_enabled && configInt("general:resize_on_border", 0) != 0 && e.state == WL_POINTER_BUTTON_STATE_PRESSED && e.button == BTN_LEFT && g_layoutManager) {
                const Vector2D POS = g_pInputManager ? g_pInputManager->getMouseCoordsInternal() : Vector2D{};
                if (const auto WINDOW = scaledWindowNearDrawnBorder(POS)) {
                    const auto CORNER = drawnCorner(drawnFieldBox(WINDOW), POS);
                    if (CORNER != Layout::CORNER_NONE) {
                        if (const auto FOCUS = Desktop::focusState())
                            FOCUS->fullWindowFocus(WINDOW, Desktop::FOCUS_REASON_CLICK_DOWN);
                        g_layoutManager->beginDragTarget(WINDOW->layoutTarget(), MBIND_RESIZE, CORNER);
                        return;
                    }
                }
            }
            g_origMouseDownNormal(self, e, mouse);
        }

        using FnDragBegin = void (*)(Layout::Supplementary::CDragStateController*, SP<Layout::ITarget>, eMouseBindMode, std::optional<Layout::eRectCorner>, bool);
        FnDragBegin g_origDragBegin = nullptr;

        void hookDragBegin(Layout::Supplementary::CDragStateController* self, SP<Layout::ITarget> target, eMouseBindMode mode,
                           std::optional<Layout::eRectCorner> forcedEdge, bool exclusiveDeviceGrab) {
            // Hyprland floats a tiled window as part of starting a move drag.
            // Record what it was *before* the original call: a former tiled
            // window must not enter the field drag path during this drag.
            const auto WINDOW        = target ? target->window() : nullptr;
            const bool WAS_FLOATING  = WINDOW && WINDOW->isFloating();

            g_origDragBegin(self, target, mode, forcedEdge, exclusiveDeviceGrab);

            widgetsDragBegin(g_enabled && mode == MBIND_MOVE && WINDOW && WAS_FLOATING ? WINDOW : nullptr);

            g_dragResize = {};

            if (g_enabled && WAS_FLOATING && WINDOW && mode == MBIND_RESIZE && forcedEdge && *forcedEdge != Layout::CORNER_NONE) {
                const double scale = windowScale(WINDOW);
                if (scale < 0.999) {
                    g_dragResize = {.window     = WINDOW,
                                    .startDrawn = drawnFieldBox(WINDOW),
                                    .startMouse = g_pInputManager ? g_pInputManager->getMouseCoordsInternal() : Vector2D{},
                                    .corner     = *forcedEdge,
                                    .valid      = true};
                    g_dragGrab = {};
                    return;
                }
            }

            if (!g_enabled || mode != MBIND_MOVE || !WINDOW || !WAS_FLOATING) {
                g_dragGrab = {};
                return;
            }

            storeDragHotspot(WINDOW);
        }

        void hookDragMouseMove(Layout::Supplementary::CDragStateController* self, const Vector2D& mousePos) {
            const auto     BEFORE_TARGET = self->target();
            const auto     BEFORE_WINDOW = BEFORE_TARGET ? BEFORE_TARGET->window() : nullptr;
            const Vector2D BEFORE        = BEFORE_WINDOW ? BEFORE_WINDOW->position(Desktop::View::IGeometric::GEOMETRIC_GOAL) : Vector2D{};

            g_origDragMouseMove(self, mousePos);

            if (g_enabled && g_dragResize.valid && self->mode() == MBIND_RESIZE) {
                const auto TARGET = self->target();
                const auto WINDOW = g_dragResize.window.lock();
                if (TARGET && WINDOW && TARGET->window() == WINDOW) {
                    const auto MONITOR = WINDOW->m_monitor.lock();
                    if (MONITOR) {
                        const Vector2D delta = mousePos - g_dragResize.startMouse;
                        CBox           drawn = g_dragResize.startDrawn;

                        if (Layout::edgeLeft(g_dragResize.corner)) {
                            drawn.x += delta.x;
                            drawn.w -= delta.x;
                        } else if (Layout::edgeRight(g_dragResize.corner))
                            drawn.w += delta.x;

                        if (Layout::edgeTop(g_dragResize.corner)) {
                            drawn.y += delta.y;
                            drawn.h -= delta.y;
                        } else if (Layout::edgeBottom(g_dragResize.corner))
                            drawn.h += delta.y;

                        const double currentScale = windowScale(WINDOW);
                        const double minDrawnW    = 20.0 * currentScale;
                        const double minDrawnH    = 20.0 * currentScale;
                        if (drawn.w < minDrawnW) {
                            if (Layout::edgeLeft(g_dragResize.corner))
                                drawn.x += drawn.w - minDrawnW;
                            drawn.w = minDrawnW;
                        }
                        if (drawn.h < minDrawnH) {
                            if (Layout::edgeTop(g_dragResize.corner))
                                drawn.y += drawn.h - minDrawnH;
                            drawn.h = minDrawnH;
                        }

                        const Vector2D centre = drawn.middle();
                        const double   scale  = scaleAt(centre.x - MONITOR->m_position.x, MONITOR->m_size.x);
                        const double   realW  = drawn.w / scale;
                        const double   realH  = drawn.h / scale;
                        const Vector2D realPos = {centre.x - realW / 2.0, centre.y - realH / 2.0};

                        TARGET->setPositionGlobal(CBox{realPos.x, realPos.y, realW, realH});
                        TARGET->warpPositionSize();
                        if (g_pHyprRenderer)
                            g_pHyprRenderer->damageWindow(WINDOW);
                    }
                }
                return;
            }

            if (!g_enabled || self->mode() != MBIND_MOVE || !self->dragThresholdReached())
                return;

            const auto TARGET = self->target();
            const auto WINDOW = TARGET ? TARGET->window() : nullptr;
            if (!WINDOW || WINDOW != BEFORE_WINDOW || !g_dragGrab.valid || g_dragGrab.window.lock() != WINDOW)
                return;

            const Vector2D size = WINDOW->size(Desktop::View::IGeometric::GEOMETRIC_GOAL);
            const Vector2D pos  = WINDOW->position(Desktop::View::IGeometric::GEOMETRIC_GOAL);
            if (pos == BEFORE)
                return;

            // Keep the drawn grab point under the pointer: the real centre is
            // the solved equilibrium for the cursor, the field scale at that
            // centre, and the stored drawn hotspot.
            Vector2D desired = pos;
            Vector2D fieldOffset{};
            Vector2D extent{};
            if (const auto MONITOR = WINDOW->m_monitor.lock()) {
                const CBox box = windowFieldBox(WINDOW);
                // Add this to a field-box top-left to get the window position.
                // box.pos() is pos - extents, so this is pos - box.pos().
                fieldOffset = pos - box.pos();
                extent      = box.size();
                const double a = extent.x / 2.0 - g_dragGrab.hotspot.x;

                // Use the scale from the previous solution, not the scale at
                // the position Hyprland's own drag code just wrote. On the
                // first motion there is no override yet, so windowScale() can
                // point at a different branch/root and make the first pixel
                // jump; subsequent motions then look fine.
                const double previous = g_dragGrab.scale;
                const double scale    = solveFieldScale(mousePos.x, a, MONITOR, previous, extent.x);
                g_dragGrab.scale      = scale;


                setWindowScaleOverride(WINDOW, scale);

                const Vector2D topLeft = mousePos - g_dragGrab.hotspot * scale - extent * (1.0 - scale) / 2.0;
                desired                = topLeft + fieldOffset;
            }

            const Vector2D clamped = clampDrawnX(WINDOW, desired, mousePos);

            // Reconcile the drawn scale with the geometry that will actually be
            // written. Clamping at a screen edge moves the centre, which changes
            // the field scale; leaving the pre-clamp override would make the
            // window grow at release.
            if (extent.x > 0) {
                const auto MONITOR = WINDOW->m_monitor.lock();
                if (!MONITOR)
                    return;
                const Vector2D fieldTopLeft = clamped - fieldOffset;
                const Vector2D centre       = fieldTopLeft + extent / 2.0;
                const SUsableEdges EDGES    = horizontalUsable(MONITOR);
                const double   finalScale =
                    math::effectiveScaleAt(g_cfg.shape, centre.x - MONITOR->m_position.x, MONITOR->m_size.x, extent.x, EDGES.left, EDGES.right, EDGES.clampLeft, EDGES.clampRight);
                if (std::abs(finalScale - windowScale(WINDOW)) > 1e-4)
                    setWindowScaleOverride(WINDOW, finalScale);
            }

            // Positive when the unclamped drag asks to go further right than
            // the usable edge allows; negative on the left. A widget switch
            // needs the window to be at its minimum scale *and* pushed past
            // the clamp, not merely touching the edge while still shrinking.
            widgetsDragMotion(WINDOW, desired.x - clamped.x);

            if (clamped == pos)
                return;

            TARGET->setPositionGlobal(CBox{clamped.x, clamped.y, size.x, size.y});
            TARGET->warpPositionSize();

            // The layout's position damage is computed before this hook updates
            // the scale override. Damage the scaled box with the final override
            // so the border strips at a screen edge are not left stale.
            if (g_pHyprRenderer)
                g_pHyprRenderer->damageWindow(WINDOW);
        }

    }

    std::string hitTestReport(double x, double y) {
        if (!g_origWindowAt)
            return "hittest: windowAt hook not installed";
        if (!Desktop::viewState())
            return "hittest: no view state";

        const Vector2D POS{x, y};
        constexpr uint16_t PROPS = Desktop::View::ALLOW_FLOATING | Desktop::View::RESERVED_EXTENTS | Desktop::View::INPUT_EXTENTS;

        const auto DESCRIBE = [&](PHLWINDOW w) -> std::string {
            if (!w)
                return "null";

            const CBox   FIELD   = windowFieldBox(w);
            const double S       = windowScale(w);
            const CBox   DRAWN   = {FIELD.x + (1.0 - S) * FIELD.w / 2.0, FIELD.y + (1.0 - S) * FIELD.h / 2.0, FIELD.w * S, FIELD.h * S};
            const CBox   UNIFIED = w->getWindowBoxUnified(PROPS);
            const CBox   GEOM    = w->geometricBox(Desktop::View::IGeometric::GEOMETRIC_CURRENT);

            return std::format(
                "{:x} '{}' float={} map={} hid={} acc={} nofocus={} allowsin={} modal={} s={:.3f} geom=({:.0f},{:.0f},{:.0f},{:.0f}) unified=({:.0f},{:.0f},{:.0f},{:.0f}) "
                "field=({:.0f},{:.0f},{:.0f},{:.0f}) drawn=({:.0f},{:.0f},{:.0f},{:.0f}) inDrawn={} hasPopup={} inUnified={}",
                reinterpret_cast<uintptr_t>(w.get()), w->metadata().title(), w->isFloating() ? "1" : "0", w->mapped() ? "1" : "0", w->isHidden() ? "1" : "0",
                w->acceptsInput() ? "1" : "0", w->m_ruleApplicator->noFocus().valueOrDefault() ? "1" : "0", w->m_ruleApplicator->allowsInput().valueOrDefault() ? "1" : "0",
                (!w->backend().isX11() && w->backend().traits().hasModalChild) ? "1" : "0", S, GEOM.x, GEOM.y, GEOM.w, GEOM.h, UNIFIED.x, UNIFIED.y, UNIFIED.w,
                UNIFIED.h, FIELD.x, FIELD.y, FIELD.w, FIELD.h, DRAWN.x, DRAWN.y, DRAWN.w, DRAWN.h, DRAWN.containsPoint(POS) ? "1" : "0", w->hasPopupAt(POS) ? "1" : "0",
                UNIFIED.containsPoint(POS) ? "1" : "0");
        };

        const auto HIT = Desktop::viewState()->hitTest();

        std::string out = std::format("point=({:.0f},{:.0f})\nresult: {}\nraw chain (top to bottom):\n", x, y, DESCRIBE(HIT.windowAt(POS, PROPS)));

        PHLWINDOW window = g_origWindowAt(&HIT, POS, PROPS, nullptr);
        for (int i = 0; window && i < 16; ++i) {
            out += std::format("  [{}] {}\n", i, DESCRIBE(window));
            const PHLWINDOW NEXT = g_origWindowAt(&HIT, POS, PROPS, window);
            if (!NEXT || NEXT == window)
                break;
            window = NEXT;
        }

        return out;
    }

    bool installInputHooks(HANDLE handle) {
        bool installed = true;

        for (const auto& match : HyprlandAPI::findFunctionsByName(handle, "setPointerFocus")) {
            if (!match.demangled.contains("CSeatManager::setPointerFocus"))
                continue;
            const auto hook = HyprlandAPI::createFunctionHook(handle, match.address, reinterpret_cast<void*>(&hookSetPointerFocus));
            if (hook && hook->hook()) {
                g_origSetPointerFocus = reinterpret_cast<FnSetPointerFocus>(hook->m_original);
                break;
            }
        }
        installed = installed && g_origSetPointerFocus;

        for (const auto& match : HyprlandAPI::findFunctionsByName(handle, "sendMotion")) {
            if (!match.demangled.contains("CWLPointerResource::sendMotion"))
                continue;
            const auto hook = HyprlandAPI::createFunctionHook(handle, match.address, reinterpret_cast<void*>(&hookPointerSendMotion));
            if (hook && hook->hook()) {
                g_origPointerSendMotion = reinterpret_cast<FnPointerSendMotion>(hook->m_original);
                break;
            }
        }
        installed = installed && g_origPointerSendMotion;

        for (const auto& match : HyprlandAPI::findFunctionsByName(handle, "windowAt")) {
            if (!match.demangled.contains("CViewHitTester::windowAt("))
                continue;
            const auto hook = HyprlandAPI::createFunctionHook(handle, match.address, reinterpret_cast<void*>(&hookWindowAt));
            if (hook && hook->hook()) {
                g_origWindowAt = reinterpret_cast<FnWindowAt>(hook->m_original);
                break;
            }
        }
        installed = installed && g_origWindowAt;

        for (const auto& match : HyprlandAPI::findFunctionsByName(handle, "mouseMove")) {
            if (!match.demangled.contains("CDragStateController::mouseMove"))
                continue;
            const auto hook = HyprlandAPI::createFunctionHook(handle, match.address, reinterpret_cast<void*>(&hookDragMouseMove));
            if (hook && hook->hook()) {
                g_origDragMouseMove = reinterpret_cast<FnDragMouseMove>(hook->m_original);
                break;
            }
        }
        installed = installed && g_origDragMouseMove;

        for (const auto& match : HyprlandAPI::findFunctionsByName(handle, "dragBegin")) {
            if (!match.demangled.contains("CDragStateController::dragBegin"))
                continue;
            const auto hook = HyprlandAPI::createFunctionHook(handle, match.address, reinterpret_cast<void*>(&hookDragBegin));
            if (hook && hook->hook()) {
                g_origDragBegin = reinterpret_cast<FnDragBegin>(hook->m_original);
                break;
            }
        }
        installed = installed && g_origDragBegin;

        for (const auto& match : HyprlandAPI::findFunctionsByName(handle, "sendDown")) {
            if (!match.demangled.contains("CWLTouchResource::sendDown"))
                continue;
            const auto hook = HyprlandAPI::createFunctionHook(handle, match.address, reinterpret_cast<void*>(&hookTouchDown));
            if (hook && hook->hook())
                g_origTouchDown = reinterpret_cast<FnTouchDown>(hook->m_original);
            break;
        }
        if (!g_origTouchDown)
            dbg("input: touch down hook missing");

        for (const auto& match : HyprlandAPI::findFunctionsByName(handle, "sendMotion")) {
            if (!match.demangled.contains("CWLTouchResource::sendMotion"))
                continue;
            const auto hook = HyprlandAPI::createFunctionHook(handle, match.address, reinterpret_cast<void*>(&hookTouchMotion));
            if (hook && hook->hook())
                g_origTouchMotion = reinterpret_cast<FnTouchMotion>(hook->m_original);
            break;
        }
        if (!g_origTouchMotion)
            dbg("input: touch motion hook missing");

        for (const auto& match : HyprlandAPI::findFunctionsByName(handle, "sendEnter")) {
            if (!match.demangled.contains("CWLDataDeviceResource::sendEnter"))
                continue;
            const auto hook = HyprlandAPI::createFunctionHook(handle, match.address, reinterpret_cast<void*>(&hookDataEnter));
            if (hook && hook->hook())
                g_origDataEnter = reinterpret_cast<FnDataEnter>(hook->m_original);
            break;
        }
        if (!g_origDataEnter)
            dbg("input: data enter hook missing");

        for (const auto& match : HyprlandAPI::findFunctionsByName(handle, "sendMotion")) {
            if (!match.demangled.contains("CWLDataDeviceResource::sendMotion"))
                continue;
            const auto hook = HyprlandAPI::createFunctionHook(handle, match.address, reinterpret_cast<void*>(&hookDataMotion));
            if (hook && hook->hook())
                g_origDataMotion = reinterpret_cast<FnDataMotion>(hook->m_original);
            break;
        }
        if (!g_origDataMotion)
            dbg("input: data motion hook missing");

        for (const auto& match : HyprlandAPI::findFunctionsByName(handle, "sendLeave")) {
            if (!match.demangled.contains("CWLDataDeviceResource::sendLeave"))
                continue;
            const auto hook = HyprlandAPI::createFunctionHook(handle, match.address, reinterpret_cast<void*>(&hookDataLeave));
            if (hook && hook->hook())
                g_origDataLeave = reinterpret_cast<FnDataLeave>(hook->m_original);
            break;
        }
        if (!g_origDataLeave)
            dbg("input: data leave hook missing");

        for (const auto& match : HyprlandAPI::findFunctionsByName(handle, "processMouseDownNormal")) {
            if (!match.demangled.contains("CInputManager::processMouseDownNormal"))
                continue;
            const auto hook = HyprlandAPI::createFunctionHook(handle, match.address, reinterpret_cast<void*>(&hookMouseDownNormal));
            if (hook && hook->hook()) {
                g_origMouseDownNormal = reinterpret_cast<FnMouseDownNormal>(hook->m_original);
                break;
            }
        }
        if (!g_origMouseDownNormal)
            dbg("input: processMouseDownNormal hook missing");

        for (const auto& match : HyprlandAPI::findFunctionsByName(handle, "applyPositioning")) {
            if (!match.demangled.contains("CXDGPopupResource::applyPositioning"))
                continue;
            const auto hook = HyprlandAPI::createFunctionHook(handle, match.address, reinterpret_cast<void*>(&hookPopupApplyPositioning));
            if (hook && hook->hook()) {
                g_origPopupApplyPositioning = reinterpret_cast<FnPopupApplyPositioning>(hook->m_original);
                break;
            }
        }
        if (!g_origPopupApplyPositioning)
            dbg("input: CXDGPopupResource::applyPositioning hook missing");

        for (const auto& match : HyprlandAPI::findFunctionsByName(handle, "onMap")) {
            if (!match.demangled.contains("CPopup::onMap"))
                continue;
            const auto hook = HyprlandAPI::createFunctionHook(handle, match.address, reinterpret_cast<void*>(&hookPopupOnMap));
            if (hook && hook->hook()) {
                g_origPopupOnMap = reinterpret_cast<FnPopupMap>(hook->m_original);
                break;
            }
        }
        if (!g_origPopupOnMap)
            dbg("input: CPopup::onMap hook missing");

        for (const auto& match : HyprlandAPI::findFunctionsByName(handle, "onUnmap")) {
            if (!match.demangled.contains("CPopup::onUnmap"))
                continue;
            const auto hook = HyprlandAPI::createFunctionHook(handle, match.address, reinterpret_cast<void*>(&hookPopupOnUnmap));
            if (hook && hook->hook()) {
                g_origPopupOnUnmap = reinterpret_cast<FnPopupMap>(hook->m_original);
                break;
            }
        }
        if (!g_origPopupOnUnmap)
            dbg("input: CPopup::onUnmap hook missing");

        for (const auto& match : HyprlandAPI::findFunctionsByName(handle, "coordsRelativeToParent")) {
            if (!match.demangled.contains("CPopup::coordsRelativeToParent"))
                continue;
            const auto hook = HyprlandAPI::createFunctionHook(handle, match.address, reinterpret_cast<void*>(&hookCoordsRelativeToParent));
            if (hook && hook->hook()) {
                g_origCoordsRelativeToParent = reinterpret_cast<FnCoordsRelativeToParent>(hook->m_original);
                break;
            }
        }
        if (!g_origCoordsRelativeToParent)
            dbg("input: popup coords hook missing");

        dbg(std::format("input: hooks pointer={} touchDown={} touchMotion={} dataEnter={} dataMotion={} dataLeave={} popup={} mouseDown={}",
                        g_origSetPointerFocus ? "yes" : "no", g_origTouchDown ? "yes" : "no", g_origTouchMotion ? "yes" : "no",
                        g_origDataEnter ? "yes" : "no", g_origDataMotion ? "yes" : "no", g_origDataLeave ? "yes" : "no",
                        g_origCoordsRelativeToParent ? "yes" : "no", g_origMouseDownNormal ? "yes" : "no"));
        dbg(std::format("input: popup hooks onMap={} onUnmap={} applyPos={}", g_origPopupOnMap ? "yes" : "no", g_origPopupOnUnmap ? "yes" : "no",
                        g_origPopupApplyPositioning ? "yes" : "no"));

        return installed;
    }

    void clearDragHotspot() {
        g_dragResize = {};
        if (g_dragGrab.valid) {
            if (const auto WINDOW = g_dragGrab.window.lock())
                clearWindowScaleOverride(WINDOW);
        }
        g_dragGrab = {};
    }

}
