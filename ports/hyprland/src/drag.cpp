#include "drag.hpp"

namespace ultrabolic {

    namespace {
        SDragSession g_dragSession;
    }

    SDragSession& dragSession() {
        return g_dragSession;
    }

}
