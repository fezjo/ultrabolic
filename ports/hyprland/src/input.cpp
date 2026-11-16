#include "common.hpp"
#include "drag.hpp"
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
#include <hyprland/src/managers/SessionLockManager.hpp>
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

namespace ultrabolic {

    namespace {

        // One rate limit per call site.
        struct SLogThrottle {
            std::chrono::steady_clock::time_point last{};

            bool due(std::chrono::milliseconds interval) {
                const auto NOW = std::chrono::steady_clock::now();
                if (NOW - last < interval)
                    return false;
                last = NOW;
                return true;
            }
        };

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
            if (!fieldCandidate(window))
                return local;

            const double scale = visualScale(window);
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

        void logRemap(PHLWINDOW window, const Vector2D& real, const Vector2D& visual) {
            static SLogThrottle THROTTLE;
            if (visual == real || !THROTTLE.due(std::chrono::milliseconds(400)))
                return;

            const auto CENTRE = windowFieldBox(window).middle();
            dbg(std::format("input: win={:x} s={:.3f} centre=({:.0f},{:.0f}) real=({:.1f},{:.1f}) visual=({:.1f},{:.1f})",
                            reinterpret_cast<uintptr_t>(window.get()),
                            visualScale(window), CENTRE.x, CENTRE.y, real.x, real.y, visual.x,
                            visual.y));
        }

        // Maps a real surface-local point to the coordinate the client sees on
        // the drawn window. Shared by the pointer, touch and drag-and-drop hooks.
        Vector2D remapFor(PHLWINDOW window, const SP<CWLSurfaceResource>& surface, const Vector2D& local) {
            const Vector2D OUT = toVisualSurfaceLocal(window, surface, local);
            logRemap(window, local, OUT);
            return OUT;
        }

        Vector2D remapLocal(const SP<CWLSurfaceResource>& surface, const Vector2D& local) {
            if (!g_enabled)
                return local;

            const auto WINDOW = windowForSurface(surface);
            return WINDOW ? remapFor(WINDOW, surface, local) : local;
        }

        using FnSetPointerFocus = void (*)(CSeatManager*, SP<CWLSurfaceResource>, const Vector2D&);
        FnSetPointerFocus g_origSetPointerFocus = nullptr;

        void hookSetPointerFocus(CSeatManager* self, SP<CWLSurfaceResource> surface, const Vector2D& local) {
            g_origSetPointerFocus(self, surface, remapLocal(surface, local));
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
                    out = remapFor(WINDOW, SURFACE, local);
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

            if (!fieldCandidate(window))
                return true;

            const double scale = visualScale(window);
            if (scale >= 0.999)
                return true;

            const CBox     box    = windowFieldBox(window);
            return scaledFieldBox(box, scale).containsPoint(pos);
        }

        bool interactiveCandidate(PHLWINDOW window, PHLWINDOW ignore = nullptr) {
            if (!window || window == ignore || !window->mapped() || !window->acceptsInput() || window->isHidden())
                return false;

            // X11 override-redirect windows (menus, tooltips) can be click
            // targets without accepting focus. Keep them hittable while they
            // are floating, as CViewHitTester does.
            const bool KEEP_OVERRIDE_REDIRECT = window->isFloating() && window->backend().traits().overrideRedirect;
            if (!KEEP_OVERRIDE_REDIRECT && (window->shouldntFocus() || window->m_ruleApplicator->noFocus().valueOrDefault()))
                return false;

            if (configInt("general:modal_parent_blocking", 1) != 0 && !window->backend().isX11() && window->backend().traits().hasModalChild)
                return false;

            return window->m_workspace && window->m_workspace->visible();
        }

        // Tiled popups are replayed above the floating pass, so the window
        // owning a popup under the pointer owns the click even when a floating
        // window's real box is hit first.
        PHLWINDOW tiledPopupOwnerAt(const Vector2D& pos, PHLWINDOW hit) {
            if (!tiledPopupsAboveFloating() || !hit || !Desktop::windowState())
                return nullptr;
            if (!fieldCandidate(hit) || (hit->m_state & Desktop::View::WINDOW_STATE_PINNED))
                return nullptr;

            const auto WORKSPACE = hit->m_workspace;
            if (!WORKSPACE || !WORKSPACE->visible() || Fullscreen::controller()->hasFullscreen(WORKSPACE))
                return nullptr;

            const auto  MONITOR = hit->m_monitor.lock();
            const auto& WINDOWS = Desktop::windowState()->windows();
            for (auto it = WINDOWS.rbegin(); it != WINDOWS.rend(); ++it) {
                const auto WINDOW = *it;
                if (!interactiveCandidate(WINDOW) || WINDOW->isFloating())
                    continue;
                if (WINDOW->m_workspace != WORKSPACE)
                    continue;
                if (MONITOR && WINDOW->m_monitor.lock() != MONITOR)
                    continue;
                if (WINDOW->hasPopupAt(pos))
                    return WINDOW;
            }
            return nullptr;
        }

