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

    // u for a target scale, inverting s = edge^p(u) by bisection.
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

    struct SScaled {
        Vector2D pos, size; // geometry before we touched it
        double   s = 1.0;
    };

    std::unordered_map<Desktop::View::CWindow*, SScaled> g_mScaled;

    void dbg(const std::string& line) {
        if (FILE* f = fopen("/tmp/ultrabolic-debug.log", "a")) {
            std::fprintf(f, "%s\n", line.c_str());
            std::fclose(f);
        }
    }

    // ─── overlay ────────────────────────────────────────────────────────────
    // The field is one-dimensional, so its iso-scale lines are vertical; drawing
    // them over the wallpaper is what makes the layout legible while testing.
    void drawVLine(Render::CRenderContext& ctx, PHLMONITOR mon, double xLocal, CHyprColor colour, double widthPx) {
        CRectPassElement::SRectData d;
        d.box   = CBox{xLocal * mon->m_scale, 0, widthPx, mon->m_transformedSize.y};
        d.color = colour;
        Render::IHyprRenderer::addPassElement(ctx, makeUnique<CRectPassElement>(d));
    }

    void drawField(Render::CRenderContext& ctx, PHLMONITOR mon) {
        const double WIDTH  = mon->m_size.x;
        const double FOCUS  = WIDTH * FOCUS_FRACTION;
        const double WIDTHPX = std::max(1.0, 1.0 * mon->m_scale);

        drawVLine(ctx, mon, FOCUS, CHyprColor{0.47, 0.92, 0.66, 0.55}, WIDTHPX);

        for (const double m : {0.80, 0.60, 0.40, 0.20, EDGE_SCALE}) {
            if (m <= EDGE_SCALE - 1e-9 || m >= 1.0)
                continue;
            const double x = FOCUS + uForScale(m) * (WIDTH - FOCUS);
            drawVLine(ctx, mon, x, CHyprColor{1.0, 0.71, 0.33, 0.22}, WIDTHPX);
        }
    }

    // ─── targeting ──────────────────────────────────────────────────────────
    // Focus lags behind programmatic moves, so commands accept an explicit
    // window address: `ultrabolic apply 0x55a447559430`.
    std::string hexOf(PHLWINDOW w) {
        return std::format("0x{:x}", reinterpret_cast<uintptr_t>(w.get()));
    }

    PHLWINDOW resolveTarget(const std::string& arg) {
        const auto TOKEN = arg.substr(arg.find(' ') + 1);
        if (TOKEN.empty() || !TOKEN.starts_with("0x"))
            return Desktop::focusState()->window();
        std::string seen;
        for (const auto& w : Desktop::windowState()->windows()) {
            if (!w)
                continue;
            seen += hexOf(w) + " ";
            if (hexOf(w) == TOKEN)
                return w;
        }
        dbg(std::format("resolve '{}' failed; windows: {}", TOKEN, seen));
        return nullptr;
    }

    // ─── geometry ───────────────────────────────────────────────────────────
    std::string applyScale(const std::string& arg) {
        const auto W = resolveTarget(arg);
        const auto M = Desktop::focusState()->monitor();

        if (!W || !M)
            return "ultrabolic: no focused window";
        if (!W->isFloating())
            return "ultrabolic: focused window is tiled; toggle it floating first";
        if (g_mScaled.contains(W.get()))
            return "ultrabolic: already applied";

        const auto POS = W->position(Desktop::View::IGeometric::GEOMETRIC_CURRENT);
        const auto SIZ = W->size(Desktop::View::IGeometric::GEOMETRIC_CURRENT);

        const double CENTRE_X = POS.x - M->m_position.x + SIZ.x / 2.0;
        const double S        = scaleAt(CENTRE_X, M->m_size.x);

        const Vector2D NEW_SIZE = SIZ * S;
        const Vector2D NEW_POS  = POS + (SIZ - NEW_SIZE) / 2.0;

        g_mScaled[W.get()] = {POS, SIZ, S};

        W->positionAnimation()->setValueAndWarp(NEW_POS);
        W->sizeAnimation()->setValueAndWarp(NEW_SIZE);
        g_pHyprRenderer->damageMonitor(M);

        return std::format("ultrabolic: s={:.3f}  {}x{} -> {:.0f}x{:.0f}", S, (int)SIZ.x, (int)SIZ.y, NEW_SIZE.x, NEW_SIZE.y);
    }

    std::string resetScale() {
        size_t done = 0;
        for (auto& [w, state] : g_mScaled) {
            w->positionAnimation()->setValueAndWarp(state.pos);
            w->sizeAnimation()->setValueAndWarp(state.size);
            if (const auto M = w->m_monitor.lock(); M)
                g_pHyprRenderer->damageMonitor(M);
            done++;
        }
        g_mScaled.clear();
        return std::format("ultrabolic: restored {}", done);
    }

    std::string statusText(const std::string& arg) {
        const auto W = resolveTarget(arg);
        const auto M = Desktop::focusState()->monitor();

        if (!W)
            return "ultrabolic: no such window";
        if (!M)
            return "ultrabolic: no focused monitor";

        const auto POS = W->position(Desktop::View::IGeometric::GEOMETRIC_CURRENT);
        const auto SIZ = W->size(Desktop::View::IGeometric::GEOMETRIC_CURRENT);

        const double CENTRE_X = POS.x - M->m_position.x + SIZ.x / 2.0;
        const double S        = scaleAt(CENTRE_X, M->m_size.x);

        return std::format("x={:.0f} w={:.0f} mon={:.0f}x{:.0f} floating={} scale={:.3f} applied={}",
                           CENTRE_X, SIZ.x, M->m_size.x, M->m_size.y, W->isFloating(), S, g_mScaled.contains(W.get()));
    }

    // ─── input ──────────────────────────────────────────────────────────────
    // Hit-testing lands the pointer in the shrunken box; the client still wants
    // full-size surface coordinates, so divide by the scale.
    using FnSetPointerFocus = void (*)(CSeatManager*, SP<CWLSurfaceResource>, const Vector2D&);
    FnSetPointerFocus g_pOrigSetPointerFocus = nullptr;

    void hkSetPointerFocus(CSeatManager* self, SP<CWLSurfaceResource> surf, const Vector2D& local) {
        Vector2D out = local;
        if (const auto W = Desktop::focusState()->window(); W) {
            if (const auto it = g_mScaled.find(W.get()); it != g_mScaled.end() && it->second.s > 0.0)
                out = local * (1.0 / it->second.s);
        }
        g_pOrigSetPointerFocus(self, surf, out);
    }

    template <typename T>
    void* memberToVoid(T fn) {
        void* out = nullptr;
        std::memcpy(&out, &fn, sizeof(out));
        return out;
    }

}

