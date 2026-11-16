#pragma once

#include <hyprland/src/desktop/view/window/Window.hpp>
#include <hyprland/src/desktop/view/window/WindowPresentation.hpp>
#include <hyprland/src/render/decorations/DecorationPositioner.hpp>

#include <algorithm>

namespace ultrabolic {

    // The box the field treats as "the window": the main surface plus its own
    // decorations. This deliberately mirrors CWindow::getFullWindowBoundingBox()
    // without the popup-tree extents. A menu or dialog is a popup and must not
    // change the window's field anchor or scale, otherwise the drawn window
    // would grow and re-anchor while the menu is open.
    inline CBox windowFieldBox(PHLWINDOW window) {
        if (!window)
            return {};

        if (window->m_ruleApplicator->dimAround().valueOrDefault()) {
            if (const auto MONITOR = window->m_monitor.lock(); MONITOR)
                return {MONITOR->m_position.x, MONITOR->m_position.y, MONITOR->m_size.x, MONITOR->m_size.y};
        }

        const int   BORDERSIZE = window->presentation().borderSize();
        SBoxExtents extents    = {.topLeft = {BORDERSIZE + 2, BORDERSIZE + 2}, .bottomRight = {BORDERSIZE + 2, BORDERSIZE + 2}};

        if (g_pDecorationPositioner) {
            const auto DECORATIONS = g_pDecorationPositioner->getWindowDecorationExtents(window);
            extents.topLeft.x      = std::max(extents.topLeft.x, DECORATIONS.topLeft.x);
            extents.topLeft.y      = std::max(extents.topLeft.y, DECORATIONS.topLeft.y);
            extents.bottomRight.x  = std::max(extents.bottomRight.x, DECORATIONS.bottomRight.x);
            extents.bottomRight.y  = std::max(extents.bottomRight.y, DECORATIONS.bottomRight.y);
        }

        CBox box = window->geometricBox(Desktop::View::IGeometric::GEOMETRIC_CURRENT);
        box.addExtents(extents);
        return box;
    }

    // Centre-anchored scaling of a field box. This is the single definition of
    // the drawn box used by rendering, hit testing, drag and widgets.
    inline CBox scaledFieldBox(const CBox& field, double scale) {
        return CBox{field.x + (1.0 - scale) * field.w / 2.0, field.y + (1.0 - scale) * field.h / 2.0, field.w * scale, field.h * scale};
    }

    // Drawn box at the staged goal position. Widget edge checks must see the
    // position the current drag is about to write, not the previous frame.
    inline CBox windowDrawnBoxAtGoal(PHLWINDOW window, double scale) {
        if (!window)
            return {};
        CBox field = windowFieldBox(window);
        const CBox CURRENT = window->geometricBox(Desktop::View::IGeometric::GEOMETRIC_CURRENT);
        const CBox GOAL    = window->geometricBox(Desktop::View::IGeometric::GEOMETRIC_GOAL);
        field.translate(GOAL.pos() - CURRENT.pos());
        return scaledFieldBox(field, scale);
    }

}