        using FnWindowAt = PHLWINDOW (*)(const Desktop::CViewHitTester*, const Vector2D&, uint16_t, PHLWINDOW);

        using FnPopupApplyPositioning = void (*)(CXDGPopupResource*, const CBox&, const Vector2D&);
        FnPopupApplyPositioning g_origPopupApplyPositioning = nullptr;

        // Hyprland constrains window-owned popups to the monitor minus its
        // reserved area. `tiled_scope = focus` reserves the stash bands there,
        // which would confine every menu to the focus band. Add only the
        // plugin's own band reservation back; real static and layer-shell
        // reservations stay in effect.
        void hookPopupApplyPositioning(CXDGPopupResource* self, const CBox& box, const Vector2D& t1coord) {
            CBox constraint = box;
            if (g_enabled) {
                if (const auto MONITOR = State::monitorState()->query().vec(t1coord).run()) {
                    const SBands B = bandsPx(MONITOR->m_size.x);
                    if (reservesStashBands(B)) {
                        constraint.x -= B.left;
                        constraint.w += B.left + B.right;
                    }
                }
            }
            static SLogThrottle THROTTLE;
            if (THROTTLE.due(std::chrono::milliseconds(100))) {
                dbg(std::format("popup pos: box=({:.1f},{:.1f},{:.1f},{:.1f}) out=({:.1f},{:.1f},{:.1f},{:.1f}) t1=({:.1f},{:.1f}) tiled={}",
                                box.x, box.y, box.w, box.h, constraint.x, constraint.y, constraint.w, constraint.h, t1coord.x, t1coord.y, g_cfg.tiledScope));
            }
            g_origPopupApplyPositioning(self, constraint, t1coord);
        }

        // Popups are not scaled. A top-level popup belongs to the window's
        // surface, so it must open at the point that surface occupies in the
        // drawn window, not at the real parent coordinate. Nested popups are
        // relative to their parent popup and inherit its shift automatically.
        using FnCoordsRelativeToParent = Vector2D (*)(const Desktop::View::CPopup*);
        FnCoordsRelativeToParent g_origCoordsRelativeToParent = nullptr;

