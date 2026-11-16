#include "common.hpp"
#include "profile.hpp"
#include "window_box.hpp"

#include <hyprland/src/desktop/view/window/WindowEffectsController.hpp>
#include <hyprland/src/render/OpenGL.hpp>
#include <hyprland/src/render/Texture.hpp>
#include <hyprland/src/render/pass/TexPassElement.hpp>
#include <hyprland/src/render/transformer/Transformer.hpp>
#include <hyprland/src/render/transformer/TransformerList.hpp>

#include <algorithm>
#include <utility>

namespace ultrabolic {

    namespace {

        // The window keeps its real geometry. Hyprland renders its whole pass
        // (surface and decorations) into an offscreen buffer; this transformer
        // draws that buffer back into the field-scaled, centre-anchored box.
        class CFieldTransformer : public Render::IWindowTransformer {
          public:
            explicit CFieldTransformer(PHLWINDOWREF window) : m_window(std::move(window)) {}

            Render::SWindowTransformBuffer transform(Render::CRenderContext& ctx, const Render::SWindowTransformBuffer& in,
                                                      const Render::SWindowTransformContext& context) override;
            int                            priority() const override;
            bool                           active() const override;
            CBox                           transformedExtents(const CBox& currentBox) const override;
            CBox                           transformBoxForDamage(const CBox& currentBox) const override;
            CBox                           sourceBoxForOutput(const CBox& outputBox, const CBox& inputBox) const override;

            void                           setSuppressed(bool suppressed) {
                m_suppressed = suppressed;
            }

          private:
            PHLWINDOWREF m_window;
            bool         m_suppressed = false;
        };

        Render::SWindowTransformBuffer CFieldTransformer::transform(Render::CRenderContext& ctx, const Render::SWindowTransformBuffer& in,
                                                                    const Render::SWindowTransformContext& context) {
            if (!context.monitor || !in.success || !in.framebuffer || !in.framebuffer->getTexture() || context.standalone || context.renderingSnapshot)
                return in;

            CProfileScope transformScope(EProfileBucket::Transform);

            const double deviceScale = context.monitor->m_scale;
            const double padding     = 1.0 / deviceScale;

            // The source canvas covers `inputBox` plus one device pixel of
            // padding. Hyprland hands the transformer only the slice of the
            // window that the monitor shows; the destination is that slice in
            // drawn coordinates, not the padded canvas or the full drawn box.
            // Stretching the slice over the full box made content grow
            // vertically as a window was dragged past the top/bottom edge.
            const CBox outputCanvas = Render::pixelBoxForLogical(context.outputBox.copy().expand(padding), deviceScale);
            if (outputCanvas.empty())
                return in;

            auto output = g_pHyprRenderer->getWorkBuffer(ctx, outputCanvas.size());
            if (!output)
                return {.framebuffer = in.framebuffer, .box = in.box, .success = false};

            if (!g_pHyprRenderer->glBackend())
                return in;

            Render::GL::CFramebufferBindingGuard bindings{g_pHyprRenderer->glBackend()};
            auto                                 state      = ctx.saveDrawState();
            auto&                                renderData = ctx.m_data;

            g_pHyprRenderer->bindFB(ctx, output);
            renderData.damage          = CRegion{0, 0, outputCanvas.w, outputCanvas.h};
            renderData.transformDamage = false;
            renderData.fbSize          = outputCanvas.size();
            renderData.clipBox         = {};
            g_pHyprRenderer->setProjectionType(ctx, Render::RPT_EXPORT);

            g_pHyprRenderer->draw(ctx, CClearPassElement::SClearData{CHyprColor(0, 0, 0, 0)});

            const auto   sourceTexture = in.framebuffer->getTexture();
            const auto   savedMin      = sourceTexture->minFilter;
            const auto   savedMag      = sourceTexture->magFilter;
            const CBox   localOutputBox = context.outputBox.copy().scale(deviceScale).translate(-outputCanvas.pos());
            const double minification  = localOutputBox.w / std::max(1.0, static_cast<double>(in.box.w));
            if (minification < 0.95) {
                // The client renders at 1x; a mip chain cannot add detail, but it
                // turns the downscale into a box filter instead of sparse
                // bilinear taps, which keeps glyph shapes legible at mid scales.
                sourceTexture->bind();
                {
                    CProfileScope mipScope(EProfileBucket::Mip);
                    glGenerateMipmap(GL_TEXTURE_2D);
                }
                sourceTexture->minFilter = GL_LINEAR_MIPMAP_LINEAR;
                sourceTexture->magFilter = GL_LINEAR;
            }

            CTexPassElement::SRenderData data;
            data.tex               = sourceTexture;
            data.box               = localOutputBox;
            data.a                 = 1.F;
            data.damage            = renderData.damage;
            data.useProvidedDamage = true;
            g_pHyprRenderer->draw(ctx, data, renderData.damage);

            // Work buffers are shared; restore both filters.
            sourceTexture->minFilter = savedMin;
            sourceTexture->magFilter = savedMag;

            return {
                .framebuffer = output,
                .box         = outputCanvas,
            };
        }