APICALL EXPORT std::string PLUGIN_API_VERSION() {
    return HYPRLAND_API_VERSION;
}

APICALL EXPORT PLUGIN_DESCRIPTION_INFO PLUGIN_INIT(HANDLE handle) {
    PHANDLE = handle;

    dbg(std::format("init: handle={}", static_cast<void*>(handle)));

    g_pStatusCommand = HyprlandAPI::registerHyprCtlCommand(PHANDLE, {
        .name    = "ultrabolic",
        .match   = IPC::Socket1::COMMAND_MATCH_PREFIX,
        .handler = [](const IPC::Socket1::SRequest& req) {
            std::string out;
            if (req.command.starts_with("ultrabolic apply"))
                out = applyScale(req.command);
            else if (req.command.starts_with("ultrabolic reset"))
                out = resetScale();
            else
                out = statusText(req.command);
            dbg(std::format("command '{}' -> {}", req.command, out));
            return IPC::Socket1::SResponse(out);
        },
    });

    // Field overlay, above the wallpaper and below the windows.
    static auto RENDER_LISTENER = Event::bus()->m_events.render.stage.listen([](Event::SRenderStageEvent e) {
        if (e.stage != RENDER_POST_WALLPAPER || !e.monitor || !e.context)
            return;
        drawField(e.context->get(), e.monitor);
    });

    // Installing a trampoline at a wrong address would take the compositor down
    // on the next pointer move, so verify the target against the API's own list
    // before hooking.
    void* const TARGET  = memberToVoid(&CSeatManager::setPointerFocus);
    const auto  MATCHES = HyprlandAPI::findFunctionsByName(PHANDLE, "setPointerFocus");
    bool        trusted = false;
    for (const auto& m : MATCHES) {
        if (m.address == TARGET) {
            trusted = true;
            break;
        }
    }

    if (trusted) {
        const auto HOOK = HyprlandAPI::createFunctionHook(PHANDLE, TARGET, reinterpret_cast<void*>(&hkSetPointerFocus));
        if (HOOK && HOOK->hook())
            g_pOrigSetPointerFocus = reinterpret_cast<FnSetPointerFocus>(HOOK->m_original);
    }

    dbg(std::format("init: command={} target={} matches={} hook={}", g_pStatusCommand ? "yes" : "no", TARGET, MATCHES.size(),
                    g_pOrigSetPointerFocus ? "yes" : (trusted ? "failed" : "skipped")));

    HyprlandAPI::addNotification(PHANDLE, "[ultrabolic] loaded", CHyprColor(0.5, 0.9, 0.6, 1.0), 3000);

    return {
        .name        = "ultrabolic",
        .description = "Scale field: windows shrink as they leave the focus band",
        .author      = "fezjo",
        .version     = "0.2.0",
    };
}

APICALL EXPORT void PLUGIN_EXIT() {
    g_mScaled.clear();
    if (g_pStatusCommand)
        HyprlandAPI::unregisterHyprCtlCommand(PHANDLE, g_pStatusCommand);
}
