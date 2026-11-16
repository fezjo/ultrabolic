#include "common.hpp"
#include "profile.hpp"
#include "window_box.hpp"

#include <hyprland/src/layout/LayoutManager.hpp>
#include <hyprland/src/render/Texture.hpp>
#include <hyprland/src/render/pass/TexPassElement.hpp>

#include <cairo/cairo.h>

#include <algorithm>
#include <cmath>
#include <format>
#include <unordered_map>
#include <utility>
#include <vector>

namespace ultrabolic {

    namespace {

        struct SCanvas {
            cairo_surface_t* surf = nullptr;
            cairo_t*         cr   = nullptr;
            int              px   = 0;
            int              py   = 0;
        };

        SCanvas beginCanvas(double width, double height, int px, int py) {
            SCanvas out;
            if (width <= 0 || height <= 0 || px <= 0 || py <= 0)
                return out;

            out.px = px;
            out.py = py;

            out.surf = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, out.px, out.py);
            if (cairo_surface_status(out.surf) != CAIRO_STATUS_SUCCESS) {
                cairo_surface_destroy(out.surf);
                out.surf = nullptr;
                dbg("overlay: cairo surface creation failed");
                return out;
            }

            out.cr = cairo_create(out.surf);
            if (cairo_status(out.cr) != CAIRO_STATUS_SUCCESS) {
                cairo_destroy(out.cr);
                cairo_surface_destroy(out.surf);
                out.cr   = nullptr;
                out.surf = nullptr;
                dbg("overlay: cairo context creation failed");
                return out;
            }

            cairo_scale(out.cr, static_cast<double>(out.px) / width, static_cast<double>(out.py) / height);
            return out;
        }

        SCanvas beginCanvas(PHLMONITOR mon) {
            return beginCanvas(mon->m_size.x, mon->m_size.y, std::max(1, static_cast<int>(std::round(mon->m_transformedSize.x))),
                               std::max(1, static_cast<int>(std::round(mon->m_transformedSize.y))));
        }

        void emitTexture(Render::CRenderContext& ctx, const SP<Render::ITexture>& texture, const CBox& box) {
            CTexPassElement::SRenderData data;
            data.tex      = texture;
            data.box      = box;
            data.clipBox  = box;
            data.a        = 1.F;
            data.overallA = 1.F;
            Render::IHyprRenderer::addPassElement(ctx, makeUnique<CTexPassElement>(data));
        }

        SP<Render::ITexture> finishCanvas(SCanvas& canvas) {
            cairo_surface_flush(canvas.surf);

            SP<Render::ITexture> texture;
            if (g_pHyprRenderer)
                texture = g_pHyprRenderer->createTexture(canvas.surf);

            cairo_destroy(canvas.cr);
            cairo_surface_destroy(canvas.surf);

            if (!texture || !texture->ok())
                return nullptr;
            return texture;
        }

        void setSource(cairo_t* cr, const CHyprColor& colour, double alpha) {
            cairo_set_source_rgba(cr, colour.r, colour.g, colour.b, alpha);
        }

        // ─── grid geometry ──────────────────────────────────────────────────
        // Verticals are level sets of A(x) = ∫ dx / s(x), measured in CELLs
        // from the centre of the focus band. Both spacings use CELL·s, so cells
        // are square by construction.
        std::vector<double> g_vlines;
        double              g_vlinesWidth = -1;
        SShape              g_vlinesShape;
        bool                g_vlinesValid = false;