        int CFieldTransformer::priority() const {
            return 50;
        }

        bool CFieldTransformer::active() const {
            if (g_unloading || !g_enabled || m_suppressed)
                return false;

            const auto W = m_window.lock();
            if (!fieldCandidate(W))
                return false;

            return visualScale(W) < 0.999;
        }

        CBox CFieldTransformer::transformedExtents(const CBox& currentBox) const {
            const auto W = m_window.lock();
            if (!W)
                return currentBox;

            const auto MON = W->m_monitor.lock();
            if (!MON)
                return currentBox;

            const double S = visualScale(W);
            if (S >= 0.999)
                return currentBox;

            // Scale the field box, not the full bounding box: the latter also
            // contains popups, so a menu would move and grow the drawn window.
            CBox field = windowFieldBox(W);
            field.translate(currentBox.pos() - W->getFullWindowBoundingBox().pos());

            return scaledFieldBox(field, S);
        }

        // The base implementation returns transformedExtents(), which drops the
        // popup-tree extents from the full damage box. Popups do not damage
        // themselves when the window moves, so keep their region in the damage
        // union or an open menu ghosts at its old position.
        CBox CFieldTransformer::transformBoxForDamage(const CBox& currentBox) const {
            const CBox OUT = transformedExtents(currentBox);
            const auto W   = m_window.lock();
            if (!W || W->popupTreeSize() == 0)
                return OUT;

            // currentBox includes the popup tree, which does not damage itself
            // when the window moves. Include it or an open menu ghosts at its
            // old position. Only windows with popups pay for the larger box.
            const double X1 = std::min(OUT.x, currentBox.x);
            const double Y1 = std::min(OUT.y, currentBox.y);
            const double X2 = std::max(OUT.x + OUT.w, currentBox.x + currentBox.w);
            const double Y2 = std::max(OUT.y + OUT.h, currentBox.y + currentBox.h);
            return CBox{X1, Y1, X2 - X1, Y2 - Y1};
        }

        // The source canvas must contain only the field box, not the popup
        // extents: the transform maps that canvas onto the scaled field box.
        // Map the requested visible output back through the same centre-anchored
        // scale to get the real region that has to be rendered.
        CBox CFieldTransformer::sourceBoxForOutput(const CBox& outputBox, const CBox& inputBox) const {
            const auto W = m_window.lock();
            if (!W)
                return outputBox;

            const double S = visualScale(W);
            if (S >= 0.999)
                return outputBox;

            CBox field = windowFieldBox(W);
            field.translate(inputBox.pos() - W->getFullWindowBoundingBox().pos());

            const Vector2D centre = field.middle();
            CBox           out;
            out.x = centre.x + (outputBox.x - centre.x) / S;
            out.y = centre.y + (outputBox.y - centre.y) / S;
            out.w = outputBox.w / S;
            out.h = outputBox.h / S;
            return out;
        }

        using FnRenderWindow = void (*)(Render::IHyprRenderer*, Render::CRenderContext&, PHLWINDOW, PHLMONITOR, const Render::SWindowRenderPresentation&,
                                        const Time::steady_tp&, bool, Render::eRenderPassMode, bool, bool);
        FnRenderWindow g_origRenderWindow = nullptr;

        // Border damage covers the real border ring only. A scaled window draws
        // its border at the transformed box, so gradient transitions would
        // otherwise leave the drawn outline stale after the first frame.
        using FnBorderDamageEntire = void (*)(IHyprWindowDecoration*);
        FnBorderDamageEntire g_origBorderDamageEntire = nullptr;

        void hookBorderDamageEntire(IHyprWindowDecoration* self) {
            g_origBorderDamageEntire(self);
            if (!g_enabled || g_unloading || !self || !g_pHyprRenderer || !Desktop::windowState())
                return;

            for (const auto& WINDOW : Desktop::windowState()->windows()) {
                if (!WINDOW || !WINDOW->mapped())
                    continue;

                if (!WINDOW->presentation().containsDecoration(self))
                    continue;

                if (fieldCandidate(WINDOW) && visualScale(WINDOW) < 0.999)
                    g_pHyprRenderer->damageWindow(WINDOW);
                return;
            }
        }

        // Hyprland renders tiled windows' popups before the floating pass, so a
        // floating window covers a menu opened from a tiled window. Defer that
        // pass and replay it after renderWorkspaceWindows() has drawn the
        // floating windows.
        struct SDeferredPopup {
            PHLWINDOW                         window;
            PHLMONITOR                        monitor;
            Render::SWindowRenderPresentation presentation;
            Time::steady_tp                   time;
            bool                              decorate       = true;
            bool                              ignorePosition = false;
            bool                              standalone     = false;
        };

        using FnRenderWorkspaceWindows = void (*)(Render::IHyprRenderer*, Render::CRenderContext&, PHLMONITOR, PHLWORKSPACE, const Time::steady_tp&,
                                                  Render::eSceneMode);
        FnRenderWorkspaceWindows     g_origRenderWorkspaceWindows = nullptr;
        std::vector<SDeferredPopup>* g_popupSink                  = nullptr;

