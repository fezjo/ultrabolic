#include <hyprland/src/plugins/PluginAPI.hpp>
#include <hyprland/src/Compositor.hpp>
#include <hyprland/src/desktop/state/FocusState.hpp>
#include <hyprland/src/desktop/view/window/Window.hpp>
#include <hyprland/src/managers/SeatManager.hpp>
#include <hyprland/src/output/Monitor.hpp>
#include <hyprland/src/render/Renderer.hpp>
#include <hyprland/src/render/pass/RectPassElement.hpp>
#include <hyprland/src/ipc/s1/S1.hpp>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <format>
#include <string>
#include <unordered_map>
#include <vector>

inline HANDLE PHANDLE = nullptr;

static SP<IPC::Socket1::SCommand> g_pStatusCommand;

namespace {

    // Layout for the first cut: one-sided, focus band on the left, stash right.
    constexpr double FOCUS_FRACTION = 2.0 / 3.0;
    constexpr double EDGE_SCALE     = 1.0 / 9.0;

    // Exponent over the edge scale. Flat at the horizon (u = 0), unit slope at
    // the screen edge (u = 1), p(0.5) = 0.5, so the midpoint is sqrt(1/9) = 1/3.
    double exponent(double u) {
        return 4.0 * u * u - 5.0 * u * u * u + 2.0 * u * u * u * u;
    }

    double scaleAt(double x, double width) {
        const double focusEnd = width * FOCUS_FRACTION;
        if (x <= focusEnd || width <= focusEnd)
            return 1.0;
        const double u = std::clamp((x - focusEnd) / (width - focusEnd), 0.0, 1.0);
        return std::pow(EDGE_SCALE, exponent(u));
    }

    double uForScale(double s) {
        if (s >= 1.0)
            return 0.0;
        const double target = std::log(s) / std::log(EDGE_SCALE);
        double       lo = 0.0, hi = 1.0;
        for (int i = 0; i < 32; i++) {
            const double mid = (lo + hi) / 2.0;
            if (exponent(mid) < target)
                lo = mid;
            else
                hi = mid;
        }
        return (lo + hi) / 2.0;
    }

    // What the render pass decided for a window: the window keeps its real
    // geometry (so no configure is ever sent), and only drawing is shrunk.
    struct SField {
        double   s    = 1.0;
        Vector2D off  = {0, 0}; // drawn rect starts this far inside the real box
    };

    std::unordered_map<Desktop::View::CWindow*, SField> g_mField;
    bool                                                g_enabled = false;

    void dbg(const std::string& line) {
        if (FILE* f = fopen("/tmp/ultrabolic-debug.log", "a")) {
            std::fprintf(f, "%s\n", line.c_str());
            std::fclose(f);
        }
    }

    // ─── overlay ────────────────────────────────────────────────────────────
    void drawVLine(Render::CRenderContext& ctx, PHLMONITOR mon, double xLocal, CHyprColor colour, double widthPx) {
        CRectPassElement::SRectData d;
        d.box   = CBox{xLocal * mon->m_scale, 0, widthPx, mon->m_transformedSize.y};
        d.color = colour;
        Render::IHyprRenderer::addPassElement(ctx, makeUnique<CRectPassElement>(d));
    }

    // Minor verticals sit at every logical cell boundary: uniformly every CELL
    // inside the focus, then crowding as the field compresses. Cached per width.
    std::vector<double> g_vlines;
    double              g_vlinesW = -1;

    void buildVLines(double WIDTH) {
        if (g_vlinesW == WIDTH)
            return;
        g_vlinesW = WIDTH;
        g_vlines.clear();

        constexpr double CELL = 100.0;
        const double     FOCUS = WIDTH * FOCUS_FRACTION;

        for (double x = FOCUS - CELL; x > 0; x -= CELL)
            g_vlines.push_back(x);

        double a = 0.0, next = 0.0;
        for (double x = FOCUS; x < WIDTH; x += 1.0) {
            a += 1.0 / scaleAt(x, WIDTH);
            while (next <= a) {
                g_vlines.push_back(x);
                next += CELL;
            }
        }
    }