        void buildVLines(double width) {
            if (g_vlinesValid && g_vlinesWidth == width && g_vlinesShape == g_cfg.shape)
                return;

            const int             samples = std::max(1, static_cast<int>(std::ceil(width)));
            std::vector<double>   integral(samples + 1, 0.0);
            for (int x = 0; x < samples; x++)
                integral[x + 1] = integral[x] + 1.0 / std::max(1e-3, scaleAt(x + 0.5, width));

            const auto   bands   = bandsPx(width);
            const double focusCx = bands.left + bands.center / 2.0;
            const double a0      = integral[std::clamp(static_cast<int>(std::round(focusCx)), 0, samples)];

            g_vlines.clear();
            const double minA = integral[0] - a0;
            const double maxA = integral[samples] - a0;
            for (long long k = static_cast<long long>(std::ceil(minA / CELL)); k * CELL <= maxA; k++) {
                const double target = k * CELL + a0;
                int          lo = 0, hi = samples;
                while (hi - lo > 1) {
                    const int mid = (lo + hi) / 2;
                    if (integral[mid] < target)
                        lo = mid;
                    else
                        hi = mid;
                }

                const double span = integral[hi] - integral[lo];
                g_vlines.push_back(span > 0 ? lo + (target - integral[lo]) / span : static_cast<double>(lo));
            }

            g_vlinesWidth = width;
            g_vlinesShape = g_cfg.shape;
            g_vlinesValid = true;
        }

        void strokeRow(cairo_t* cr, PHLMONITOR mon, int k, const CHyprColor& colour, double alpha, double width) {
            const double monitorWidth  = mon->m_size.x;
            const double monitorHeight = mon->m_size.y;

            setSource(cr, colour, alpha);
            cairo_set_line_width(cr, width);
            for (double x = 0; x < monitorWidth; x += STEP) {
                const double next = std::min(monitorWidth, x + STEP);
                const double y    = monitorHeight / 2.0 + k * CELL * scaleAt(x, monitorWidth);
                if (x == 0)
                    cairo_move_to(cr, x, y);
                cairo_line_to(cr, next, monitorHeight / 2.0 + k * CELL * scaleAt(next, monitorWidth));
            }
            cairo_stroke(cr);
        }

        struct SOverlayKey {
            Vector2D   device, logical;
            SShape     shape;
            CHyprColor colour;
            double     alpha, thickness;

            bool operator==(const SOverlayKey&) const = default;
        };

        struct SOverlay {
            SP<Render::ITexture> texture;
            SOverlayKey          key;
        };

        std::unordered_map<Monitor::CMonitor*, SOverlay> g_overlays;

        SP<Render::ITexture> buildFieldTexture(PHLMONITOR mon) {
            CProfileScope buildScope(EProfileBucket::GridBuild);
            const double width  = mon->m_size.x;
            const double height = mon->m_size.y;

            SCanvas canvas = beginCanvas(mon);
            if (!canvas.cr)
                return nullptr;

            const double deviceScaleX = static_cast<double>(canvas.px) / width;
            const double deviceScaleY = static_cast<double>(canvas.py) / height;
            cairo_set_line_width(canvas.cr, g_cfg.gridThickness / deviceScaleX);
            setSource(canvas.cr, g_cfg.gridColor, g_cfg.gridAlpha);

            buildVLines(width);
            for (const double x : g_vlines) {
                cairo_move_to(canvas.cr, x, 0);
                cairo_line_to(canvas.cr, x, height);
            }
            cairo_stroke(canvas.cr);

            const int maxK = std::ceil((height / 2.0) / (CELL * minScale()));
            for (int k = -maxK; k <= maxK; k++)
                strokeRow(canvas.cr, mon, k, g_cfg.gridColor, g_cfg.gridAlpha, g_cfg.gridThickness / deviceScaleY);

            const int px = canvas.px, py = canvas.py;
            SP<Render::ITexture> texture = finishCanvas(canvas);

            dbg(std::format("overlay: built {}x{} grid for {}", px, py, mon->m_name));
            return texture;
        }

        struct SHighlightKey {
            Vector2D   device, logical;
            SShape     shape;
            int        kc, span;
            CHyprColor colour;
            double     alpha, thickness;

            bool operator==(const SHighlightKey&) const = default;
        };

        struct SHighlight {
            SP<Render::ITexture> texture;
            SHighlightKey        key;
            bool                 shown     = false;
            CBox                 shownBox  = {};
            int                  shownKc   = 0;
            int                  shownSpan = -1;
        };

        std::unordered_map<Monitor::CMonitor*, SHighlight> g_highlights;

