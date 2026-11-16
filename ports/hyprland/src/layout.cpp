#include "common.hpp"

#include <hyprland/src/desktop/reserved/ReservedArea.hpp>
#include <hyprland/src/layout/LayoutManager.hpp>

#include <unordered_map>
#include <utility>

namespace ultrabolic {

    namespace {

        struct SReservation {
            double top = 0, right = 0, bottom = 0, left = 0;

            bool operator==(const SReservation&) const = default;
        };

        std::unordered_map<Monitor::CMonitor*, SReservation> g_applied;

        SReservation desiredReservation(PHLMONITOR monitor) {
            if (!monitor)
                return {};
            const auto RULE = monitor->m_activeMonitorRule.m_reservedArea;

            double left = 0, right = 0;
            const SBands BANDS = bandsPx(monitor->m_size.x);
            if (reservesStashBands(BANDS)) {
                left  = BANDS.left;
                right = BANDS.right;
            }

            return {.top = RULE.top(), .right = RULE.right() + right, .bottom = RULE.bottom(), .left = RULE.left() + left};
        }

        void applyReservation(PHLMONITOR monitor) {
            if (!monitor)
                return;

            const SReservation WANTED = desiredReservation(monitor);
            const auto         FOUND  = g_applied.find(monitor.get());

            // Leave monitors alone until this plugin has actually reserved
            // something; otherwise loading the plugin would rewrite the user's
            // static reservations and force a re-layout.
            if (g_cfg.tiledScope != 1 && FOUND == g_applied.end())
                return;

            const bool changed = FOUND == g_applied.end() || FOUND->second != WANTED;
            if (g_cfg.tiledScope == 1 || changed)
                monitor->m_reservedArea.setStatic(Desktop::CReservedArea{WANTED.top, WANTED.right, WANTED.bottom, WANTED.left});

            g_applied[monitor.get()] = WANTED;

            if (changed && g_layoutManager)
                g_layoutManager->invalidateMonitorGeometries(monitor);
        }

        using FnApplyMonitorRule = bool (*)(Monitor::CMonitor*, Config::CMonitorRule&&);
        FnApplyMonitorRule g_origApplyMonitorRule = nullptr;

        bool hookApplyMonitorRule(Monitor::CMonitor* self, Config::CMonitorRule&& rule) {
            const bool result = g_origApplyMonitorRule(self, std::move(rule));
            if (self && g_enabled && g_cfg.tiledScope == 1)
                applyReservation(self->m_self.lock());
            return result;
        }

        // Hyprland arranges layer surfaces inside the usable box. If the stash
        // bands are present as static reserved area, a left-anchored bar or
        // sidebar is pushed to the stash horizon instead of the monitor edge.
        // Hide only this plugin's bands while layers are arranged: the layer's
        // own exclusive zone is still added, so the final tiled area after
        // restoring the bands is unchanged.
        using FnArrangeLayersForMonitor = void (*)(Render::IHyprRenderer*, const MONITORID&);
        FnArrangeLayersForMonitor g_origArrangeLayersForMonitor = nullptr;
        bool                      g_arrangingLayers           = false;

        void hookArrangeLayersForMonitor(Render::IHyprRenderer* self, const MONITORID& id) {
            if (!g_origArrangeLayersForMonitor)
                return;
            if (g_unloading || !g_enabled || g_cfg.tiledScope != 1 || g_arrangingLayers) {
                g_origArrangeLayersForMonitor(self, id);
                return;
            }

            PHLMONITOR monitor;
            for (const auto& m : State::monitorState()->monitors()) {
                if (m && m->m_id == id) {
                    monitor = m;
                    break;
                }
            }
            if (!monitor) {
                g_origArrangeLayersForMonitor(self, id);
                return;
            }

            const auto RULE = monitor->m_activeMonitorRule.m_reservedArea;

            g_arrangingLayers = true;
            monitor->m_reservedArea.setStatic(RULE);
            g_origArrangeLayersForMonitor(self, id);

            const SReservation WANTED = desiredReservation(monitor);
            monitor->m_reservedArea.setStatic(Desktop::CReservedArea{WANTED.top, WANTED.right, WANTED.bottom, WANTED.left});
            g_applied[monitor.get()] = WANTED;
            g_arrangingLayers = false;

            // The original call recalculated the monitor geometry with only the
            // static rule installed. Re-run it with the stash bands restored.
            if (g_layoutManager)
                g_layoutManager->invalidateMonitorGeometries(monitor);
        }

    }

    bool installLayoutHook(HANDLE handle) {
        bool applyInstalled   = false;
        bool arrangeInstalled = false;

        for (const auto& match : HyprlandAPI::findFunctionsByName(handle, "applyMonitorRule")) {
            if (!match.demangled.contains("CMonitor::applyMonitorRule("))
                continue;

            const auto hook = HyprlandAPI::createFunctionHook(handle, match.address, reinterpret_cast<void*>(&hookApplyMonitorRule));
            if (hook && hook->hook()) {
                g_origApplyMonitorRule = reinterpret_cast<FnApplyMonitorRule>(hook->m_original);
                applyInstalled         = true;
                break;
            }
        }

        for (const auto& match : HyprlandAPI::findFunctionsByName(handle, "arrangeLayersForMonitor")) {
            if (!match.demangled.contains("IHyprRenderer::arrangeLayersForMonitor("))
                continue;

            const auto hook = HyprlandAPI::createFunctionHook(handle, match.address, reinterpret_cast<void*>(&hookArrangeLayersForMonitor));
            if (hook && hook->hook()) {
                g_origArrangeLayersForMonitor = reinterpret_cast<FnArrangeLayersForMonitor>(hook->m_original);
                arrangeInstalled              = true;
                break;
            }
        }

        if (!applyInstalled)
            dbg("layout: applyMonitorRule hook missing");
        if (!arrangeInstalled)
            dbg("layout: arrangeLayersForMonitor hook missing");
        return applyInstalled && arrangeInstalled;
    }

    void applyTiledReservations() {
        if (g_unloading || !g_enabled)
            return;
        for (const auto& monitor : State::monitorState()->monitors()) {
            if (monitor)
                applyReservation(monitor);
        }
    }

    void dropTiledReservations() {
        for (const auto& applied : g_applied) {
            Monitor::CMonitor* monitor = applied.first;
            monitor->m_reservedArea.setStatic(monitor->m_activeMonitorRule.m_reservedArea);
            if (g_layoutManager) {
                if (const auto SELF = monitor->m_self.lock())
                    g_layoutManager->invalidateMonitorGeometries(SELF);
            }
        }
        g_applied.clear();
    }

    void forgetLayoutMonitor(Monitor::CMonitor* monitor) {
        g_applied.erase(monitor);
    }

}