    void drawField(Render::CRenderContext& ctx, PHLMONITOR mon) {
        const double WIDTH   = mon->m_size.x;
        const double HEIGHT  = mon->m_size.y;
        const double FOCUS   = WIDTH * FOCUS_FRACTION;
        const double WIDTHPX = std::max(1.0, 1.0 * mon->m_scale);
        const double SCALE   = mon->m_scale;

        buildVLines(WIDTH);

        // every vertical identical: no major/minor hierarchy
        for (const double x : g_vlines)
            drawVLine(ctx, mon, x, CHyprColor{1.0, 1.0, 1.0, 0.060}, std::max(2.0, 2.0 * SCALE));

        drawVLine(ctx, mon, FOCUS, CHyprColor{0.47, 0.92, 0.66, 0.60}, std::max(1.0, 2.0 * SCALE));

        for (const double m : {0.80, 0.60, 0.40, 0.20, EDGE_SCALE}) {
            if (m <= EDGE_SCALE - 1e-9 || m >= 1.0)
                continue;
            drawVLine(ctx, mon, FOCUS + uForScale(m) * (WIDTH - FOCUS), CHyprColor{1.0, 0.71, 0.33, 0.30}, std::max(1.0, 2.0 * SCALE));
        }

        // Rows: a fixed logical Y, its pixel spacing scaled by the local field,
        // so each row bows toward the vertical centre as the field compresses.
        // Drawn as short segment rects because there is no line primitive.
        // Rows follow the field: a fixed logical Y, pixel spacing scaled by the
        // local scale, so they bow toward the centre and steepen at the edge.
        // The pass API only draws axis-aligned rects, so each step also covers
        // the vertical gap to the previous sample; without that the curve falls
        // apart into disconnected horizontal dashes.
        constexpr double ROW  = 100.0;
        constexpr double STEP = 8.0;
        for (int k = -5; k <= 5; k++) {
            double prevY = std::nan("");
            for (double x = 0; x <= WIDTH; x += STEP) {
                const double y = HEIGHT / 2.0 + k * ROW * scaleAt(x, WIDTH);
                if (!std::isnan(prevY)) {
                    const double TOP = std::min(prevY, y);
                    const double H   = std::max(2.0, std::abs(y - prevY) + 2.0);
                    if (TOP < HEIGHT && TOP + H > 0) {
                        CRectPassElement::SRectData d;
                        d.box   = CBox{(x - STEP) * SCALE, TOP * SCALE, STEP * SCALE, H * SCALE};
                        d.color = CHyprColor{1.0, 1.0, 1.0, 0.060};
                        Render::IHyprRenderer::addPassElement(ctx, makeUnique<CRectPassElement>(d));
                    }
                }
                prevY = y;
            }
        }
    }

    // ─── render ─────────────────────────────────────────────────────────────
    // The client is never told about the shrink: the real geometry is untouched
    // and only the value handed to the renderer is swapped for the duration of
    // the call, so the full-size surface is drawn into a smaller box.
    using FnRenderWindow = void (*)(Render::IHyprRenderer*, Render::CRenderContext&, PHLWINDOW, PHLMONITOR, const Render::SWindowRenderPresentation&,
                                    const Time::steady_tp&, bool, Render::eRenderPassMode, bool, bool);
    FnRenderWindow g_pOrigRenderWindow = nullptr;

    void hkRenderWindow(Render::IHyprRenderer* self, Render::CRenderContext& ctx, PHLWINDOW w, PHLMONITOR mon, const Render::SWindowRenderPresentation& pres,
                        const Time::steady_tp& t, bool decorate, Render::eRenderPassMode mode, bool ignorePosition, bool standalone) {
        // NOTE: swapping the box only clips the surface pass and leaves
        // decorations at full size, so it is disabled. Real scaling needs a
        // Render::IWindowTransformer (see README) whose transformedExtents()
        // returns the scaled box; renderWindow then routes the whole window
        // pass (surface and decorations) through CTransformedWindowPassElement.
        if (true || !g_enabled || !w || !mon || !w->isFloating()) {
            g_pOrigRenderWindow(self, ctx, w, mon, pres, t, decorate, mode, ignorePosition, standalone);
            return;
        }

        const Vector2D POS = w->position(Desktop::View::IGeometric::GEOMETRIC_CURRENT);
        const Vector2D SIZ = w->size(Desktop::View::IGeometric::GEOMETRIC_CURRENT);
        const double   CENTRE_X = POS.x - mon->m_position.x + SIZ.x / 2.0;
        const double   S        = scaleAt(CENTRE_X, mon->m_size.x);
        const Vector2D OFF      = (SIZ - SIZ * S) / 2.0;

        g_mField[w.get()] = {S, OFF};

        if (S >= 0.999) {
            g_pOrigRenderWindow(self, ctx, w, mon, pres, t, decorate, mode, ignorePosition, standalone);
            return;
        }

        Vector2D& size = w->sizeAnimation()->value();
        Vector2D& pos  = w->positionAnimation()->value();
        const Vector2D SAVED_SIZE = size, SAVED_POS = pos;

        size = SIZ * S;
        pos  = POS + OFF;

        g_pOrigRenderWindow(self, ctx, w, mon, pres, t, decorate, mode, ignorePosition, standalone);

        size = SAVED_SIZE;
        pos  = SAVED_POS;
    }

    // ─── input ──────────────────────────────────────────────────────────────
    // Hit-testing lands in the real (full-size) box, so undo the drawn offset
    // and divide by the scale to reach full-size surface coordinates.
    using FnSetPointerFocus = void (*)(CSeatManager*, SP<CWLSurfaceResource>, const Vector2D&);
    FnSetPointerFocus g_pOrigSetPointerFocus = nullptr;

    void hkSetPointerFocus(CSeatManager* self, SP<CWLSurfaceResource> surf, const Vector2D& local) {
        Vector2D out = local;
        if (g_enabled) {
            if (const auto W = Desktop::focusState()->window(); W) {
                if (const auto it = g_mField.find(W.get()); it != g_mField.end() && it->second.s > 0.01)
                    out = (local - it->second.off) * (1.0 / it->second.s);
            }
        }
        g_pOrigSetPointerFocus(self, surf, out);
    }