        SP<Render::ITexture> buildHighlightTexture(PHLMONITOR mon, const CBox& band, int kc, int span) {
            CProfileScope highlightScope(EProfileBucket::HighlightBuild);
            const double sx = mon->m_transformedSize.x / mon->m_size.x;
            const double sy = mon->m_transformedSize.y / mon->m_size.y;
            SCanvas      canvas =
                beginCanvas(band.w, band.h, std::max(1, static_cast<int>(std::round(band.w * sx))), std::max(1, static_cast<int>(std::round(band.h * sy))));
            if (!canvas.cr)
                return nullptr;

            const double deviceScaleY = static_cast<double>(canvas.py) / band.h;
            cairo_translate(canvas.cr, -band.x, -band.y);
            for (int k = kc - span; k <= kc + span; k++)
                strokeRow(canvas.cr, mon, k, g_cfg.highlightColor, g_cfg.highlightAlpha, g_cfg.highlightThickness / deviceScaleY);

            return finishCanvas(canvas);
        }

        // The highlighted rows lie in a rectangle in (k, s) space; y is linear
        // in both, so its extremes are at the corners.
        CBox highlightBand(PHLMONITOR mon, int kc, int span) {
            const double sMin      = minScale();
            const double sMax      = 1.0;
            const double minK      = kc - span;
            const double maxK      = kc + span;
            const double centre    = mon->m_size.y / 2.0;
            const double corners[] = {
                centre + minK * CELL * sMin,
                centre + minK * CELL * sMax,
                centre + maxK * CELL * sMin,
                centre + maxK * CELL * sMax,
            };

            double top = corners[0], bottom = corners[0];
            for (const double y : corners) {
                top    = std::min(top, y);
                bottom = std::max(bottom, y);
            }

            CBox band{0, top, mon->m_size.x, bottom - top};
            band.expand(4.0);
            return band;
        }

        // The drag writes a staged goal box; the render applies it before the
        // passes run. Use that same box when the highlight band is computed so
        // the damage and the drawn texture agree.
        CBox fieldBoxAtGoal(PHLWINDOW window) {
            CBox field = windowFieldBox(window);
            const CBox CURRENT = window->geometricBox(Desktop::View::IGeometric::GEOMETRIC_CURRENT);
            const CBox GOAL    = window->geometricBox(Desktop::View::IGeometric::GEOMETRIC_GOAL);
            field.translate(GOAL.pos() - CURRENT.pos());
            return field;
        }

        struct SRowHighlight {
            bool active = false;
            int  kc     = 0;
            int  span   = -1;
            CBox band;
        };

        SRowHighlight rowHighlightFor(PHLMONITOR mon, PHLWINDOW dragged) {
            if (!dragged)
                return {};

            const CBox   FIELD = fieldBoxAtGoal(dragged);
            const double CX    = FIELD.middle().x - mon->m_position.x;
            const double CY    = FIELD.middle().y - mon->m_position.y;
            if (CX < 0 || CX > mon->m_size.x || CY < 0 || CY > mon->m_size.y)
                return {};

            const double S = scaleAt(CX, mon->m_size.x);
            SRowHighlight out;
            out.active = true;
            out.kc     = std::round((CY - mon->m_size.y / 2.0) / (CELL * S));
            out.span   = std::max(0, static_cast<int>(std::round(FIELD.h * visualScale(dragged) / (2.0 * CELL * S))));
            out.band   = highlightBand(mon, out.kc, out.span);
            return out;
        }

        void damageBand(PHLMONITOR mon, const CBox& localBox) {
            if (!g_pHyprRenderer || !mon)
                return;
            g_pHyprRenderer->damageBox(localBox.copy().translate(mon->m_position));
        }

        void applyHighlightState(SHighlight& highlight, PHLMONITOR mon, const SRowHighlight& state) {
            const bool SAME = highlight.shown == state.active &&
                              (!state.active || (highlight.shownKc == state.kc && highlight.shownSpan == state.span));
            if (SAME)
                return;

            if (highlight.shown)
                damageBand(mon, highlight.shownBox);
            if (state.active)
                damageBand(mon, state.band);

            highlight.shown     = state.active;
            highlight.shownBox  = state.active ? state.band : CBox{};
            highlight.shownKc   = state.active ? state.kc : 0;
            highlight.shownSpan = state.active ? state.span : -1;
        }