        Vector2D hookCoordsRelativeToParent(const Desktop::View::CPopup* self) {
            if (!self)
                return {};
            Vector2D out = g_origCoordsRelativeToParent(self);
            if (!g_enabled)
                return out;

            const auto WINDOW = self->windowOwner();
            if (!fieldCandidate(WINDOW))
                return out;

            const double scale = visualScale(WINDOW);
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
            if (!POPUP)
                return out;

            const auto WINDOW_ROLE = dynamicPointerCast<CXDGSurfaceRole>(WINDOW->wlSurface()->resource()->m_role);
            const auto WINDOW_XDG  = WINDOW_ROLE ? WINDOW_ROLE->m_xdgSurface.lock() : nullptr;
            if (!WINDOW_XDG)
                return out;

            SP<CXDGSurfaceResource> topXdg = XDG;
            for (auto parentXdg = POPUP->m_parent.lock(); parentXdg && parentXdg != WINDOW_XDG;) {
                const auto PARENT_POPUP = parentXdg->m_popup.lock();
                if (!PARENT_POPUP)
                    break;
                topXdg   = parentXdg;
                parentXdg = PARENT_POPUP->m_parent.lock();
            }

            Vector2D topOffset = out;
            if (topXdg != XDG) {
                const auto TOP_SURFACE = Desktop::View::CWLSurface::fromResource(topXdg->m_surface.lock());
                const auto TOP_VIEW    = TOP_SURFACE ? TOP_SURFACE->view() : nullptr;
                const auto TOP_POPUP   = TOP_VIEW ? Desktop::View::CPopup::fromView(TOP_VIEW) : nullptr;
                if (!TOP_POPUP)
                    return out;
                topOffset = g_origCoordsRelativeToParent(TOP_POPUP.get());
            }

            const CBox FIELD = windowFieldBox(WINDOW);
            // The shift must move the popup's *real* anchor onto its drawn
            // position: drawn = centre + (real - centre) * scale. The pointer is
            // not that anchor: the popup is positioned relative to the real
            // (unscaled) window, while the client's local anchor came from the
            // mapped pointer. Using the pointer as the anchor left menus at
            // 25% width 41 px off (the window-centre case happened to agree,
            // which is why the CSD test passed).
            const Vector2D REAL_ANCHOR = WINDOW->position(Desktop::View::IGeometric::GEOMETRIC_CURRENT) + WINDOW->presentation().floatingOffset() -
                                         WINDOW->backend().geometry().box.pos() + topOffset;
            const Vector2D CENTRE = FIELD.middle();
            const Vector2D SHIFT  = (REAL_ANCHOR - CENTRE) * (scale - 1.0);

            static SLogThrottle THROTTLE;
            if (THROTTLE.due(std::chrono::milliseconds(250))) {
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

            // A priority dialog is the only thing that call may return.
            if (properties & Desktop::View::FOCUS_PRIORITY)
                return window;

            if (window->isFloating() && !(properties & Desktop::View::FLOATING_ONLY)) {
                const auto POPUP_OWNER = tiledPopupOwnerAt(pos, window);
                if (POPUP_OWNER && POPUP_OWNER != ignore)
                    return POPUP_OWNER;
            }

            // The compositor's hit is either drawn where it is, or it is not a
            // floating window this plugin scales: nothing to fall through.
            if (!fieldCandidate(window) || pointInVisualBox(window, pos))
                return window;

            // The top hit only proves its *real* box contains the point; where
            // a scaled window is not drawn, the press belongs to the window
            // below it. windowAt(pos, ignore) can only exclude one window, so
            // two overlapping dead areas make it return the same pair forever
            // (A, B, A, B, ...) and the window below is never reached. Walk the
            // view order below the first hit instead.
            const auto& WINDOWS = Desktop::windowState()->windows();
            const auto  HIT_MONITOR = State::monitorState()->query().vec(pos).run();
            const auto  HIT_WORKSPACE = HIT_MONITOR ? (HIT_MONITOR->m_activeSpecialWorkspace ? HIT_MONITOR->m_activeSpecialWorkspace : HIT_MONITOR->m_activeWorkspace)
                                                    : window->m_workspace;
            auto        it      = std::find(WINDOWS.begin(), WINDOWS.end(), window);
            if (it == WINDOWS.end())
                return nullptr;

            while (it != WINDOWS.begin()) {
                --it;
                const auto CANDIDATE = *it;
                if (!interactiveCandidate(CANDIDATE, ignore))
                    continue;

                if (!CANDIDATE->isFloating()) {
                    if (properties & Desktop::View::FLOATING_ONLY)
                        continue;
                    if (HIT_WORKSPACE && (CANDIDATE->m_workspace != HIT_WORKSPACE || Fullscreen::controller()->hasFullscreen(HIT_WORKSPACE)))
                        continue;
                    if (!CANDIDATE->layoutBox().containsPoint(pos))
                        continue;
                    return CANDIDATE;
                }

                if (!(CANDIDATE->m_state & Desktop::View::WINDOW_STATE_PINNED) && HIT_WORKSPACE && CANDIDATE->m_workspace != HIT_WORKSPACE)
                    continue;
                if ((CANDIDATE->m_state & Desktop::View::WINDOW_STATE_PINNED) && !(properties & Desktop::View::ALLOW_FLOATING))
                    continue;
                if (!CANDIDATE->getWindowBoxUnified(properties).containsPoint(pos) && !CANDIDATE->hasPopupAt(pos))
                    continue;
                if (pointInVisualBox(CANDIDATE, pos))
                    return CANDIDATE;
            }

            // A tiled window is always drawn below every floating window, but
            // it can sit at a later index in the window list when it was raised
            // most recently. The walk above only looks below the hit's index,
            // so consider every tiled window once the floating dead areas are
            // exhausted.
            if (!(properties & Desktop::View::FLOATING_ONLY)) {
                if (HIT_WORKSPACE && !Fullscreen::controller()->hasFullscreen(HIT_WORKSPACE)) {
                    for (auto it = WINDOWS.rbegin(); it != WINDOWS.rend(); ++it) {
                        const auto CANDIDATE = *it;
                        if (!interactiveCandidate(CANDIDATE, ignore) || CANDIDATE->isFloating())
                            continue;
                        if (CANDIDATE->m_workspace != HIT_WORKSPACE)
                            continue;
                        if (HIT_MONITOR && CANDIDATE->m_monitor.lock() != HIT_MONITOR)
                            continue;
                        if (!CANDIDATE->layoutBox().containsPoint(pos))
                            continue;
                        return CANDIDATE;
                    }
                }
            }

            return nullptr;
        }

        // Touch and drag-and-drop carry surface-local coordinates too.
        using FnTouchDown = void (*)(CWLTouchResource*, SP<CWLSurfaceResource>, uint32_t, int32_t, const Vector2D&);
        FnTouchDown g_origTouchDown = nullptr;

        void hookTouchDown(CWLTouchResource* self, SP<CWLSurfaceResource> surface, uint32_t time, int32_t id, const Vector2D& local) {
            g_origTouchDown(self, surface, time, id, remapLocal(surface, local));
        }

        using FnTouchMotion = void (*)(CWLTouchResource*, uint32_t, int32_t, const Vector2D&);
        FnTouchMotion g_origTouchMotion = nullptr;

        void hookTouchMotion(CWLTouchResource* self, uint32_t time, int32_t id, const Vector2D& local) {
            const auto SURFACE = g_pSeatManager ? g_pSeatManager->m_state.touchFocus.lock() : nullptr;
            g_origTouchMotion(self, time, id, remapLocal(SURFACE, local));
        }

        std::unordered_map<CWLDataDeviceResource*, WP<CWLSurfaceResource>> g_dataEntered;

        using FnDataEnter = void (*)(CWLDataDeviceResource*, uint32_t, SP<CWLSurfaceResource>, const Vector2D&, SP<IDataOffer>);
        FnDataEnter g_origDataEnter = nullptr;

        void hookDataEnter(CWLDataDeviceResource* self, uint32_t serial, SP<CWLSurfaceResource> surface, const Vector2D& local, SP<IDataOffer> offer) {
            g_dataEntered[self] = surface;
            g_origDataEnter(self, serial, surface, remapLocal(surface, local), offer);
        }

        using FnDataMotion = void (*)(CWLDataDeviceResource*, uint32_t, const Vector2D&);
        FnDataMotion g_origDataMotion = nullptr;

        void hookDataMotion(CWLDataDeviceResource* self, uint32_t time, const Vector2D& local) {
            SP<CWLSurfaceResource> surface;
            if (const auto ENTERED = g_dataEntered.find(self); ENTERED != g_dataEntered.end())
                surface = ENTERED->second.lock();
            g_origDataMotion(self, time, remapLocal(surface, local));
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
        Vector2D clampDrawnX(PHLWINDOW window, const Vector2D& pos, const Vector2D& mousePos, PHLMONITOR monitor, const SUsableEdges& edges) {
            if (!monitor)
                return pos;

            if (visualScale(window) >= 0.999)
                return pos;

            // Let the drag leave the monitor horizontally when the cursor does,
            // so moving a window to an adjacent output still works.
            if (mousePos.x < monitor->m_position.x || mousePos.x > monitor->m_position.x + monitor->m_size.x)
                return pos;

            const CBox FIELD = windowFieldBox(window);
            if (FIELD.w <= 0)
                return pos;

            if (!edges.clampLeft && !edges.clampRight)
                return pos;

            // The effective scale keeps the drawn box inside the usable edge by
            // pinning its outer edge and shrinking it. Stop the real centre when
            // even the minimum scale can no longer fit; this is the fully
            // squeezed position at the edge, not the old 1:1 position.
            const Vector2D CURRENT     = window->position(Desktop::View::IGeometric::GEOMETRIC_CURRENT);
            const double   fieldOffset = CURRENT.x - FIELD.x;
            const double   minS        = minScale();
            const double   centreLocal = pos.x - monitor->m_position.x - fieldOffset + FIELD.w / 2.0;
            const double   minCentre   = edges.left + FIELD.w * minS / 2.0;
            const double   maxCentre   = edges.right - FIELD.w * minS / 2.0;

            double clampedCentre = centreLocal;
            if (edges.clampLeft && edges.clampRight)
                clampedCentre = maxCentre < minCentre ? (minCentre + maxCentre) / 2.0 : std::clamp(centreLocal, minCentre, maxCentre);
            else if (edges.clampLeft)
                clampedCentre = std::max(centreLocal, minCentre);
            else
                clampedCentre = std::min(centreLocal, maxCentre);

            Vector2D out = pos;
            out.x        = clampedCentre + monitor->m_position.x + fieldOffset - FIELD.w / 2.0;
            return out;
        }

        using FnDragMouseMove = void (*)(Layout::Supplementary::CDragStateController*, const Vector2D&);
        FnDragMouseMove g_origDragMouseMove = nullptr;

        // The point under the cursor on the *drawn* window, in full-box-local
        // coordinates. The real drag hotspot is in real-geometry coordinates;
        // using it would make the cursor slide off the grabbed pixel as the
        // window scales.
        double solveFieldScale(double anchorX, double a, PHLMONITOR monitor, double previous, double fieldWidth, const SUsableEdges& edges) {
            return math::solveDragScale(g_cfg.shape, anchorX - monitor->m_position.x, a, monitor->m_size.x, previous, fieldWidth, edges);
        }

        void storeDragHotspot(PHLWINDOW window) {
            // Drop any previous drag override before reading the box or scale,
            // otherwise the hotspot is computed for one size and drawn at
            // another on the first move.
            clearWindowScaleOverride(window);

            const CBox     box   = windowFieldBox(window);
            const Vector2D mouse = g_pInputManager ? g_pInputManager->getMouseCoordsInternal() : Vector2D{};
            const double   scale = visualScale(window);

            const Vector2D drawnTopLeft = scaledFieldBox(box, scale).pos();
            auto&          drag         = dragSession();
            drag.kind                   = EDragKind::Move;
            drag.window                 = window;
            drag.hotspot                = (mouse - drawnTopLeft) * (1.0 / scale);
            drag.scale                  = scale;
        }

        constexpr double DRAWN_GRAB_AREA = 12.0;

        PHLWINDOW scaledWindowNearDrawnBorder(const Vector2D& pos) {
            const auto& ALL = Desktop::windowState()->windows();
            for (auto it = ALL.rbegin(); it != ALL.rend(); ++it) {
                const auto W = *it;
                if (!W || !fieldCandidate(W) || !interactiveCandidate(W))
                    continue;
                if (W->backend().traits().overrideRedirect)
                    continue;
                // A widget is often only a few dozen logical pixels at its
                // stash scale, so the whole drawn box is inside the resize
                // ring. Resizing it there would make it impossible to drag
                // back out; widgets are moved, not edge-resized.
                if (widgetsIsWidget(W))
                    continue;
                const auto MONITOR = W->m_monitor.lock();
                if (!MONITOR || !CBox{MONITOR->m_position, MONITOR->m_size}.containsPoint(pos))
                    continue;
                const double scale = visualScale(W);
                if (scale >= 0.999)
                    continue;

                const CBox drawn = windowDrawnBox(W);
                const CBox grab  = drawn.copy().expand(DRAWN_GRAB_AREA);
                if (!grab.containsPoint(pos))
                    continue;
                if (W->hasPopupAt(pos))
                    continue;

                // Only the scaled decoration border may be grabbed inside the
                // drawn box. The client's content keeps its clicks; a 2 px
                // inner tolerance still covers a border that rounds to zero.
                const CBox FIELD   = windowFieldBox(W);
                const CBox CONTENT = W->geometricBox(Desktop::View::IGeometric::GEOMETRIC_CURRENT);
                if (CONTENT.w > 0 && CONTENT.h > 0) {
                    const CBox CONTENT_DRAWN{drawn.x + (CONTENT.x - FIELD.x) * scale, drawn.y + (CONTENT.y - FIELD.y) * scale, CONTENT.w * scale,
                                             CONTENT.h * scale};
                    constexpr double INNER = 2.0;
                    const bool       NEAR_EDGE = pos.x <= drawn.x + INNER || pos.x >= drawn.x + drawn.w - INNER || pos.y <= drawn.y + INNER ||
                                           pos.y >= drawn.y + drawn.h - INNER;
                    if (CONTENT_DRAWN.containsPoint(pos) && !NEAR_EDGE)
                        continue;
                }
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

        using FnMouseDownNormal = void (*)(CInputManager*, const IPointer::SButtonEvent&, SP<IPointer>);
        FnMouseDownNormal g_origMouseDownNormal = nullptr;

        void hookMouseDownNormal(CInputManager* self, const IPointer::SButtonEvent& e, SP<IPointer> mouse) {
            const bool LOCKED = g_pSessionLockManager && g_pSessionLockManager->isSessionLocked();
            if (g_enabled && !LOCKED && !self->m_lastFocusOnLS && configInt("general:resize_on_border", 0) != 0 &&
                e.state == WL_POINTER_BUTTON_STATE_PRESSED && e.button == BTN_LEFT && g_layoutManager) {
                if (g_layoutManager->dragController() && g_layoutManager->dragController()->target()) {
                    g_origMouseDownNormal(self, e, mouse);
                    return;
                }
                const Vector2D POS = g_pInputManager ? g_pInputManager->getMouseCoordsInternal() : Vector2D{};
                if (const auto WINDOW = scaledWindowNearDrawnBorder(POS)) {
                    if (!WINDOW->presentation().checkInputOnDecorations(INPUT_TYPE_BUTTON, POS, e) && !tiledPopupOwnerAt(POS, WINDOW)) {
                        const auto CORNER = drawnCorner(windowDrawnBox(WINDOW), POS);
                        if (CORNER != Layout::CORNER_NONE) {
                            if (const auto FOCUS = Desktop::focusState())
                                FOCUS->fullWindowFocus(WINDOW, Desktop::FOCUS_REASON_CLICK_DOWN);
                            g_layoutManager->beginDragTarget(WINDOW->layoutTarget(), MBIND_RESIZE, CORNER);
                            return;
                        }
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

            clearDragHotspot();
            auto& DRAG = dragSession();
            widgetsDragBegin(g_enabled && mode == MBIND_MOVE && WINDOW && WAS_FLOATING ? WINDOW : nullptr);

            if (g_enabled && WAS_FLOATING && WINDOW && mode == MBIND_RESIZE && forcedEdge && *forcedEdge != Layout::CORNER_NONE) {
                const double scale = visualScale(WINDOW);
                if (scale < 0.999) {
                    const CBox FIELD   = windowFieldBox(WINDOW);
                    const CBox CONTENT = WINDOW->geometricBox(Desktop::View::IGeometric::GEOMETRIC_CURRENT);
                    DRAG.kind          = EDragKind::Resize;
                    DRAG.window        = WINDOW;
                    DRAG.startDrawn    = windowDrawnBox(WINDOW);
                    DRAG.startMouse    = g_pInputManager ? g_pInputManager->getMouseCoordsInternal() : Vector2D{};
                    DRAG.extentTopLeft = {FIELD.x - CONTENT.x, FIELD.y - CONTENT.y};
                    DRAG.extentBottomRight = {(FIELD.x + FIELD.w) - (CONTENT.x + CONTENT.w), (FIELD.y + FIELD.h) - (CONTENT.y + CONTENT.h)};
                    DRAG.corner            = *forcedEdge;
                    return;
                }
            }

            if (!g_enabled || mode != MBIND_MOVE || !WINDOW || !WAS_FLOATING)
                return;

            storeDragHotspot(WINDOW);
        }

        void applyDrawnResize(Layout::Supplementary::CDragStateController* self, const Vector2D& mousePos) {
            auto& DRAG = dragSession();

            const auto TARGET = self->target();
            const auto WINDOW = DRAG.window.lock();
            if (!TARGET || !WINDOW || TARGET->window() != WINDOW)
                return;

            const auto MONITOR = WINDOW->m_monitor.lock();
            if (!MONITOR)
                return;

            const Vector2D delta = mousePos - DRAG.startMouse;
            CBox           drawn = DRAG.startDrawn;

            if (Layout::edgeLeft(DRAG.corner)) {
                drawn.x += delta.x;
                drawn.w -= delta.x;
            } else if (Layout::edgeRight(DRAG.corner))
                drawn.w += delta.x;

            if (Layout::edgeTop(DRAG.corner)) {
                drawn.y += delta.y;
                drawn.h -= delta.y;
            } else if (Layout::edgeBottom(DRAG.corner))
                drawn.h += delta.y;

            const double currentScale = visualScale(WINDOW);
            const double minDrawnW    = 20.0 * currentScale;
            const double minDrawnH    = 20.0 * currentScale;
            if (drawn.w < minDrawnW) {
                if (Layout::edgeLeft(DRAG.corner))
                    drawn.x += drawn.w - minDrawnW;
                drawn.w = minDrawnW;
            }
            if (drawn.h < minDrawnH) {
                if (Layout::edgeTop(DRAG.corner))
                    drawn.y += drawn.h - minDrawnH;
                drawn.h = minDrawnH;
            }

            const Vector2D CENTRE = drawn.middle();
            const double   scale  = scaleAt(CENTRE.x - MONITOR->m_position.x, MONITOR->m_size.x);
            const double   fieldW = drawn.w / scale;
            const double   fieldH = drawn.h / scale;
            const double   fieldX = CENTRE.x - fieldW / 2.0;
            const double   fieldY = CENTRE.y - fieldH / 2.0;
            const double   realW  = std::max(1.0, fieldW - DRAG.extentTopLeft.x - DRAG.extentBottomRight.x);
            const double   realH  = std::max(1.0, fieldH - DRAG.extentTopLeft.y - DRAG.extentBottomRight.y);
            const Vector2D realPos = {fieldX + DRAG.extentTopLeft.x, fieldY + DRAG.extentTopLeft.y};

            TARGET->setPositionGlobal(CBox{realPos.x, realPos.y, realW, realH});
            TARGET->warpPositionSize();
            if (g_pHyprRenderer)
                g_pHyprRenderer->damageWindow(WINDOW);
        }

        void applyMoveDrag(Layout::Supplementary::CDragStateController* self, PHLWINDOW beforeWindow, const Vector2D& before,
                           const Vector2D& mousePos) {
            auto& DRAG = dragSession();

            const auto TARGET = self->target();
            const auto WINDOW = TARGET ? TARGET->window() : nullptr;
            if (!WINDOW || WINDOW != beforeWindow || DRAG.kind != EDragKind::Move || DRAG.window.lock() != WINDOW)
                return;

            const Vector2D size = WINDOW->size(Desktop::View::IGeometric::GEOMETRIC_GOAL);
            const Vector2D pos  = WINDOW->position(Desktop::View::IGeometric::GEOMETRIC_GOAL);
            if (pos == before)
                return;

            // Keep the drawn grab point under the pointer: the real centre is
            // the solved equilibrium for the cursor, the field scale at that
            // centre, and the stored drawn hotspot.
            Vector2D desired = pos;
            Vector2D fieldOffset{};
            Vector2D extent{};
            // Widgets render at 1:1, so a field solve here would move the card
            // by (1 - s) times the off-centre grab distance.
            const bool         WIDGET  = DRAG.widget;
            const auto         MONITOR = WINDOW->m_monitor.lock();
            const SUsableEdges EDGES   = MONITOR ? horizontalUsable(MONITOR) : SUsableEdges{};

            if (MONITOR) {
                const CBox box = windowFieldBox(WINDOW);
                // The field box is derived from the current geometry, so the
                // window position in the same space is the current one. GOAL can
                // carry a staged transaction that has not been applied yet.
                fieldOffset = WINDOW->position(Desktop::View::IGeometric::GEOMETRIC_CURRENT) - box.pos();
                extent      = box.size();
                const double a = extent.x / 2.0 - DRAG.hotspot.x;

                // Use the scale from the previous solution, not the scale at
                // the position Hyprland's own drag code just wrote. On the
                // first motion there is no override yet, so visualScale() can
                // point at a different branch/root and make the first pixel
                // jump; subsequent motions then look fine.
                const double previous = DRAG.scale;
                const double scale    = WIDGET ? 1.0 : solveFieldScale(mousePos.x, a, MONITOR, previous, extent.x, EDGES);
                if (!WIDGET) {
                    DRAG.scale = scale;
                    setWindowScaleOverride(WINDOW, scale);
                }
                const Vector2D topLeft = mousePos - DRAG.hotspot * scale - extent * (1.0 - scale) / 2.0;
                desired                = topLeft + fieldOffset;
            }

            const Vector2D clamped = clampDrawnX(WINDOW, desired, mousePos, MONITOR, EDGES);

            // Reconcile the drawn scale with the geometry that will actually be
            // written. Clamping at a screen edge moves the centre, which changes
            // the field scale; leaving the pre-clamp override would make the
            // window grow at release.
            if (!WIDGET && extent.x > 0) {
                if (!MONITOR)
                    return;
                const Vector2D fieldTopLeft = clamped - fieldOffset;
                const Vector2D centre       = fieldTopLeft + extent / 2.0;
                const double   finalScale =
                    math::effectiveScaleAt(g_cfg.shape, centre.x - MONITOR->m_position.x, MONITOR->m_size.x, extent.x, EDGES);
                if (std::abs(finalScale - visualScale(WINDOW)) > 1e-4)
                    setWindowScaleOverride(WINDOW, finalScale);
                DRAG.scale = visualScale(WINDOW);
            }

            // Positive when the unclamped drag asks to go further right than
            // the usable edge allows; negative on the left. A widget switch
            // needs the window to be at its minimum scale *and* pushed past
            // the clamp, not merely touching the edge while still shrinking.
            widgetsDragMotion(WINDOW, desired.x - clamped.x);

            // A widget switch ends the gesture or hands it to the restored
            // original. Writing geometry to the old target after that would
            // move a window the gesture no longer owns.
            if (dragSession().kind != EDragKind::Move || dragSession().window.lock() != WINDOW)
                return;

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

        void hookDragMouseMove(Layout::Supplementary::CDragStateController* self, const Vector2D& mousePos) {
            const auto     BEFORE_TARGET = self->target();
            const auto     BEFORE_WINDOW = BEFORE_TARGET ? BEFORE_TARGET->window() : nullptr;
            const Vector2D BEFORE        = BEFORE_WINDOW ? BEFORE_WINDOW->position(Desktop::View::IGeometric::GEOMETRIC_GOAL) : Vector2D{};

            g_origDragMouseMove(self, mousePos);

            auto& DRAG = dragSession();
            if (g_enabled && DRAG.kind == EDragKind::Resize && self->mode() == MBIND_RESIZE) {
                if (self->dragThresholdReached())
                    applyDrawnResize(self, mousePos);
                return;
            }

            if (!g_enabled || self->mode() != MBIND_MOVE || !self->dragThresholdReached())
                return;

            applyMoveDrag(self, BEFORE_WINDOW, BEFORE, mousePos);

            if (self->mode() != MBIND_MOVE) {
                refreshRowHighlights(nullptr);
                return;
            }
            const auto TARGET = self->target();
            refreshRowHighlights(TARGET ? TARGET->window() : nullptr);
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
            const double S       = visualScale(w);
            const CBox   DRAWN   = scaledFieldBox(FIELD, S);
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

    template <typename Fn>
    bool installHook(HANDLE handle, const char* name, const char* signature, void* replacement, Fn& original) {
        for (const auto& match : HyprlandAPI::findFunctionsByName(handle, name)) {
            if (!match.demangled.contains(signature))
                continue;
            const auto hook = HyprlandAPI::createFunctionHook(handle, match.address, replacement);
            if (hook && hook->hook()) {
                original = reinterpret_cast<Fn>(hook->m_original);
                return true;
            }
        }
        return false;
    }

    bool installInputHooks(HANDLE handle) {
        bool installed = true;

        const auto require = [&](bool ok) { installed = installed && ok; };
        const auto optional = [](bool ok, const char* what) {
            if (!ok)
                dbg(std::format("input: {} hook missing", what));
        };

        require(installHook(handle, "setPointerFocus", "CSeatManager::setPointerFocus", reinterpret_cast<void*>(&hookSetPointerFocus), g_origSetPointerFocus));
        require(installHook(handle, "sendMotion", "CWLPointerResource::sendMotion", reinterpret_cast<void*>(&hookPointerSendMotion), g_origPointerSendMotion));
        require(installHook(handle, "windowAt", "CViewHitTester::windowAt(", reinterpret_cast<void*>(&hookWindowAt), g_origWindowAt));
        require(installHook(handle, "mouseMove", "CDragStateController::mouseMove", reinterpret_cast<void*>(&hookDragMouseMove), g_origDragMouseMove));
        require(installHook(handle, "dragBegin", "CDragStateController::dragBegin", reinterpret_cast<void*>(&hookDragBegin), g_origDragBegin));

        optional(installHook(handle, "sendDown", "CWLTouchResource::sendDown", reinterpret_cast<void*>(&hookTouchDown), g_origTouchDown), "touch down");
        optional(installHook(handle, "sendMotion", "CWLTouchResource::sendMotion", reinterpret_cast<void*>(&hookTouchMotion), g_origTouchMotion), "touch motion");
        optional(installHook(handle, "sendEnter", "CWLDataDeviceResource::sendEnter", reinterpret_cast<void*>(&hookDataEnter), g_origDataEnter), "data enter");
        optional(installHook(handle, "sendMotion", "CWLDataDeviceResource::sendMotion", reinterpret_cast<void*>(&hookDataMotion), g_origDataMotion), "data motion");
        optional(installHook(handle, "sendLeave", "CWLDataDeviceResource::sendLeave", reinterpret_cast<void*>(&hookDataLeave), g_origDataLeave), "data leave");
        optional(installHook(handle, "processMouseDownNormal", "CInputManager::processMouseDownNormal", reinterpret_cast<void*>(&hookMouseDownNormal), g_origMouseDownNormal),
                 "processMouseDownNormal");
        optional(installHook(handle, "applyPositioning", "CXDGPopupResource::applyPositioning", reinterpret_cast<void*>(&hookPopupApplyPositioning), g_origPopupApplyPositioning),
                 "CXDGPopupResource::applyPositioning");
        optional(installHook(handle, "coordsRelativeToParent", "CPopup::coordsRelativeToParent", reinterpret_cast<void*>(&hookCoordsRelativeToParent), g_origCoordsRelativeToParent),
                 "popup coords");

        dbg(std::format("input: hooks pointer={} touchDown={} touchMotion={} dataEnter={} dataMotion={} dataLeave={} popup={} pos={} mouseDown={}",
                        g_origSetPointerFocus ? "yes" : "no", g_origTouchDown ? "yes" : "no", g_origTouchMotion ? "yes" : "no",
                        g_origDataEnter ? "yes" : "no", g_origDataMotion ? "yes" : "no", g_origDataLeave ? "yes" : "no",
                        g_origCoordsRelativeToParent ? "yes" : "no", g_origPopupApplyPositioning ? "yes" : "no", g_origMouseDownNormal ? "yes" : "no"));

        return installed;
    }

    void clearDragHotspot() {
        auto& DRAG = dragSession();
        if (DRAG.kind == EDragKind::Move) {
            if (const auto WINDOW = DRAG.window.lock())
                clearWindowScaleOverride(WINDOW);
        }
        DRAG.reset();
    }

    void endDragSession() {
        widgetsDragEnded();
        clearHighlights();
        clearDragHotspot();
    }

}