    template <typename T>
    void* memberToVoid(T fn) {
        void* out = nullptr;
        std::memcpy(&out, &fn, sizeof(out));
        return out;
    }

    // ─── targeting ──────────────────────────────────────────────────────────
    PHLWINDOW resolveTarget(const std::string& arg) {
        const auto AT = arg.find("0x");
        if (AT == std::string::npos)
            return Desktop::focusState()->window();
        const auto TOKEN = arg.substr(AT);
        for (const auto& w : Desktop::windowState()->windows()) {
            if (w && std::format("0x{:x}", reinterpret_cast<uintptr_t>(w.get())) == TOKEN)
                return w;
        }
        return nullptr;
    }

    std::string statusText(const std::string& arg) {
        const auto W = resolveTarget(arg);
        const auto M = Desktop::focusState()->monitor();
        if (!W)
            return "ultrabolic: no such window";
        if (!M)
            return "ultrabolic: no focused monitor";

        const Vector2D POS = W->position(Desktop::View::IGeometric::GEOMETRIC_CURRENT);
        const Vector2D SIZ = W->size(Desktop::View::IGeometric::GEOMETRIC_CURRENT);
        const double   CX  = POS.x - M->m_position.x + SIZ.x / 2.0;

        return std::format("enabled={} x={:.0f} size={:.0f}x{:.0f} mon={:.0f} floating={} field={:.3f}", g_enabled, CX, SIZ.x, SIZ.y, M->m_size.x,
                           W->isFloating(), scaleAt(CX, M->m_size.x));
    }

}

APICALL EXPORT std::string PLUGIN_API_VERSION() {
    return HYPRLAND_API_VERSION;
}

APICALL EXPORT PLUGIN_DESCRIPTION_INFO PLUGIN_INIT(HANDLE handle) {
    PHANDLE = handle;

    g_pStatusCommand = HyprlandAPI::registerHyprCtlCommand(PHANDLE, {
        .name    = "ultrabolic",
        .match   = IPC::Socket1::COMMAND_MATCH_PREFIX,
        .handler = [](const IPC::Socket1::SRequest& req) {
            std::string out;
            if (req.command.starts_with("ultrabolic on")) {
                g_enabled = true;
                out       = "ultrabolic: enabled";
            } else if (req.command.starts_with("ultrabolic off")) {
                g_enabled = false;
                g_mField.clear();
                out = "ultrabolic: disabled";
            } else
                out = statusText(req.command);
            dbg(std::format("command '{}' -> {}", req.command, out));
            return IPC::Socket1::SResponse(out);
        },
    });

    static auto RENDER_LISTENER = Event::bus()->m_events.render.stage.listen([](Event::SRenderStageEvent e) {
        if (e.stage != RENDER_POST_WALLPAPER || !e.monitor || !e.context)
            return;
        drawField(e.context->get(), e.monitor);
    });

    // renderWindow is protected, so the address comes from the name lookup.
    const auto RW = HyprlandAPI::findFunctionsByName(PHANDLE, "renderWindow");
    for (const auto& m : RW)
        dbg(std::format("renderWindow match: {} {}", m.address, m.demangled));
    for (const auto& m : RW) {
        if (!m.demangled.contains("IHyprRenderer::renderWindow"))
            continue;
        const auto H = HyprlandAPI::createFunctionHook(PHANDLE, m.address, reinterpret_cast<void*>(&hkRenderWindow));
        if (H && H->hook())
            g_pOrigRenderWindow = reinterpret_cast<FnRenderWindow>(H->m_original);
        break;
    }

    const auto PF = HyprlandAPI::findFunctionsByName(PHANDLE, "setPointerFocus");
    const void* const PF_TARGET = memberToVoid(&CSeatManager::setPointerFocus);
    for (const auto& m : PF) {
        if (m.address == PF_TARGET || PF.size() == 1) {
            const auto H = HyprlandAPI::createFunctionHook(PHANDLE, m.address, reinterpret_cast<void*>(&hkSetPointerFocus));
            if (H && H->hook())
                g_pOrigSetPointerFocus = reinterpret_cast<FnSetPointerFocus>(H->m_original);
            break;
        }
    }

    dbg(std::format("init: renderHook={} pointerHook={}", g_pOrigRenderWindow ? "yes" : "no", g_pOrigSetPointerFocus ? "yes" : "no"));

    HyprlandAPI::addNotification(PHANDLE, "[ultrabolic] loaded", CHyprColor(0.5, 0.9, 0.6, 1.0), 3000);

    return {
        .name        = "ultrabolic",
        .description = "Scale field: windows shrink as they leave the focus band",
        .author      = "fezjo",
        .version     = "0.3.0",
    };
}

APICALL EXPORT void PLUGIN_EXIT() {
    g_enabled = false;
    g_mField.clear();
    if (g_pStatusCommand)
        HyprlandAPI::unregisterHyprCtlCommand(PHANDLE, g_pStatusCommand);
}