        void drawRowHighlights(Render::CRenderContext& ctx, PHLMONITOR mon) {
            if (g_cfg.gridMode != 2)
                return;
            if (!mon || mon->m_size.x <= 0 || mon->m_size.y <= 0)
                return;

            SHighlight& highlight = g_highlights[mon.get()];

            PHLWINDOW dragged;
            if (g_enabled && g_layoutManager) {
                const auto& DRAG = g_layoutManager->dragController();
                if (DRAG && DRAG->mode() == MBIND_MOVE) {
                    const auto TARGET = DRAG->target();
                    dragged           = TARGET ? TARGET->window() : nullptr;
                }
            }

            const SRowHighlight STATE = rowHighlightFor(mon, dragged);
            applyHighlightState(highlight, mon, STATE);

            if (!STATE.active)
                return;

            SHighlightKey key{mon->m_transformedSize, mon->m_size, g_cfg.shape, STATE.kc, STATE.span, g_cfg.highlightColor, g_cfg.highlightAlpha,
                              g_cfg.highlightThickness};
            if (!highlight.texture || highlight.key != key) {
                highlight.texture = buildHighlightTexture(mon, STATE.band, STATE.kc, STATE.span);
                if (highlight.texture)
                    highlight.key = key;
            }
            if (!highlight.texture)
                return;

            const double sx = mon->m_transformedSize.x / mon->m_size.x;
            const double sy = mon->m_transformedSize.y / mon->m_size.y;
            const CBox   deviceBand{std::round(STATE.band.x * sx), std::round(STATE.band.y * sy), std::max(1.0, std::round(STATE.band.w * sx)),
                                    std::max(1.0, std::round(STATE.band.h * sy))};
            emitTexture(ctx, highlight.texture, deviceBand);
        }

        void damageAllHighlights() {
            for (auto& [mon, highlight] : g_highlights) {
                if (!highlight.shown)
                    continue;
                if (const auto SELF = mon->m_self.lock())
                    damageBand(SELF, highlight.shownBox);
            }
        }

    }

    void drawField(Render::CRenderContext& ctx, PHLMONITOR mon) {
        if (g_unloading || !g_enabled || g_cfg.gridMode == 0)
            return;

        CProfileScope passScope(EProfileBucket::GridPass);
        SOverlay&     overlay = g_overlays[mon.get()];
        SOverlayKey key{mon->m_transformedSize, mon->m_size, g_cfg.shape, g_cfg.gridColor, g_cfg.gridAlpha, g_cfg.gridThickness};
        if (!overlay.texture || overlay.key != key) {
            if (auto texture = buildFieldTexture(mon)) {
                overlay.texture = std::move(texture);
                overlay.key     = key;
            }
        }

        if (overlay.texture)
            emitTexture(ctx, overlay.texture, CBox{0, 0, mon->m_transformedSize.x, mon->m_transformedSize.y});

        drawRowHighlights(ctx, mon);
    }

    void refreshRowHighlights(PHLWINDOW dragged) {
        if (g_unloading || !g_enabled || g_cfg.gridMode != 2 || !g_pHyprRenderer)
            return;

        for (const auto& monitor : State::monitorState()->monitors()) {
            if (!monitor || monitor->m_size.x <= 0 || monitor->m_size.y <= 0)
                continue;
            SHighlight& highlight = g_highlights[monitor.get()];
            applyHighlightState(highlight, monitor, rowHighlightFor(monitor, dragged));
        }
    }

    void clearHighlights() {
        damageAllHighlights();
        for (auto& [mon, highlight] : g_highlights)
            highlight.shown = false;
    }

    void clearOverlayCaches() {
        g_overlays.clear();
        g_highlights.clear();
        g_vlines.clear();
        g_vlinesValid = false;
    }

    void forgetOverlayMonitor(Monitor::CMonitor* mon) {
        g_overlays.erase(mon);
        g_highlights.erase(mon);
    }

}
