#pragma once

#include <hyprland/src/desktop/DesktopTypes.hpp>

#include <hyprutils/math/Box.hpp>
#include <hyprutils/math/Vector2D.hpp>

namespace ultrabolic {

    enum class EDragKind {
        None,
        Move,
        Resize,
    };

    // One gesture at a time. Input writes the move/resize fields, widgets marks
    // the window as a card, and teardown clears the whole record once.
    struct SDragSession {
        EDragKind    kind = EDragKind::None;
        PHLWINDOWREF window;
        bool         widget = false;

        Hyprutils::Math::Vector2D hotspot;
        double                      scale = 1.0;

        Hyprutils::Math::CBox     startDrawn;
        Hyprutils::Math::Vector2D startMouse;
        Hyprutils::Math::Vector2D extentTopLeft;
        Hyprutils::Math::Vector2D extentBottomRight;
        int                       corner = 0;

        void reset() {
            *this = SDragSession{};
        }
    };

    SDragSession& dragSession();

}
