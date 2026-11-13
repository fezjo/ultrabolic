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
            if (g_cfg.tiledScope == 1) {
                const auto BANDS = bandsPx(monitor->m_size.x);
                if (BANDS.center > 0.5) {
                    left  = BANDS.left;
                    right = BANDS.right;
                }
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

    }

    bool installLayoutHook(HANDLE handle) {
        for (const auto& match : HyprlandAPI::findFunctionsByName(handle, "applyMonitorRule")) {
            if (!match.demangled.contains("CMonitor::applyMonitorRule("))
                continue;

            const auto hook = HyprlandAPI::createFunctionHook(handle, match.address, reinterpret_cast<void*>(&hookApplyMonitorRule));
            if (hook && hook->hook()) {
                g_origApplyMonitorRule = reinterpret_cast<FnApplyMonitorRule>(hook->m_original);
                return true;
            }
        }
        return false;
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
        for (const auto& monitor : State::monitorState()->monitors()) {
            if (!monitor)
                continue;

            const auto RULE = monitor->m_activeMonitorRule.m_reservedArea;
            monitor->m_reservedArea.setStatic(RULE);
            if (g_layoutManager)
                g_layoutManager->invalidateMonitorGeometries(monitor);
        }
        g_applied.clear();
    }

    void forgetLayoutMonitor(Monitor::CMonitor* monitor) {
        g_applied.erase(monitor);
    }

}