        void hookRenderWorkspaceWindows(Render::IHyprRenderer* self, Render::CRenderContext& ctx, PHLMONITOR monitor, PHLWORKSPACE workspace,
                                        const Time::steady_tp& time, Render::eSceneMode sceneMode) {
            std::vector<SDeferredPopup> deferred;
            auto* const                 PREVIOUS = g_popupSink;
            g_popupSink                          = &deferred;

            g_origRenderWorkspaceWindows(self, ctx, monitor, workspace, time, sceneMode);

            g_popupSink = PREVIOUS;
            for (const auto& POPUP : deferred)
                g_origRenderWindow(self, ctx, POPUP.window, POPUP.monitor, POPUP.presentation, POPUP.time, POPUP.decorate,
                                   Render::eRenderPassMode::RENDER_PASS_POPUP, POPUP.ignorePosition, POPUP.standalone);
        }

        void hookRenderWindow(Render::IHyprRenderer* self, Render::CRenderContext& ctx, PHLWINDOW window, PHLMONITOR monitor,
                              const Render::SWindowRenderPresentation& presentation, const Time::steady_tp& time, bool decorate, Render::eRenderPassMode mode,
                              bool ignorePosition, bool standalone) {
            if (g_popupSink && g_enabled && !g_unloading && mode == Render::eRenderPassMode::RENDER_PASS_POPUP && window) {
                g_popupSink->emplace_back(SDeferredPopup{window, monitor, presentation, time, decorate, ignorePosition, standalone});
                return;
            }

            CFieldTransformer* field = nullptr;
            if (window && g_enabled && fieldCandidate(window) && visualScale(window) < 0.999) {
                const auto& TRANSFORMERS = window->effects().transformers();
                field                    = TRANSFORMERS->get<CFieldTransformer>();
                if (!field)
                    field = TRANSFORMERS->emplace<CFieldTransformer>(window);
            }

            // A window capture or a snapshot is a pristine render. Suppress the
            // field transform for the whole call: with ignorePosition the
            // window is drawn at the capture origin, while the transformed pass
            // would still use the on-screen box and draw outside the buffer.
            if (field)
                field->setSuppressed(standalone || ignorePosition || ctx.m_renderingSnapshot);

            g_origRenderWindow(self, ctx, window, monitor, presentation, time, decorate, mode, ignorePosition, standalone);

            if (field)
                field->setSuppressed(false);
        }

    }

    bool tiledPopupsAboveFloating() {
        return g_enabled && !g_unloading && g_origRenderWorkspaceWindows != nullptr;
    }

    bool installRenderHook(HANDLE handle) {
        for (const auto& match : HyprlandAPI::findFunctionsByName(handle, "renderWindow")) {
            if (!match.demangled.contains("IHyprRenderer::renderWindow"))
                continue;

            const auto hook = HyprlandAPI::createFunctionHook(handle, match.address, reinterpret_cast<void*>(&hookRenderWindow));
            if (hook && hook->hook()) {
                g_origRenderWindow = reinterpret_cast<FnRenderWindow>(hook->m_original);
                break;
            }
        }
        if (!g_origRenderWindow)
            return false;

        for (const auto& match : HyprlandAPI::findFunctionsByName(handle, "renderWorkspaceWindows")) {
            if (!match.demangled.contains("IHyprRenderer::renderWorkspaceWindows(") || !match.demangled.contains("eSceneMode)"))
                continue;

            const auto hook = HyprlandAPI::createFunctionHook(handle, match.address, reinterpret_cast<void*>(&hookRenderWorkspaceWindows));
            if (hook && hook->hook()) {
                g_origRenderWorkspaceWindows = reinterpret_cast<FnRenderWorkspaceWindows>(hook->m_original);
                break;
            }
        }
        if (!g_origRenderWorkspaceWindows) {
            dbg("render: workspace windows hook missing");
            return false;
        }

        for (const auto& match : HyprlandAPI::findFunctionsByName(handle, "damageEntire")) {
            if (!match.demangled.contains("CHyprBorderDecoration::damageEntire"))
                continue;

            const auto hook = HyprlandAPI::createFunctionHook(handle, match.address, reinterpret_cast<void*>(&hookBorderDamageEntire));
            if (hook && hook->hook()) {
                g_origBorderDamageEntire = reinterpret_cast<FnBorderDamageEntire>(hook->m_original);
                break;
            }
        }
        if (!g_origBorderDamageEntire)
            dbg("render: border damage hook missing");
        return true;
    }

    void removeTransformers() {
        if (!Desktop::windowState())
            return;
        for (const auto& window : Desktop::windowState()->windows()) {
            if (!window)
                continue;
            const auto& TRANSFORMERS = window->effects().transformers();
            if (TRANSFORMERS->get<CFieldTransformer>())
                TRANSFORMERS->removeInactive();
        }
    }

}
