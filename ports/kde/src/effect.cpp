#include "effect.h"

#include "field.h"
#include "logging.h"

#include <config-kwin.h>
#include <compositor.h>
#include <core/output.h>
#include <core/pixelgrid.h>
#include <core/renderdevice.h>
#include <core/region.h>
#include <core/rendertarget.h>
#include <core/renderviewport.h>
#include <effect/effecthandler.h>
#include <effect/effectwindow.h>
#include <input.h>
#include <input_event.h>
#include <opengl/glshader.h>
#include <opengl/glshadermanager.h>
#include <opengl/eglcontext.h>
#include <opengl/egldisplay.h>
#include <opengl/eglnativefence.h>
#include <opengl/eglswapchain.h>
#include <opengl/glframebuffer.h>
#include <opengl/gltexture.h>
#include <opengl/glvertexbuffer.h>
#include <opengl/glutils.h>
#include <pointer_input.h>
#include <scene/item.h>
#include <scene/itemgeometry.h>
#include <scene/windowitem.h>
#include <wayland/seat.h>
#include <wayland/surface.h>
#include <wayland_server.h>
#include <window.h>
#include <workspace.h>

#include <KDecoration3/Decoration>
#include <KDecoration3/DecorationButton>

#include <QCoreApplication>
#include <QDBusConnection>
#include <QFile>
#include <QGuiApplication>
#include <QHoverEvent>
#include <QMouseEvent>
#include <QProcess>
#include <QProcessEnvironment>
#include <QRegularExpression>
#include <QStandardPaths>
#include <QStyleHints>
#include <QTimer>
#include <QWheelEvent>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <utility>

using namespace KWin;

namespace ultrabolic
{

namespace
{

QString versionString()
{
    return QStringLiteral("ultrabolic 0.1.0 kwin ") + QString(KWIN_VERSION_STRING);
}

bool isLayerShell(Window *window)
{
    // LayerShellV1Window is not exported from libkwin, so identify it through
    // the QObject metaobject instead of qobject_cast.
    return window && window->inherits("KWin::LayerShellV1Window");
}

int fieldSide(const LogicalOutput *output, const QPointF &point, const Config &config)
{
    if (!output) {
        return 0;
    }
    const Bands bands = bandsPx(output->geometry().width(), config);
    const double x = point.x() - output->geometry().x();
    if (bands.left > 0.5 && x < bands.left) {
        return -1;
    }
    if (bands.right > 0.5 && x > bands.left + bands.center) {
        return 1;
    }
    return 0;
}

enum ResizeEdge {
    ResizeLeft = 1 << 0,
    ResizeRight = 1 << 1,
    ResizeTop = 1 << 2,
    ResizeBottom = 1 << 3,
};

Qt::CursorShape cursorForResizeEdges(int edges)
{
    const bool left = edges & ResizeLeft;
    const bool right = edges & ResizeRight;
    const bool top = edges & ResizeTop;
    const bool bottom = edges & ResizeBottom;
    if ((left && top) || (right && bottom)) {
        return Qt::SizeFDiagCursor;
    }
    if ((right && top) || (left && bottom)) {
        return Qt::SizeBDiagCursor;
    }
    if (left || right) {
        return Qt::SizeHorCursor;
    }
    return Qt::SizeVerCursor;
}

QString widgetProcessName(Window *window)
{
    if (!window || window->pid() <= 0) {
        return {};
    }
    QFile comm(QStringLiteral("/proc/%1/comm").arg(window->pid()));
    if (!comm.open(QIODevice::ReadOnly | QIODevice::Text)) {
        return {};
    }
    return QString::fromUtf8(comm.readLine()).trimmed();
}

bool processIsDescendant(pid_t child, pid_t ancestor)
{
    if (child <= 0 || ancestor <= 0) {
        return false;
    }
    if (child == ancestor) {
        return true;
    }
    for (int depth = 0; depth < 16; ++depth) {
        QFile stat(QStringLiteral("/proc/%1/stat").arg(child));
        if (!stat.open(QIODevice::ReadOnly | QIODevice::Text)) {
            return false;
        }
        const QString text = QString::fromUtf8(stat.readAll());
        const int close = text.lastIndexOf(QLatin1Char(')'));
        if (close < 0) {
            return false;
        }
        const QStringList fields = text.mid(close + 2).split(QLatin1Char(' '), Qt::SkipEmptyParts);
        if (fields.size() < 2) {
            return false;
        }
        bool ok = false;
        const pid_t parent = fields.at(1).toInt(&ok);
        if (!ok || parent <= 0) {
            return false;
        }
        if (parent == ancestor) {
            return true;
        }
        child = parent;
    }
    return false;
}

QString processEnvironmentValue(pid_t pid, const QString &key)
{
    if (pid <= 0 || key.isEmpty()) {
        return {};
    }
    QFile environment(QStringLiteral("/proc/%1/environ").arg(pid));
    if (!environment.open(QIODevice::ReadOnly)) {
        return {};
    }
    const QByteArray data = environment.readAll();
    const QByteArray prefix = key.toUtf8() + '=';
    for (const QByteArray &entry : data.split('\0')) {
        if (entry.startsWith(prefix)) {
            return QString::fromUtf8(entry.mid(prefix.size()));
        }
    }
    return {};
}

bool widgetPatternMatches(const QString &pattern, const QString &text)
{
    if (pattern.isEmpty()) {
        return true;
    }
    return QRegularExpression(pattern, QRegularExpression::CaseInsensitiveOption).match(text).hasMatch();
}

const WidgetRule *matchWidgetRule(const Config &config, Window *window)
{
    if (!window || !config.widgetEnabled) {
        return nullptr;
    }
    for (const WidgetRule &rule : config.widgetRules) {
        if (!widgetPatternMatches(rule.appId, window->resourceClass())
            || !widgetPatternMatches(rule.title, window->caption())) {
            continue;
        }
        if (!rule.process.isEmpty() && !widgetPatternMatches(rule.process, widgetProcessName(window))) {
            continue;
        }
        return &rule;
    }
    return nullptr;
}

} // namespace

/**
 * Mipmapped replacement for KWin::OffscreenEffect's private render path.
 *
 * KWin's helper samples its swapchain texture with plain bilinear filtering.
 * At stash scales that drops texels and destroys glyph shapes. This class
 * mirrors the helper but generates a mip chain after each offscreen render and
 * samples it with GL_LINEAR_MIPMAP_LINEAR.
 */
class MipTexture : public GLTexture
{
public:
    MipTexture(GLuint id, GLenum internalFormat, const QSize &size, int levels)
        : GLTexture(GL_TEXTURE_2D, id, internalFormat, size, levels, true, OutputTransform{})
    {
    }
};

static std::unique_ptr<GLTexture> createMipTexture(const QSize &size, int levels)
{
    GLuint id = 0;
    glGenTextures(1, &id);
    if (!id) {
        return nullptr;
    }
    glBindTexture(GL_TEXTURE_2D, id);
    for (int level = 0; level < levels; ++level) {
        const int width = std::max(1, size.width() >> level);
        const int height = std::max(1, size.height() >> level);
        glTexImage2D(GL_TEXTURE_2D, level, GL_RGBA8, width, height, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
    }
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR_MIPMAP_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glBindTexture(GL_TEXTURE_2D, 0);
    return std::make_unique<MipTexture>(id, GL_RGBA8, size, levels);
}

class ScaledWindowData
{
public:
    explicit ScaledWindowData(EffectWindow *window)
        : m_windowEffect(window->windowItem())
    {
        m_damageConnection = QObject::connect(window, &EffectWindow::windowDamaged, [this]() {
            m_dirty = true;
        });
    }

    ~ScaledWindowData()
    {
        QObject::disconnect(m_damageConnection);
    }

    bool maybeRender(EffectWindow *window, bool mipmaps)
    {
        if (!window || !window->screen()) {
            return false;
        }
        const qreal scale = window->screen()->scale();
        const RectF logicalGeometry = snapToPixels(window->expandedGeometry(), scale);
        const QSize textureSize = (logicalGeometry.size() * scale).toSize();
        if (textureSize.isEmpty()) {
            m_texture.reset();
            m_fbo.reset();
            return true;
        }

        if (m_mipmapsRequested != mipmaps) {
            m_mipmapsRequested = mipmaps;
            if (mipmaps) {
                m_mipmapsAvailable = true;
            }
        }
        const bool useMipmaps = mipmaps && m_mipmapsAvailable;
        if (!m_texture || m_texture->size() != textureSize || m_mipmapped != useMipmaps) {
            m_texture.reset();
            m_fbo.reset();
            m_mipmapped = useMipmaps;
            if (useMipmaps) {
                const int levels = 1 + int(std::floor(std::log2(std::max(textureSize.width(), textureSize.height()))));
                m_texture = createMipTexture(textureSize, std::max(1, levels));
                if (m_texture) {
                    m_texture->setFilter(GL_LINEAR_MIPMAP_LINEAR);
                    m_fbo = std::make_unique<GLFramebuffer>(m_texture.get());
                }
            }
            if (!m_texture || !m_fbo || !m_fbo->valid()) {
                // Fall back to plain bilinear if the driver does not like the
                // manually allocated mip chain. Correct output beats black.
                m_mipmapsAvailable = false;
                m_mipmapped = false;
                m_texture = GLTexture::allocate(GL_RGBA8, textureSize, 1);
                if (!m_texture) {
                    return false;
                }
                m_texture->setFilter(GL_LINEAR);
                m_fbo = std::make_unique<GLFramebuffer>(m_texture.get());
                if (!m_fbo->valid()) {
                    m_texture.reset();
                    m_fbo.reset();
                    return false;
                }
            }
            m_dirty = true;
        }

        if (!m_dirty) {
            return true;
        }

        RenderTarget renderTarget(m_fbo.get());
        RenderViewport viewport(logicalGeometry, scale, renderTarget, QPoint());
        GLFramebuffer::pushFramebuffer(m_fbo.get());
        glClearColor(0.0, 0.0, 0.0, 0.0);
        glClear(GL_COLOR_BUFFER_BIT);

        WindowPaintData data;
        data.setOpacity(1.0);
        const int mask = Effect::PAINT_WINDOW_TRANSFORMED | Effect::PAINT_WINDOW_TRANSLUCENT;
        // This render happens outside the normal compositing cycle, so backdrop
        // blur/contrast would sample the (transparent) offscreen target and
        // contaminate the texture. Clear the forced roles for the duration,
        // matching KWin's CrossFadeEffect.
        const QVariant blurRole = window->data(WindowForceBlurRole);
        window->setData(WindowForceBlurRole, QVariant());
        const QVariant contrastRole = window->data(WindowForceBackgroundContrastRole);
        window->setData(WindowForceBackgroundContrastRole, QVariant());
        m_recursionGuard = true;
        const bool ok = effects->drawWindow(renderTarget, viewport, window, mask, Region::infinite(), data);
        m_recursionGuard = false;
        window->setData(WindowForceBlurRole, blurRole);
        window->setData(WindowForceBackgroundContrastRole, contrastRole);
        GLFramebuffer::popFramebuffer();
        if (!ok) {
            m_texture.reset();
            m_fbo.reset();
            return false;
        }

        if (m_mipmapped) {
            m_texture->bind();
            m_texture->generateMipmaps();
            m_texture->unbind();
        }
        m_dirty = false;
        return true;
    }

    void paint(const RenderTarget &renderTarget,
               const RenderViewport &viewport,
               EffectWindow *window,
               const Region &deviceRegion,
               const WindowPaintData &data,
               const WindowQuadList &quads)
    {
        if (!m_texture) {
            return;
        }
        GLShader *shader = ShaderManager::instance()->shader(ShaderTrait::MapTexture | ShaderTrait::Modulate | ShaderTrait::AdjustSaturation | ShaderTrait::TransformColorspace);
        ShaderBinder binder(shader);

        const double scale = viewport.scale();
        GLVertexBuffer *vbo = GLVertexBuffer::streamingBuffer();
        vbo->reset();
        vbo->setAttribLayout(std::span(GLVertexBuffer::GLVertex2DLayout), sizeof(GLVertex2D));

        RenderGeometry geometry;
        geometry.setVertexSnappingMode(RenderGeometry::VertexSnappingMode::Round);
        geometry.reserve(quads.count() * 6);
        for (const auto &quad : quads) {
            geometry.appendWindowQuad(quad, scale);
        }
        geometry.postProcessTextureCoordinates(m_texture->matrix(NormalizedCoordinates));

        const auto map = vbo->map<GLVertex2D>(geometry.size());
        if (!map) {
            return;
        }
        geometry.copy(*map);
        vbo->unmap();
        vbo->bindArrays();

        const qreal rgb = data.brightness() * data.opacity();
        const qreal alpha = data.opacity();
        QMatrix4x4 mvp = viewport.projectionMatrix();
        mvp.translate(std::round(window->x() * scale), std::round(window->y() * scale));
        const auto toXYZ = renderTarget.colorDescription()->containerColorimetry().toXYZ();
        shader->setUniform(GLShader::Mat4Uniform::ModelViewProjectionMatrix, mvp * data.toMatrix(scale));
        shader->setUniform(GLShader::Vec4Uniform::ModulationConstant, QVector4D(rgb, rgb, rgb, alpha));
        shader->setUniform(GLShader::FloatUniform::Saturation, data.saturation());
        shader->setUniform(GLShader::Vec3Uniform::PrimaryBrightness, QVector3D(toXYZ(1, 0), toXYZ(1, 1), toXYZ(1, 2)));
        shader->setUniform(GLShader::IntUniform::TextureWidth, m_texture->width());
        shader->setUniform(GLShader::IntUniform::TextureHeight, m_texture->height());
        shader->setColorspaceUniforms(ColorDescription::sRGB, renderTarget.colorDescription(), RenderingIntent::Perceptual);

        const bool clipping = deviceRegion != Region::infinite();
        const Region clipRegion = clipping ? viewport.transform().map(deviceRegion, renderTarget.transformedSize()) : Region::infinite();
        if (clipping) {
            glEnable(GL_SCISSOR_TEST);
        }
        glEnable(GL_BLEND);
        glBlendFunc(GL_ONE, GL_ONE_MINUS_SRC_ALPHA);
        m_texture->bind();
        vbo->draw(clipRegion, GL_TRIANGLES, 0, geometry.count(), clipping);
        m_texture->unbind();
        glDisable(GL_BLEND);
        if (clipping) {
            glDisable(GL_SCISSOR_TEST);
        }
        vbo->unbindArrays();
    }

    bool recursionGuard() const
    {
        return m_recursionGuard;
    }

private:
    std::unique_ptr<GLTexture> m_texture;
    std::unique_ptr<GLFramebuffer> m_fbo;
    bool m_dirty = true;
    bool m_mipmapped = true;
    bool m_mipmapsAvailable = true;
    bool m_mipmapsRequested = true;
    bool m_recursionGuard = false;
    QMetaObject::Connection m_damageConnection;
    ItemEffect m_windowEffect;
};

class UltrabolicInputFilter : public KWin::InputEventFilter
{
public:
    explicit UltrabolicInputFilter(UltrabolicEffect *effect)
        : InputEventFilter(InputFilterOrder::Effects)
        , m_effect(effect)
    {
    }

    bool pointerMotion(PointerMotionEvent *event) override
    {
        return m_effect->handlePointerMotion(event);
    }

    bool pointerButton(PointerButtonEvent *event) override
    {
        return m_effect->handlePointerButton(event);
    }

    bool pointerAxis(PointerAxisEvent *event) override
    {
        return m_effect->handlePointerAxis(event);
    }

    bool touchDown(TouchDownEvent *event) override
    {
        return m_effect->handleTouchDown(event);
    }

    bool touchMotion(TouchMotionEvent *event) override
    {
        return m_effect->handleTouchMotion(event);
    }

    bool touchUp(TouchUpEvent *event) override
    {
        return m_effect->handleTouchUp(event);
    }

    bool touchCancel() override
    {
        return m_effect->handleTouchCancel();
    }

    bool touchFrame() override
    {
        return m_effect->handleTouchFrame();
    }

private:
    UltrabolicEffect *m_effect;
};

UltrabolicEffect::UltrabolicEffect()
    : OffscreenEffect()
    , m_config(new ConfigLoader(this))
    , m_overlays(std::make_unique<OverlayCache>())
    , m_inputFilter(std::make_unique<UltrabolicInputFilter>(this))
{
    connect(m_config, &ConfigLoader::changed, this, [this]() {
        reloadWidgets();
        invalidateOverlays();
        damageAll();
    });

    // The effect is constructed before the first frame is composited (and may
    // be constructed while the scene is not yet ready). Ask for one full frame
    // once the event loop starts so the grid is not waiting for user input.
    QTimer::singleShot(0, this, [this]() { damageAll(); });

    connect(effects, &EffectsHandler::showingDesktopChanged, this, [this](bool) {
        m_lastDrawn.clear();
        m_lastRows.clear();
        invalidateOverlays();
        damageAll();
    });

    connect(effects, &EffectsHandler::screenRemoved, this, [this](LogicalOutput *output) {
        // Cached textures are per output and can be large. Drop the entry so a
        // later output reusing the same address cannot sample a stale grid.
        if (!EglContext::currentContext() && effects->openglContext()) {
            (void)effects->openglContext()->makeCurrent();
        }
        m_overlays->removeOutput(output);
        m_lastRows.remove(output);
        m_screenDamage.remove(output);
        m_gridDrawn.remove(output);
    });

    connect(effects, &EffectsHandler::windowDeleted, this, [this](EffectWindow *window) {
        m_redirected.remove(window);
        unredirectScaled(window);
        m_scaleOverrides.remove(window);
        m_lastDrawn.remove(window);
        Window *w = windowOf(window);
        if (w) {
            m_moveConnected.remove(w);
            m_damageConnected.remove(w);
            if (m_pressWindow == w) {
                m_pressWindow = nullptr;
            }
        }
        if (m_grabWindow == w) {
            m_grabWindow = nullptr;
        }
        if (m_decorationWindow == w) {
            m_decorationWindow = nullptr;
            m_decorationKWinPolicy = false;
        }
        if (m_titlebarClickWindow == w) {
            m_titlebarClickWindow = nullptr;
            m_titlebarClickClock.invalidate();
        }
        if (m_touchWindow == w) {
            if (SeatInterface *seat = waylandServer()->seat()) {
                seat->notifyTouchCancel();
            }
            m_touchWindow = nullptr;
            m_touchIds.clear();
        }
        if (m_resizeWindow == w) {
            m_resizeWindow = nullptr;
            m_resizeEdges = 0;
            m_resizeMoved = false;
            m_resizeTargetValid = false;
            if (input() && input()->pointer()) {
                input()->pointer()->removeEffectsOverrideCursor();
            }
        }
        if (m_moveWindow == w) {
            m_moveWindow = nullptr;
            m_moveMoved = false;
            m_nativeMoveActive = false;
            m_moveTargetValid = false;
            if (input() && input()->pointer()) {
                input()->pointer()->removeEffectsOverrideCursor();
            }
        }
        widgetWindowDeleted(w);
    });

    connect(effects, &EffectsHandler::windowAdded, this, [this](EffectWindow *window) {
        widgetWindowAdded(window);
    });

    if (input()) {
        input()->installInputEventFilter(m_inputFilter.get());
    }

    if (!QDBusConnection::sessionBus().registerObject(QStringLiteral("/Ultrabolic"), this, QDBusConnection::ExportScriptableSlots)) {
        qCWarning(lcUltrabolic) << "could not register /Ultrabolic on the session bus";
    }

    qCInfo(lcUltrabolic) << "loaded" << versionString();
}

UltrabolicEffect::~UltrabolicEffect()
{
    QDBusConnection::sessionBus().unregisterObject(QStringLiteral("/Ultrabolic"));

    // Unloading must not leave an original hidden behind a widget that is about
    // to lose its compositor effect.
    restoreWidgets();

    if (input()) {
        input()->uninstallInputEventFilter(m_inputFilter.get());
        if (input()->pointer()) {
            // A press may have installed the SizeAll cursor and never released
            // it because the effect was unloaded mid-drag.
            input()->pointer()->removeEffectsOverrideCursor();
        }
    }
    if (m_touchWindow) {
        handleTouchCancel();
    }
    m_inputFilter.reset();

    for (EffectWindow *window : std::as_const(m_redirected)) {
        unredirectScaled(window);
    }
    m_redirected.clear();
    if (!EglContext::currentContext()) {
        (void)effects->openglContext()->makeCurrent();
    }
    m_scaledWindows.clear();
    m_scaleOverrides.clear();
    m_overlays->clear();
}

bool UltrabolicEffect::supported()
{
    return OffscreenEffect::supported();
}

void UltrabolicEffect::redirectScaled(EffectWindow *window)
{
    if (!m_scaledWindows.contains(window)) {
        m_scaledWindows.emplace(window, std::make_unique<ScaledWindowData>(window));
    }
}

void UltrabolicEffect::unredirectScaled(EffectWindow *window)
{
    if (!m_scaledWindows.contains(window)) {
        return;
    }
    if (!EglContext::currentContext()) {
        (void)effects->openglContext()->makeCurrent();
    }
    m_scaledWindows.erase(window);
}

bool UltrabolicEffect::blocksDirectScanout() const
{
    return !m_scaledWindows.empty();
}

bool UltrabolicEffect::drawWindow(const RenderTarget &renderTarget, const RenderViewport &viewport, EffectWindow *window, int mask, const Region &deviceRegion, WindowPaintData &data)
{
    Window *w = windowOf(window);
    if (!w || !m_enabled || !isScaled(w)) {
        return effects->drawWindow(renderTarget, viewport, window, mask, deviceRegion, data);
    }

    const auto it = m_scaledWindows.find(window);
    if (it == m_scaledWindows.end() || it->second->recursionGuard()) {
        return effects->drawWindow(renderTarget, viewport, window, mask, deviceRegion, data);
    }

    ScaledWindowData *scaled = it->second.get();
    if (!scaled->maybeRender(window, m_config->config().mipmaps)) {
        return false;
    }

    const RectF expanded = snapToPixels(window->expandedGeometry(), viewport.scale());
    const RectF frame = snapToPixels(window->frameGeometry(), viewport.scale());
    RectF local = expanded;
    local.moveTopLeft(expanded.topLeft() - frame.topLeft());

    WindowQuad quad;
    quad[0] = WindowVertex(local.topLeft(), QPointF(0, 0));
    quad[1] = WindowVertex(local.topRight(), QPointF(1, 0));
    quad[2] = WindowVertex(local.bottomRight(), QPointF(1, 1));
    quad[3] = WindowVertex(local.bottomLeft(), QPointF(0, 1));
    WindowQuadList quads;
    quads.append(quad);
    apply(window, mask, data, quads);
    scaled->paint(renderTarget, viewport, window, deviceRegion, data, quads);
    return true;
}

QString UltrabolicEffect::probe() const
{
    return versionString();
}

QString UltrabolicEffect::state() const
{
    return QStringLiteral("enabled=%1 config=%2 grid=%3 redirects=%4 overrides=%5 dragging=%6")
        .arg(m_enabled ? QStringLiteral("true") : QStringLiteral("false"))
        .arg(m_config->activePath().isEmpty() ? QStringLiteral("<defaults>") : m_config->activePath())
        .arg(m_config->config().gridMode)
        .arg(m_redirected.size())
        .arg(m_scaleOverrides.size())
        .arg(m_moveWindow ? QStringLiteral("true") : QStringLiteral("false"))
        + QStringLiteral(" moveScale=%1 side=%2 resizing=%3 widgets=%4 rules=%5")
            .arg(m_moveScale)
            .arg(m_moveSide)
            .arg(m_resizeWindow ? QStringLiteral("true") : QStringLiteral("false"))
            .arg(m_config->config().widgetEnabled ? QStringLiteral("true") : QStringLiteral("false"))
            .arg(m_config->config().widgetRules.size());
}

void UltrabolicEffect::reload()
{
    m_config->reload();
    invalidateOverlays();
    damageAll();
}

void UltrabolicEffect::setEnabled(bool enabled)
{
    if (m_enabled == enabled) {
        return;
    }
    m_enabled = enabled;
    if (!enabled) {
        restoreWidgets();
        if (m_resizeWindow) {
            finishResize();
        }
        clearScaleOverrides();
        finishMove();
        // A hovered client would otherwise keep pointer focus until the next
        // motion event.
        leave();
        if (m_touchWindow) {
            handleTouchCancel();
        }
        m_pressWindow = nullptr;
        m_grabWindow = nullptr;
        m_decorationWindow = nullptr;
        m_decorationKWinPolicy = false;
    }
    invalidateOverlays();
    damageAll();
}

bool UltrabolicEffect::enabled() const
{
    return m_enabled;
}

quint64 UltrabolicEffect::frameCount() const
{
    return m_frames;
}

Window *UltrabolicEffect::windowOf(EffectWindow *window) const
{
    if (!window || !window->windowItem()) {
        return nullptr;
    }
    return window->windowItem()->window();
}

bool UltrabolicEffect::isFieldWindow(Window *window) const
{
    if (!window || window->isDeleted() || !window->isClient()) {
        return false;
    }
    if (isLayerShell(window)) {
        // Layer-shell surfaces belong to the desktop shell; they are not
        // floating application windows and must not be field-scaled.
        return false;
    }
    if (window->isMinimized() || window->isHidden() || window->isHiddenByShowDesktop()
        || !window->isOnCurrentDesktop() || !window->isOnCurrentActivity()) {
        return false;
    }
    if (window->isFullScreen() || window->maximizeMode() != MaximizeRestore
        || window->isSpecialWindow() || window->isPopupWindow() || window->isDock() || window->isDesktop()) {
        return false;
    }
    if (window->quickTileMode() != QuickTileMode(QuickTileFlag::None) || window->tile()) {
        return false;
    }
    return window->isNormalWindow() || window->isDialog();
}

bool UltrabolicEffect::isScaled(Window *window) const
{
    return isFieldWindow(window) && scaleFor(window) < 0.999;
}

double UltrabolicEffect::scaleFor(Window *window) const
{
    if (!window) {
        return 1.0;
    }
    if (EffectWindow *effectWindow = window->effectWindow()) {
        if (const auto it = m_scaleOverrides.constFind(effectWindow); it != m_scaleOverrides.constEnd()) {
            return it.value();
        }
    }

    // Widget cards are authored at their readable size. Treat them as 1:1 even
    // when they sit at the outer edge of a stash.
    if (isWidgetWindow(window)) {
        return 1.0;
    }

    LogicalOutput *output = window->output();
    if (!output) {
        return 1.0;
    }
    const RectF box = window->visibleGeometry();
    const double localCentre = box.center().x() - output->geometry().x();
    const double base = scaleAt(localCentre, output->geometry().width(), m_config->config());

    RectF area = output->geometryF();
    if (workspace()) {
        const RectF usable = workspace()->clientArea(PlacementArea, output);
        if (!usable.isEmpty()) {
            area = usable;
        }
    }
    const Bands bands = bandsPx(output->geometry().width(), m_config->config());
    return fitScaleAt(base, localCentre, box.width(),
                      area.left() - output->geometry().x(),
                      area.right() - output->geometry().x(),
                      bands.left > 0.5, bands.right > 0.5,
                      m_config->config().shape);
}

double UltrabolicEffect::scaleFor(EffectWindow *window) const
{
    return scaleFor(windowOf(window));
}

void UltrabolicEffect::setScaleOverride(Window *window, double scale)
{
    if (!window) {
        return;
    }
    if (EffectWindow *effectWindow = window->effectWindow()) {
        m_scaleOverrides.insert(effectWindow, scale);
    }
}

void UltrabolicEffect::clearScaleOverride(Window *window)
{
    if (!window) {
        return;
    }
    if (EffectWindow *effectWindow = window->effectWindow()) {
        m_scaleOverrides.remove(effectWindow);
    }
}

void UltrabolicEffect::clearScaleOverrides()
{
    m_scaleOverrides.clear();
}

RectF UltrabolicEffect::drawnBox(Window *window) const
{
    if (!window) {
        return {};
    }
    const RectF box = window->visibleGeometry();
    const double scale = scaleFor(window);
    if (scale >= 0.999) {
        return box;
    }
    const QSizeF size = box.size() * scale;
    return RectF(box.center() - QPointF(size.width() / 2.0, size.height() / 2.0), size);
}

RectF UltrabolicEffect::drawnRect(Window *window, const RectF &real) const
{
    if (!window) {
        return real;
    }
    const double scale = scaleFor(window);
    if (scale >= 0.999) {
        return real;
    }
    const QPointF anchor = window->visibleGeometry().center();
    return RectF(anchor + (real.topLeft() - anchor) * scale, real.size() * scale);
}

RectF UltrabolicEffect::clipBox(Window *window) const
{
    // Tight box used for damage and for the grid fallback check. The scene's
    // paint order now puts the grid behind windows, so this is not a clip hole.
    return window ? drawnRect(window, window->frameGeometry()) : RectF();
}

QPointF UltrabolicEffect::toReal(Window *window, const QPointF &point) const
{
    if (!window) {
        return point;
    }
    const double scale = scaleFor(window);
    if (scale >= 0.999) {
        return point;
    }
    // The render transform is anchored at the full bounding-box centre, not at
    // the drawn box's top-left. The inverse is therefore the same centre with
    // the vector divided by the scale.
    const QPointF anchor = window->visibleGeometry().center();
    return anchor + (point - anchor) / scale;
}

Window *UltrabolicEffect::windowAt(const QPointF &point, bool *deadArea) const
{
    if (deadArea) {
        *deadArea = false;
    }
    if (!workspace()) {
        return nullptr;
    }

    const QList<Window *> &stacking = workspace()->stackingOrder();
    for (auto it = stacking.crbegin(); it != stacking.crend(); ++it) {
        Window *window = *it;
        if (!window || window->isDeleted() || window->isMinimized() || window->isHidden()
            || window->isHiddenByShowDesktop() || !window->isOnCurrentDesktop() || !window->isOnCurrentActivity()) {
            continue;
        }
        if (isLayerShell(window)) {
            // Shell surfaces (background, panels, launchers) are not ours.
            // When a scaled window above them left a dead area, pass the
            // event through to the shell surface instead of swallowing it.
            if (window->hitTest(point)) {
                return (deadArea && *deadArea) ? window : nullptr;
            }
            continue;
        }
        if (window->isPopupWindow()) {
            // Popups are not scaled. Let KWin's own popup filter handle them,
            // unless a dead area is the reason we are scanning behind.
            if (window->hitTest(point)) {
                return (deadArea && *deadArea) ? window : nullptr;
            }
            continue;
        }
        if (window->isDock() || window->isDesktop() || window->isSpecialWindow()) {
            if (window->hitTest(point)) {
                return (deadArea && *deadArea) ? window : nullptr;
            }
            continue;
        }
        if (!window->isClient()) {
            continue;
        }

        if (isScaled(window)) {
            if (drawnBox(window).contains(point)) {
                if (window->hitTest(toReal(window, point))) {
                    return window;
                }
                continue;
            }
            if (window->visibleGeometry().contains(point) && deadArea) {
                *deadArea = true;
            }
            continue;
        }

        if (window->hitTest(point)) {
            return window;
        }
    }
    return nullptr;
}

Window *UltrabolicEffect::drawnWindowAt(const QPointF &point) const
{
    if (!workspace()) {
        return nullptr;
    }
    const QList<Window *> &stacking = workspace()->stackingOrder();
    for (auto it = stacking.crbegin(); it != stacking.crend(); ++it) {
        Window *window = *it;
        if (!window || window->isDeleted() || window->isMinimized() || window->isHidden()
            || window->isHiddenByShowDesktop() || !window->isOnCurrentDesktop() || !window->isOnCurrentActivity()) {
            continue;
        }
        if (isLayerShell(window)) {
            if (window->hitTest(point)) {
                return nullptr;
            }
            continue;
        }
        if (window->isPopupWindow()) {
            if (window->hitTest(point)) {
                return nullptr;
            }
            continue;
        }
        if (!window->isClient() || window->isDesktop()) {
            continue;
        }
        if (window->isDock() || window->isSpecialWindow()) {
            if (window->hitTest(point)) {
                return nullptr;
            }
            continue;
        }
        if (isScaled(window)) {
            if (drawnBox(window).contains(point)) {
                return window;
            }
            continue;
        }
        // An unscaled window above the point is what the user sees; leave
        // Alt+drag to KWin's normal window action.
        if (window->hitTest(point)) {
            return nullptr;
        }
    }
    return nullptr;
}

bool UltrabolicEffect::enter(Window *window, const QPointF &point, bool force, bool warp)
{
    if (!window || !window->surface()) {
        return false;
    }

    const QPointF real = toReal(window, point);
    const QPointF local = window->mapToLocal(real);
    SurfaceInterface *root = window->surface();
    if (!force && !root->inputSurfaceAt(local)) {
        qCDebug(lcUltrabolic) << "enter: no input surface at" << local << "for" << window->caption();
        return false;
    }

    const auto [surface, childLocal] = root->mapToInputSurface(local);
    QMatrix4x4 toChild;
    toChild.translate(childLocal.x() - local.x(), childLocal.y() - local.y());
    const QMatrix4x4 transformation = toChild * window->inputTransformation();

    SeatInterface *seat = waylandServer()->seat();
    if (m_hoverSurface != surface || seat->focusedPointerSurface() != surface) {
        seat->notifyPointerEnter(surface, real, transformation);
        m_hoverSurface = surface;
    } else {
        seat->setFocusedPointerSurfaceTransformation(transformation);
        if (warp) {
            seat->notifyPointerWarp(real);
        } else {
            seat->notifyPointerMotion(real);
        }
    }
    seat->notifyPointerFrame();
    return true;
}

void UltrabolicEffect::leave()
{
    if (!m_hoverSurface) {
        return;
    }
    SeatInterface *seat = waylandServer()->seat();
    if (seat->focusedPointerSurface() == m_hoverSurface) {
        seat->notifyPointerLeave();
        seat->notifyPointerFrame();
    }
    m_hoverSurface = nullptr;
}

bool UltrabolicEffect::forwardButton(PointerButtonEvent *event)
{
    SeatInterface *seat = waylandServer()->seat();
    seat->setTimestamp(event->timestamp);
    seat->notifyPointerButton(event->nativeButton ? event->nativeButton : event->button, event->state);
    seat->notifyPointerFrame();
    return true;
}

bool UltrabolicEffect::forwardAxis(PointerAxisEvent *event)
{
    SeatInterface *seat = waylandServer()->seat();
    seat->setTimestamp(event->timestamp);
    seat->notifyPointerAxis(event->orientation, event->delta, event->deltaV120, event->source, event->inverted);
    seat->notifyPointerFrame();
    return true;
}

void UltrabolicEffect::forwardRelativeMotion(Window *window, PointerMotionEvent *event)
{
    if (!window || event->warp || event->delta.isNull()) {
        return;
    }
    const double scale = scaleFor(window);
    if (scale <= 0.001) {
        return;
    }
    // Relative deltas are in output coordinates. Divide by the field scale so
    // a locked pointer moves 1:1 with the drawn (scaled) content.
    SeatInterface *seat = waylandServer()->seat();
    seat->relativePointerMotion(event->delta / scale, event->deltaUnaccelerated / scale, event->timestamp);
}

bool UltrabolicEffect::sendDecorationAxis(Window *window, PointerAxisEvent *event)
{
    if (!window || !window->decoration()) {
        return false;
    }
    const QPointF real = toReal(window, event->position);
    const QPointF local = real - window->pos();
    const QPoint angleDelta = event->orientation == Qt::Vertical
        ? QPoint(0, qRound(event->delta))
        : QPoint(qRound(event->delta), 0);
    QWheelEvent wheel(local, real, QPoint(), angleDelta, event->buttons, event->modifiers,
                      Qt::NoScrollPhase, event->inverted);
    wheel.setAccepted(false);
    QCoreApplication::sendEvent(window->decoration(), &wheel);
    return wheel.isAccepted();
}

void UltrabolicEffect::sendDecorationHover(Window *window, const QPointF &point)
{
    if (!window || !window->decoration()) {
        return;
    }
    const QPointF local = toReal(window, point) - window->pos();
    QHoverEvent event(QEvent::HoverMove, local, local, local, Qt::NoModifier);
    QCoreApplication::sendEvent(window->decoration(), &event);
}

bool UltrabolicEffect::sendDecorationPress(Window *window, PointerButtonEvent *event)
{
    if (!window || !window->decoration()) {
        return false;
    }
    const QPointF real = toReal(window, event->position);
    const QPointF local = real - window->pos();

    QHoverEvent hover(QEvent::HoverMove, local, local, local, Qt::NoModifier);
    QCoreApplication::sendEvent(window->decoration(), &hover);

    QMouseEvent press(QEvent::MouseButtonPress, local, real, event->button, event->buttons, event->modifiers);
    press.setTimestamp(std::chrono::duration_cast<std::chrono::milliseconds>(event->timestamp).count());
    press.setAccepted(false);
    QCoreApplication::sendEvent(window->decoration(), &press);
    if (press.isAccepted()) {
        m_decorationWindow = window;
        m_decorationKWinPolicy = false;
        return true;
    }
    return false;
}

void UltrabolicEffect::sendDecorationRelease(PointerButtonEvent *event)
{
    Window *window = m_decorationWindow;
    m_decorationWindow = nullptr;
    const bool kwinPolicy = std::exchange(m_decorationKWinPolicy, false);
    if (!window) {
        return;
    }
    if (kwinPolicy) {
        if (window->decoration()) {
            window->processDecorationButtonRelease(event->button);
        }
        return;
    }
    if (!window->decoration()) {
        return;
    }
    const QPointF real = toReal(window, event->position);
    const QPointF local = real - window->pos();

    QMouseEvent release(QEvent::MouseButtonRelease, local, real, event->button, event->buttons, event->modifiers);
    release.setTimestamp(std::chrono::duration_cast<std::chrono::milliseconds>(event->timestamp).count());
    release.setAccepted(false);
    QCoreApplication::sendEvent(window->decoration(), &release);
}

void UltrabolicEffect::connectDamageSignals(Window *window)
{
    if (!window || m_damageConnected.contains(window)) {
        return;
    }
    EffectWindow *effectWindow = window->effectWindow();
    if (!effectWindow) {
        return;
    }
    m_damageConnected.insert(window);
    connect(effectWindow, &EffectWindow::windowDamaged, this, [this, window]() {
        if (!m_enabled || !isScaled(window) || window->isHidden() || window->isHiddenByShowDesktop()) {
            return;
        }
        // KWin damages the real box. The drawn box is inside it, but content
        // damage at the real edges can miss the scaled body entirely, which
        // makes a scaled app look frozen until it moves. Repaint the tight
        // drawn frame box for every damage notification.
        effects->addRepaint(clipBox(window));
    });
}

void UltrabolicEffect::connectMoveSignals(Window *window)
{
    if (!window || m_moveConnected.contains(window)) {
        return;
    }
    m_moveConnected.insert(window);
    qCDebug(lcUltrabolic) << "connect move signals" << window->caption();

    connect(window, &Window::interactiveMoveResizeStarted, this, [this, window]() {
        qCDebug(lcUltrabolic) << "native move started" << window->caption()
                             << "move" << window->isInteractiveMove()
                             << "resize" << window->isInteractiveResize()
                             << "field" << isFieldWindow(window)
                             << "active" << (m_moveWindow != nullptr);
        if (!m_enabled || m_moveWindow || !window->isInteractiveMove() || window->isInteractiveResize()
            || m_pressWindow != window || !isFieldWindow(window)) {
            return;
        }
        beginNativeMove(window);
    });

    connect(window, &Window::interactiveMoveResizeFinished, this, [this, window]() {
        if (m_nativeMoveActive && m_moveWindow == window) {
            finishMove();
        }
    });
}

void UltrabolicEffect::beginNativeMove(Window *window)
{
    if (!window) {
        return;
    }

    // Use the press snapshot when available. KWin's interactive move starts
    // asynchronously after a client-side decoration asked for it; by then the
    // pointer may already have moved and a naive snapshot would lose the
    // grabbed point.
    const bool havePress = (m_pressWindow == window);
    const double scale = havePress ? m_pressScale : scaleFor(window);
    if (scale <= 0.001) {
        return;
    }
    const QPointF cursor = havePress ? m_pressPosition : effects->cursorPos();
    const RectF bbox = window->visibleGeometry();
    const RectF drawn = drawnBox(window);

    m_grabWindow = nullptr;
    m_moveWindow = window;
    m_moveStart = cursor;
    m_moveLast = cursor;
    // Prefer the frame captured at the press. KWin's interactive move can
    // start after the pointer already moved; using the later frame would make
    // an Esc restore compare unequal to the cancelled geometry.
    m_moveInitialFrame = (havePress && !m_pressInitialFrame.isEmpty())
        ? m_pressInitialFrame
        : window->frameGeometry();
    m_moveHotspot = havePress ? m_pressHotspot : (cursor - drawn.topLeft()) / scale;
    m_moveBboxOffset = havePress ? m_pressBboxOffset : (bbox.topLeft() - window->frameGeometry().topLeft());
    m_moveExtent = havePress ? m_pressExtent : bbox.size();
    m_moveScale = scale;
    m_moveSide = fieldSide(window->output(), cursor, m_config->config());
    m_moveMoved = true;
    m_nativeMoveActive = true;

    if (input() && input()->pointer()) {
        input()->pointer()->setEffectsOverrideCursor(Qt::SizeAllCursor);
    }
    setScaleOverride(window, scale);
    effects->addRepaintFull();

    // The client's move request can be delivered after the pointer has already
    // moved. Re-apply the press hotspot at the current pointer so a late
    // interactive-move start does not leave the window at its old position.
    updateMove(cursor, true);
}

void UltrabolicEffect::startMove(Window *window, const QPointF &point)
{
    if (!window) {
        return;
    }
    // A restored original is re-armed on the next gesture; suppression only
    // prevents a loop within the same drag.
    m_widgetSuppressed.remove(window);
    m_widgetEdgeWindow = nullptr;
    m_widgetEdgeClock.invalidate();
    m_widgetEdgeAtRight = false;
    leave();
    qCDebug(lcUltrabolic) << "start move" << window->caption() << point;

    const double scale = scaleFor(window);
    if (scale <= 0.001) {
        return;
    }

    const RectF bbox = window->visibleGeometry();
    const RectF drawn = drawnBox(window);
    m_grabWindow = nullptr;
    m_moveWindow = window;
    m_moveStart = point;
    m_moveLast = point;
    m_moveInitialFrame = window->frameGeometry();
    m_moveHotspot = (point - drawn.topLeft()) / scale;
    m_moveBboxOffset = bbox.topLeft() - window->frameGeometry().topLeft();
    m_moveExtent = bbox.size();
    m_moveScale = scale;
    m_moveSide = fieldSide(window->output(), point, m_config->config());
    m_moveMoved = false;
    m_nativeMoveActive = false;

    if (input() && input()->pointer()) {
        input()->pointer()->setEffectsOverrideCursor(Qt::SizeAllCursor);
    }
    // The scale override and repaint are applied by updateMove() only after the
    // drag threshold, so a plain click does not change anything.
}

LogicalOutput *UltrabolicEffect::moveOutput() const
{
    LogicalOutput *output = workspace() ? workspace()->outputAt(m_moveLast) : nullptr;
    if (!output && m_moveWindow) {
        output = m_moveWindow->output();
    }
    return output;
}

void UltrabolicEffect::applyMovePosition()
{
    Window *window = m_moveWindow;
    if (!window) {
        return;
    }
    LogicalOutput *output = moveOutput();
    if (!output) {
        return;
    }
    const double scale = m_moveScale;
    const QPointF bboxTopLeft = m_moveLast
        - m_moveHotspot * scale
        - QPointF(m_moveExtent.width() * (1.0 - scale) / 2.0, m_moveExtent.height() * (1.0 - scale) / 2.0);
    QPointF frameTopLeft = bboxTopLeft - m_moveBboxOffset;
    frameTopLeft = clampX(window, frameTopLeft, m_moveLast, scale, output);

    m_moveTargetPos = frameTopLeft;
    m_moveTargetValid = true;
    if (frameTopLeft != window->frameGeometry().topLeft()) {
        window->move(frameTopLeft);
    }
}

KWin::RectF UltrabolicEffect::realFrameForDrawnFrame(Window *window, const RectF &drawnFrame,
                                                     LogicalOutput *output, double *scale) const
{
    if (!window || !output || !scale) {
        return window ? window->frameGeometry() : RectF();
    }

    const RectF frame = window->frameGeometry();
    const RectF visible = window->visibleGeometry();
    const double shadowLeft = std::max(0.0, frame.left() - visible.left());
    const double shadowTop = std::max(0.0, frame.top() - visible.top());
    const double shadowRight = std::max(0.0, visible.right() - frame.right());
    const double shadowBottom = std::max(0.0, visible.bottom() - frame.bottom());

    double s = std::clamp(*scale, 0.02, 1.0);
    RectF visibleDrawn;
    for (int iteration = 0; iteration < 4; ++iteration) {
        visibleDrawn = RectF(drawnFrame.left() - shadowLeft * s,
                             drawnFrame.top() - shadowTop * s,
                             drawnFrame.width() + (shadowLeft + shadowRight) * s,
                             drawnFrame.height() + (shadowTop + shadowBottom) * s);
        const double centreLocal = visibleDrawn.center().x() - output->geometry().x();

        RectF area = output->geometryF();
        if (workspace()) {
            const RectF usable = workspace()->clientArea(PlacementArea, output);
            if (!usable.isEmpty()) {
                area = usable;
            }
        }
        const Bands bands = bandsPx(output->geometry().width(), m_config->config());
        s = fitScaleAt(scaleAt(centreLocal, output->geometry().width(), m_config->config()),
                       centreLocal,
                       visibleDrawn.width(),
                       area.left() - output->geometry().x(),
                       area.right() - output->geometry().x(),
                       bands.left > 0.5,
                       bands.right > 0.5,
                       m_config->config().shape);
    }

    const QPointF centre = visibleDrawn.center();
    const QSizeF visibleSize(visibleDrawn.width() / s, visibleDrawn.height() / s);
    const RectF realVisible(centre - QPointF(visibleSize.width() / 2.0, visibleSize.height() / 2.0), visibleSize);
    *scale = s;
    return RectF(realVisible.left() + shadowLeft,
                 realVisible.top() + shadowTop,
                 realVisible.width() - shadowLeft - shadowRight,
                 realVisible.height() - shadowTop - shadowBottom);
}

int UltrabolicEffect::resizeEdgesAt(Window *window, const QPointF &point) const
{
    if (!window || !isScaled(window)) {
        return 0;
    }
    const RectF drawn = drawnRect(window, window->frameGeometry());
    if (!drawn.contains(point)) {
        return 0;
    }

    const double margin = std::min(7.0, std::min(drawn.width(), drawn.height()) / 4.0);
    // Client-side decorations draw their own titlebar at the top edge. Keep a
    // very small top resize strip there so a titlebar drag still reaches the
    // client and starts a native move.
    const double topMargin = window->decoration() ? margin : std::min(2.0, margin);
    int edges = 0;
    if (point.x() - drawn.left() <= margin) {
        edges |= ResizeLeft;
    }
    if (drawn.right() - point.x() <= margin) {
        edges |= ResizeRight;
    }
    if (point.y() - drawn.top() <= topMargin) {
        edges |= ResizeTop;
    }
    if (drawn.bottom() - point.y() <= margin) {
        edges |= ResizeBottom;
    }

    // A very small drawn box can be within the margin of both sides; keep the
    // nearer one so the gesture has a single gravity.
    if ((edges & ResizeLeft) && (edges & ResizeRight)) {
        if (point.x() - drawn.left() < drawn.right() - point.x()) {
            edges &= ~ResizeRight;
        } else {
            edges &= ~ResizeLeft;
        }
    }
    if ((edges & ResizeTop) && (edges & ResizeBottom)) {
        if (point.y() - drawn.top() < drawn.bottom() - point.y()) {
            edges &= ~ResizeBottom;
        } else {
            edges &= ~ResizeTop;
        }
    }
    return edges;
}

void UltrabolicEffect::startResize(Window *window, int edges, const QPointF &point)
{
    if (!window || !edges) {
        return;
    }
    leave();
    m_grabWindow = nullptr;
    m_decorationWindow = nullptr;
    m_decorationKWinPolicy = false;
    m_pressWindow = nullptr;
    m_titlebarClickClock.invalidate();
    m_titlebarClickWindow = nullptr;
    m_moveWindow = nullptr;
    m_moveTargetValid = false;

    m_resizeWindow = window;
    m_resizeEdges = edges;
    m_resizePress = point;
    m_resizeInitialDrawn = drawnRect(window, window->frameGeometry());
    m_resizeScale = scaleFor(window);
    m_resizeMoved = false;
    m_resizeTargetValid = false;

    const RectF frame = window->frameGeometry();
    const RectF client = window->clientGeometry();
    const RectF visible = window->visibleGeometry();
    const QSizeF minimum = window->minSize();
    const double decorationWidth = std::max(0.0, frame.width() - client.width());
    const double decorationHeight = std::max(0.0, frame.height() - client.height());
    const double shadowWidth = std::max(0.0, visible.width() - frame.width());
    const double shadowHeight = std::max(0.0, visible.height() - frame.height());
    const double minVisibleWidth = minimum.width() + decorationWidth + shadowWidth;
    const double minVisibleHeight = minimum.height() + decorationHeight + shadowHeight;
    m_resizeMinDrawn = QSizeF(minVisibleWidth * m_resizeScale, minVisibleHeight * m_resizeScale);

    if (input() && input()->pointer()) {
        input()->pointer()->setEffectsOverrideCursor(cursorForResizeEdges(edges));
    }
    setScaleOverride(window, m_resizeScale);
    qCDebug(lcUltrabolic) << "start resize" << window->caption() << "edges" << edges << point;
}

void UltrabolicEffect::updateResize(const QPointF &point)
{
    Window *window = m_resizeWindow;
    if (!window) {
        return;
    }
    const QPointF delta = point - m_resizePress;
    if (!m_resizeMoved && delta.manhattanLength() <= 3.0) {
        return;
    }
    m_resizeMoved = true;

    LogicalOutput *output = workspace()->outputAt(point);
    if (!output) {
        output = window->output();
    }
    if (!output) {
        return;
    }

    RectF area = output->geometryF();
    if (workspace()) {
        const RectF usable = workspace()->clientArea(PlacementArea, output);
        if (!usable.isEmpty()) {
            area = usable;
        }
    }

    double left = m_resizeInitialDrawn.left();
    double top = m_resizeInitialDrawn.top();
    double right = m_resizeInitialDrawn.right();
    double bottom = m_resizeInitialDrawn.bottom();
    if (m_resizeEdges & ResizeLeft) {
        left += delta.x();
        left = std::max(left, area.left());
        if (right - left < m_resizeMinDrawn.width()) {
            left = right - m_resizeMinDrawn.width();
        }
    }
    if (m_resizeEdges & ResizeRight) {
        right += delta.x();
        right = std::min(right, area.right());
        if (right - left < m_resizeMinDrawn.width()) {
            right = left + m_resizeMinDrawn.width();
        }
    }
    if (m_resizeEdges & ResizeTop) {
        top += delta.y();
        top = std::max(top, area.top());
        if (bottom - top < m_resizeMinDrawn.height()) {
            top = bottom - m_resizeMinDrawn.height();
        }
    }
    if (m_resizeEdges & ResizeBottom) {
        bottom += delta.y();
        bottom = std::min(bottom, area.bottom());
        if (bottom - top < m_resizeMinDrawn.height()) {
            bottom = top + m_resizeMinDrawn.height();
        }
    }

    const RectF targetDrawn(left, top, right - left, bottom - top);
    const RectF before = drawnBox(window);
    double scale = m_resizeScale;
    const RectF target = realFrameForDrawnFrame(window, targetDrawn, output, &scale);
    m_resizeScale = scale;
    m_resizeTargetFrame = target;
    m_resizeTargetValid = true;
    setScaleOverride(window, scale);
    if (target != window->frameGeometry()) {
        window->moveResize(target);
    }

    const RectF after = drawnBox(window);
    if (before != after) {
        effects->addRepaint(before.united(after));
    }
}

void UltrabolicEffect::finishResize()
{
    Window *window = m_resizeWindow;
    if (window) {
        clearScaleOverride(window);
        effects->addRepaintFull();
    }
    m_resizeWindow = nullptr;
    m_resizeEdges = 0;
    m_resizeMoved = false;
    m_resizeTargetValid = false;
    if (input() && input()->pointer()) {
        input()->pointer()->removeEffectsOverrideCursor();
    }
}

void UltrabolicEffect::updateMove(const QPointF &point, bool snap)
{
    Q_UNUSED(snap);
    qCDebug(lcUltrabolic) << "update move" << point << "window" << (m_moveWindow ? m_moveWindow->caption() : QStringLiteral("-"));
    if (!m_moveWindow) {
        return;
    }
    m_moveLast = point;
    if (!m_moveMoved && (point - m_moveStart).manhattanLength() > 3.0) {
        m_moveMoved = true;
    }
    if (!m_moveMoved) {
        return;
    }

    Window *window = m_moveWindow;
    LogicalOutput *output = workspace()->outputAt(point);
    if (!output) {
        output = window->output();
    }
    if (!output) {
        return;
    }

    const RectF before = drawnBox(window);
    const bool widget = isWidgetWindow(window);
    double target = 1.0;
    int side = 0;
    if (!widget) {
        const double a = m_moveExtent.width() / 2.0 - m_moveHotspot.x();
        const double localX = point.x() - output->geometry().x();
        side = fieldSide(output, point, m_config->config());
        const bool stashSide = side != 0;
        // Solve the equilibrium exactly on every motion. A rate limiter made a
        // fast drag that stopped before the next frame visibly lag behind, and
        // the compositor may not paint again while the pointer is still.
        target = std::clamp(solveFieldScale(localX,
                                            a,
                                            output->geometry().width(),
                                            m_config->config(),
                                            m_moveScale,
                                            stashSide),
                            0.0, 1.0);

        // Apply the same outer-edge fit cap as scaleFor(), so a wide window
        // cannot be dragged underneath a panel or sidebar. The cap usually
        // needs one or two fixed-point passes because changing the scale moves
        // the centre.
        RectF area = output->geometryF();
        if (workspace()) {
            const RectF usable = workspace()->clientArea(PlacementArea, output);
            if (!usable.isEmpty()) {
                area = usable;
            }
        }
        const Bands bands = bandsPx(output->geometry().width(), m_config->config());
        for (int iteration = 0; iteration < 4; ++iteration) {
            const double centreLocal = localX + a * target;
            const double fitted = fitScaleAt(target,
                                             centreLocal,
                                             m_moveExtent.width(),
                                             area.left() - output->geometry().x(),
                                             area.right() - output->geometry().x(),
                                             bands.left > 0.5,
                                             bands.right > 0.5,
                                             m_config->config().shape);
            const bool stable = std::abs(fitted - target) < 1e-9;
            target = fitted;
            if (stable) {
                break;
            }
        }
    }

    m_moveScale = target >= 0.999 ? 1.0 : target;
    m_moveSide = side;
    setScaleOverride(window, m_moveScale);

    applyMovePosition();

    // Pull a widget far enough out of its stash and the real window takes over
    // under the cursor for the rest of the gesture.
    if (widgetLeavingStash(window, output)) {
        if (switchBackDuringMove(window, point, output)) {
            return;
        }
    } else {
        updateWidgetEdgeState(window, output);
    }

    const RectF after = drawnBox(window);
    if (before != after) {
        effects->addRepaint(before.united(after));
    }
}

void UltrabolicEffect::finishMove()
{
    qCDebug(lcUltrabolic) << "finish move" << (m_moveWindow ? m_moveWindow->caption() : QStringLiteral("-")) << "native" << m_nativeMoveActive;
    if (m_moveWindow) {
        // Settle the exact equilibrium one last time before dropping the
        // override; otherwise the window snaps back to the field value at its
        // old position.
        Window *window = m_moveWindow;
        const bool cancelledNativeMove = m_nativeMoveActive
            && window->frameGeometry() == m_moveInitialFrame;
        if (m_enabled && m_moveMoved && !cancelledNativeMove) {
            updateMove(m_moveLast, true);
            clearScaleOverride(window);
            // The field scale at the final real centre can be larger than the
            // override used inside the stash. Iterate the visual-box clamp with
            // that final scale so release cannot grow the drawn box past an
            // edge. Do this only after a real drag; a plain click must not
            // rewrite geometry.
            for (int i = 0; i < 8; ++i) {
                const QPointF current = window->frameGeometry().topLeft();
                const QPointF clamped = clampX(window, current, m_moveLast, scaleFor(window), window->output());
                if (clamped == current) {
                    break;
                }
                window->move(clamped);
            }
            if (m_enabled && m_moveMoved)
                widgetMoveFinished(window);
        } else {
            clearScaleOverride(window);
        }
        effects->addRepaintFull();
    }
    m_moveWindow = nullptr;
    m_moveMoved = false;
    m_nativeMoveActive = false;
    m_moveTargetValid = false;
    m_moveScale = 1.0;
    m_moveSide = 0;
    m_widgetEdgeWindow = nullptr;
    m_widgetEdgeClock.invalidate();
    m_widgetEdgeAtRight = false;
    if (input() && input()->pointer()) {
        input()->pointer()->removeEffectsOverrideCursor();
    }
    if (m_overlays) {
        // Layer destructors release GL textures, so a context must be current
        // even though this runs from the input path.
        if (!EglContext::currentContext() && effects->openglContext()) {
            (void)effects->openglContext()->makeCurrent();
        }
        m_overlays->clearHighlight();
    }
    m_lastRows.clear();
    damageAll();
}

void UltrabolicEffect::reloadWidgets()
{
    const Config &config = m_config->config();
    const bool changed = !m_widgetsValid || config.widgetEnabled != m_lastWidgetEnabled || config.widgetRules != m_lastWidgetRules;
    m_widgetsValid = true;
    m_lastWidgetEnabled = config.widgetEnabled;
    m_lastWidgetRules = config.widgetRules;

    if (changed || !m_enabled || !config.widgetEnabled) {
        if (!m_widgetSlots.empty() || m_pendingWidget) {
            restoreWidgets();
        }
    }
}

namespace
{
RectF drawnFrameBox(Window *window, double scale)
{
    const RectF frame = window->frameGeometry();
    const QPointF anchor = window->visibleGeometry().center();
    const QPointF topLeft = anchor + (frame.topLeft() - anchor) * scale;
    return RectF(topLeft, frame.size() * scale);
}
}

void UltrabolicEffect::placeWidget(Window *widget, LogicalOutput *output, bool atRight, int centreY, int width, int height)
{
    if (!widget || !output) {
        return;
    }

    RectF area = output->geometryF();
    if (workspace()) {
        const RectF usable = workspace()->clientArea(PlacementArea, output);
        if (!usable.isEmpty()) {
            area = usable;
        }
    }

    // Widget cards are rendered 1:1, so pin the real frame to the usable edge
    // instead of iterating the field scale.
    const double edge = atRight ? area.right() : area.left();
    const double left = atRight ? edge - width : edge;
    widget->moveResize(RectF(left, centreY - height / 2.0, width, height));
}

bool UltrabolicEffect::isWidgetWindow(Window *window) const
{
    if (!window) {
        return false;
    }
    if (std::any_of(m_widgetSlots.cbegin(), m_widgetSlots.cend(), [window](const WidgetSlot &slot) {
            return slot.widget == window;
        })) {
        return true;
    }
    // The launched window is 1:1 from its first frame, before it has been
    // placed and registered as a slot. Use the direct PID here: this runs for
    // every window on every scale query, so the full descendant walk stays in
    // widgetWindowAdded().
    return m_pendingWidget && m_pendingWidget->pid > 0
        && window->pid() == m_pendingWidget->pid;
}

bool UltrabolicEffect::widgetTriggerEdge(Window *window, LogicalOutput *output, bool *atRight) const
{
    if (atRight) {
        *atRight = false;
    }
    if (!window || !output || isWidgetWindow(window) || m_widgetSuppressed.contains(window)) {
        return false;
    }

    const Config &config = m_config->config();
    if (!config.widgetEnabled || config.widgetRules.isEmpty() || !matchWidgetRule(config, window)) {
        return false;
    }

    // Trigger on the drawn frame edge, not on the field scale at the window
    // centre. A wide window's centre never reaches edge_scale while its drawn
    // edge is pinned to the usable edge, so a minimum-scale gate would make
    // widgets unreachable for exactly the windows that need them.
    RectF area = output->geometryF();
    if (workspace()) {
        const RectF usable = workspace()->clientArea(PlacementArea, output);
        if (!usable.isEmpty()) {
            area = usable;
        }
    }
    const Bands bands = bandsPx(output->geometry().width(), config);
    const RectF drawn = drawnFrameBox(window, scaleFor(window));
    const double margin = std::max(config.widgetEdgeThreshold,
                                   output->geometry().width() * config.widgetPushFraction);
    const bool atLeft = bands.left > 0.5 && drawn.left() <= area.left() + margin;
    const bool atRightEdge = bands.right > 0.5 && drawn.right() >= area.right() - margin;
    if (!atLeft && !atRightEdge) {
        return false;
    }

    if (atRight) {
        *atRight = atRightEdge && (!atLeft || (area.right() - drawn.right()) <= (drawn.left() - area.left()));
    }
    return true;
}

void UltrabolicEffect::updateWidgetEdgeState(Window *window, LogicalOutput *output)
{
    bool atRight = false;
    if (widgetTriggerEdge(window, output, &atRight)) {
        if (m_widgetEdgeWindow != window) {
            m_widgetEdgeWindow = window;
            m_widgetEdgeClock.start();
        }
        m_widgetEdgeAtRight = atRight;
    } else {
        m_widgetEdgeWindow = nullptr;
        m_widgetEdgeClock.invalidate();
        m_widgetEdgeAtRight = false;
    }
}

bool UltrabolicEffect::widgetLeavingStash(Window *widget, LogicalOutput *output) const
{
    if (!widget || !output) {
        return false;
    }
    const auto slot = std::find_if(m_widgetSlots.begin(), m_widgetSlots.end(), [widget](const WidgetSlot &entry) {
        return entry.widget == widget;
    });
    if (slot == m_widgetSlots.end()) {
        return false;
    }

    const Config &config = m_config->config();
    const Bands bands = bandsPx(output->geometry().width(), config);
    const double band = slot->atRight ? bands.right : bands.left;
    if (band <= 0.5) {
        return scaleFor(widget) >= 0.999;
    }

    RectF area = output->geometryF();
    if (workspace()) {
        const RectF usable = workspace()->clientArea(PlacementArea, output);
        if (!usable.isEmpty()) {
            area = usable;
        }
    }

    // The widget is pinned at the usable edge. Pulling it inward by the detach
    // fraction of the band is enough to restore the original; it does not have
    // to travel all the way to the focus horizon.
    const double margin = std::max(1.0, band * config.widgetDetachFraction);
    const RectF drawn = drawnFrameBox(widget, scaleFor(widget));
    const double pulled = slot->atRight ? area.right() - drawn.right() : drawn.left() - area.left();
    qCDebug(lcUltrabolic) << "widget detach check" << widget->caption()
                          << "right" << slot->atRight
                          << "edge" << area.right()
                          << "drawn" << drawn
                          << "pulled" << pulled
                          << "margin" << margin;
    return pulled >= margin;
}

void UltrabolicEffect::repinWidget(WidgetSlot &slot)
{
    Window *widget = slot.widget;
    if (!widget || widget->isDeleted()) {
        return;
    }
    LogicalOutput *output = widget->output();
    if (!output) {
        return;
    }
    const RectF frame = widget->frameGeometry();
    const int centreY = qRound(drawnFrameBox(widget, scaleFor(widget)).center().y());
    placeWidget(widget, output, slot.atRight, centreY, qRound(frame.width()), qRound(frame.height()));
}

bool UltrabolicEffect::switchBackDuringMove(Window *widget, const QPointF &point, LogicalOutput *output)
{
    const auto slot = std::find_if(m_widgetSlots.begin(), m_widgetSlots.end(), [widget](const WidgetSlot &entry) {
        return entry.widget == widget;
    });
    if (slot == m_widgetSlots.end()) {
        return false;
    }

    Window *original = slot->original;
    if (!original || original->isDeleted()) {
        return false;
    }

    const RectF widgetDrawn = drawnBox(widget);
    const RectF originalFrame = original->frameGeometry();
    const QPointF centre = widgetDrawn.center();
    original->moveResize(RectF(centre - QPointF(originalFrame.width() / 2.0, originalFrame.height() / 2.0), originalFrame.size()));
    original->setHidden(false);
    if (workspace()) {
        workspace()->raiseWindow(original);
        workspace()->activateWindow(original, true);
    }

    widget->setHidden(true);
    widget->closeWindow();
    m_widgetSlots.erase(slot);
    m_widgetSuppressed.insert(original);
    m_widgetEdgeWindow = nullptr;
    m_widgetEdgeClock.invalidate();
    m_widgetEdgeAtRight = false;

    // Continue the same button gesture with the real window. Recompute the
    // drawn grab point so the cursor keeps holding the window it grabbed.
    leave();
    m_moveWindow = original;
    m_moveInitialFrame = original->frameGeometry();
    m_moveHotspot = point - drawnBox(original).topLeft();
    const double scale = scaleFor(original);
    if (scale > 0.001) {
        m_moveHotspot /= scale;
    }
    m_moveBboxOffset = original->visibleGeometry().topLeft() - original->frameGeometry().topLeft();
    m_moveExtent = original->visibleGeometry().size();
    m_moveScale = scale;
    m_moveSide = fieldSide(output, point, m_config->config());
    m_moveTargetValid = false;
    setScaleOverride(original, m_moveScale);

    effects->addRepaintFull();
    // The scene may still have the widget's old box queued in this paint cycle;
    // repaint again once the swap has settled.
    QTimer::singleShot(0, this, [this]() { damageAll(); });
    qCDebug(lcUltrabolic) << "widget: swap under cursor to" << original->caption();
    return true;
}

void UltrabolicEffect::widgetMoveFinished(Window *window)
{
    if (!window || !m_enabled) {
        return;
    }

    const Config &config = m_config->config();
    LogicalOutput *output = window->output();
    if (!output) {
        return;
    }

    const auto widgetSlot = std::find_if(m_widgetSlots.begin(), m_widgetSlots.end(), [window](const WidgetSlot &slot) {
        return slot.widget == window;
    });

    if (widgetSlot != m_widgetSlots.end()) {
        if (widgetLeavingStash(window, output)) {
            restoreWidgetSlot(*widgetSlot);
            m_widgetSlots.erase(widgetSlot);
        } else {
            // A widget lives at the outer edge of its slot. A nudge that stays
            // inside the stash snaps back instead of parking there.
            repinWidget(*widgetSlot);
        }
        return;
    }

    if (!config.widgetEnabled || config.widgetRules.isEmpty()) {
        return;
    }
    if (m_widgetSuppressed.contains(window)) {
        return;
    }
    for (const WidgetSlot &slot : m_widgetSlots) {
        if (slot.original == window) {
            return;
        }
    }
    if (m_pendingWidget && m_pendingWidget->original == window) {
        return;
    }
    if (m_pendingWidget) {
        // Only one pending widget at a time; its launched window has not been
        // correlated yet.
        return;
    }

    if (config.widgetDwellMs > 0
        && (m_widgetEdgeWindow != window || !m_widgetEdgeClock.isValid()
            || m_widgetEdgeClock.elapsed() < config.widgetDwellMs)) {
        return;
    }

    const WidgetRule *rule = matchWidgetRule(config, window);
    if (!rule) {
        return;
    }

    // The trigger uses the usable edge (panel/dock struts and gaps already
    // applied), not the monitor bezel. The port reserves no space of its own.
    RectF area = output->geometryF();
    if (workspace()) {
        const RectF usable = workspace()->clientArea(PlacementArea, output);
        if (!usable.isEmpty()) {
            area = usable;
        }
    }

    const Bands bands = bandsPx(output->geometry().width(), config);
    const RectF drawn = drawnFrameBox(window, scaleFor(window));
    if (drawn.right() < output->geometry().x() || drawn.left() > output->geometry().right()) {
        return;
    }

    const bool atLeft = bands.left > 0.5 && drawn.left() <= area.left() + config.widgetEdgeThreshold;
    const bool atRight = bands.right > 0.5 && drawn.right() >= area.right() - config.widgetEdgeThreshold;
    if (!atLeft && !atRight) {
        return;
    }

    const qint64 pid = window->pid();
    const QString token = QStringLiteral("ultrabolic-%1-%2").arg(QCoreApplication::applicationPid()).arg(++m_widgetGeneration);
    const int width = rule->width > 0 ? rule->width : 320;
    const int height = rule->height > 0 ? rule->height : 200;
    const int centreY = qRound(drawn.center().y());

    QString program;
    QStringList arguments;
    const QStringList parts = QProcess::splitCommand(rule->command);
    if (!parts.isEmpty() && !QStandardPaths::findExecutable(parts.first()).isEmpty()) {
        program = parts.first();
        arguments = parts.mid(1);
    } else {
        program = QStringLiteral("/bin/sh");
        arguments = {QStringLiteral("-c"), rule->command};
    }
    if (program.isEmpty()) {
        return;
    }

    QProcessEnvironment env = QProcessEnvironment::systemEnvironment();
    env.insert(QStringLiteral("ULTRABOLIC_WIDGET_TOKEN"), token);
    env.insert(QStringLiteral("ULTRABOLIC_WIDGET_WIDTH"), QString::number(width));
    env.insert(QStringLiteral("ULTRABOLIC_WIDGET_HEIGHT"), QString::number(height));
    if (pid > 0) {
        env.insert(QStringLiteral("ULTRABOLIC_WIDGET_PID"), QString::number(pid));
    }

    QProcess process;
    process.setProgram(program);
    process.setArguments(arguments);
    process.setProcessEnvironment(env);

    qint64 childPid = 0;
    if (!process.startDetached(&childPid)) {
        qCWarning(lcUltrabolic) << "widget: failed to launch" << rule->command;
        return;
    }

    qCDebug(lcUltrabolic) << "widget: launch" << window->caption() << "right" << atRight << "pid" << childPid;

    auto pending = std::make_unique<PendingWidget>();
    pending->original = window;
    pending->pid = childPid;
    pending->token = token;
    pending->width = width;
    pending->height = height;
    pending->centreY = centreY;
    pending->atRight = atRight;
    pending->generation = m_widgetGeneration;
    const quint64 generation = m_widgetGeneration;
    m_pendingWidget = std::move(pending);

    QTimer::singleShot(4000, this, [this, generation]() {
        if (m_pendingWidget && m_pendingWidget->generation == generation) {
            m_pendingWidget.reset();
        }
    });
}

void UltrabolicEffect::widgetWindowAdded(EffectWindow *effectWindow)
{
    if (!m_pendingWidget || !effectWindow) {
        return;
    }
    Window *window = windowOf(effectWindow);
    if (!window || window->isDeleted() || window == m_pendingWidget->original) {
        return;
    }
    if (!window->isNormalWindow() && !window->isDialog()) {
        return;
    }
    if (isLayerShell(window) || window->isPopupWindow() || window->isSpecialWindow()) {
        return;
    }
    if (m_pendingWidget->pid > 0 && !processIsDescendant(window->pid(), static_cast<pid_t>(m_pendingWidget->pid))) {
        return;
    }
    const QString token = processEnvironmentValue(window->pid(), QStringLiteral("ULTRABOLIC_WIDGET_TOKEN"));
    if (!token.isEmpty() && token != m_pendingWidget->token) {
        return;
    }

    Window *original = m_pendingWidget->original;
    if (!original || original->isDeleted() || !original->isOnCurrentDesktop()) {
        m_pendingWidget.reset();
        return;
    }

    if (window->isFullScreen()) {
        window->setFullScreen(false);
    }
    if (window->isMinimized()) {
        window->setMinimized(false);
    }

    const int width = m_pendingWidget->width;
    const int height = m_pendingWidget->height;
    const int centreY = m_pendingWidget->centreY;
    const bool atRight = m_pendingWidget->atRight;

    if (workspace()) {
        workspace()->raiseWindow(window);
    }

    LogicalOutput *output = original->output();
    if (!output) {
        output = window->output();
    }
    if (!output) {
        window->closeWindow();
        m_pendingWidget.reset();
        return;
    }

    // Hide the source before placing the card so no frame can show both the
    // large original and the widget, which otherwise leaves a large body
    // behind the card until the next repaint.
    original->setHidden(true);
    placeWidget(window, output, atRight, centreY, width, height);

    WidgetSlot slot;
    slot.original = original;
    slot.widget = window;
    slot.atRight = atRight;
    m_widgetSlots.push_back(slot);

    if (workspace()) {
        workspace()->activateWindow(window, true);
    }

    m_pendingWidget.reset();
    effects->addRepaintFull();
    // The original's last painted frame and the new card can be in the same
    // queued scene update; schedule one settled frame so no stale body remains
    // behind the card.
    QTimer::singleShot(0, this, [this]() { damageAll(); });

    qCInfo(lcUltrabolic) << "widget up for" << original->caption() << "right" << atRight;
}

void UltrabolicEffect::widgetWindowDeleted(Window *window)
{
    if (!window) {
        return;
    }

    m_widgetSuppressed.remove(window);

    if (m_pendingWidget && m_pendingWidget->original == window) {
        m_pendingWidget.reset();
        return;
    }

    const auto asOriginal = std::find_if(m_widgetSlots.begin(), m_widgetSlots.end(), [window](const WidgetSlot &slot) {
        return slot.original == window;
    });
    if (asOriginal != m_widgetSlots.end()) {
        if (Window *widget = asOriginal->widget) {
            if (!widget->isDeleted()) {
                widget->closeWindow();
            }
        }
        m_widgetSlots.erase(asOriginal);
        return;
    }

    const auto asWidget = std::find_if(m_widgetSlots.begin(), m_widgetSlots.end(), [window](const WidgetSlot &slot) {
        return slot.widget == window;
    });
    if (asWidget != m_widgetSlots.end()) {
        Window *original = asWidget->original;
        if (original && !original->isDeleted()) {
            original->setHidden(false);
            m_widgetSuppressed.insert(original);
            if (workspace()) {
                workspace()->raiseWindow(original);
            }
            m_widgetRestoreFocus = original;
        }
        m_widgetSlots.erase(asWidget);
    }
}

void UltrabolicEffect::widgetTick()
{
    if (!m_enabled) {
        return;
    }

    reloadWidgets();

    if (m_widgetRestoreFocus) {
        Window *original = m_widgetRestoreFocus;
        m_widgetRestoreFocus = nullptr;
        if (original && !original->isDeleted() && !original->isHidden() && workspace()) {
            workspace()->activateWindow(original, true);
        }
    }

    for (size_t index = 0; index < m_widgetSlots.size();) {
        WidgetSlot &slot = m_widgetSlots[index];
        Window *original = slot.original;
        Window *widget = slot.widget;

        const bool originalAlive = original && !original->isDeleted() && original->isOnCurrentDesktop()
            && original->isOnCurrentActivity() && !original->isFullScreen() && !original->isMinimized()
            && original->maximizeMode() == MaximizeRestore && original->quickTileMode() == QuickTileMode(QuickTileFlag::None)
            && !original->tile();
        const bool widgetAlive = widget && !widget->isDeleted();

        if (originalAlive && widgetAlive) {
            ++index;
            continue;
        }

        if (originalAlive) {
            original->setHidden(false);
            if (workspace()) {
                workspace()->raiseWindow(original);
            }
            m_widgetRestoreFocus = original;
        }
        if (widget && !widget->isDeleted()) {
            widget->closeWindow();
        }
        m_widgetSlots.erase(m_widgetSlots.begin() + static_cast<std::ptrdiff_t>(index));
    }
}

void UltrabolicEffect::restoreWidgetSlot(WidgetSlot &slot)
{
    Window *original = slot.original;
    Window *widget = slot.widget;

    if (original && !original->isDeleted()) {
        if (widget && !widget->isDeleted()) {
            const RectF widgetFrame = widget->frameGeometry();
            const RectF originalFrame = original->frameGeometry();
            original->moveResize(RectF(widgetFrame.center() - QPointF(originalFrame.width() / 2.0, originalFrame.height() / 2.0), originalFrame.size()));
        }
        original->setHidden(false);
        m_widgetSuppressed.insert(original);
        if (workspace()) {
            workspace()->raiseWindow(original);
            workspace()->activateWindow(original, true);
        }
    }

    if (widget && !widget->isDeleted()) {
        widget->closeWindow();
    }
}

void UltrabolicEffect::restoreWidgets()
{
    for (WidgetSlot &slot : m_widgetSlots) {
        restoreWidgetSlot(slot);
    }
    m_widgetSlots.clear();
    m_pendingWidget.reset();
    m_widgetRestoreFocus = nullptr;
    m_widgetSuppressed.clear();
    effects->addRepaintFull();
}

QPointF UltrabolicEffect::clampX(Window *window, const QPointF &pos, const QPointF &pointer, double scale, LogicalOutput *output) const
{
    if (!window || scale >= 0.999) {
        return pos;
    }
    if (!output) {
        output = window->output();
    }
    if (!output) {
        return pos;
    }

    // The usable edge is the placement area, which excludes panel/dock struts
    // and gaps. The port reserves no space of its own, so nothing has to be
    // added back.
    RectF area = output->geometryF();
    if (workspace()) {
        const RectF usable = workspace()->clientArea(PlacementArea, output);
        if (!usable.isEmpty()) {
            area = usable;
        }
    }
    if (pointer.x() < area.x() || pointer.x() > area.right()) {
        return pos;
    }

    // The bands (and therefore which sides clamp) come from the output
    // geometry; the grid is drawn over the whole output.
    const Bands bands = bandsPx(output->geometry().width(), m_config->config());
    const bool clampLeft = bands.left > 0.5;
    const bool clampRight = bands.right > 0.5;
    if (!clampLeft && !clampRight) {
        return pos;
    }

    const RectF frame = window->frameGeometry();
    const RectF visible = window->visibleGeometry();
    // The render anchor is the visible (shadow-inclusive) centre, so the drawn
    // frame box is offset from the real frame by c * (1 - scale), where c is
    // the anchor's distance from the real frame's left edge. Clamping with the
    // frame box (not the shadow box) follows the shared reserved-edge rule.
    const double centreOffset = visible.center().x() - frame.left();
    const double visualWidth = frame.width() * scale;
    const double offsetX = centreOffset * (1.0 - scale);
    const double minX = area.x() - offsetX;
    const double maxX = area.x() + area.width() - offsetX - visualWidth;

    QPointF out = pos;
    if (clampLeft && clampRight) {
        out.setX(maxX < minX ? (minX + maxX) / 2.0 : std::clamp(out.x(), minX, maxX));
    } else if (clampLeft) {
        out.setX(std::max(out.x(), minX));
    } else {
        out.setX(std::min(out.x(), maxX));
    }
    return out;
}

bool UltrabolicEffect::handlePointerMotion(PointerMotionEvent *event)
{
    if (!m_enabled) {
        return false;
    }
    if (SeatInterface *seat = waylandServer()->seat()) {
        seat->setTimestamp(event->timestamp);
    }
    if (m_resizeWindow) {
        updateResize(event->position);
        return true;
    }
    if (!m_moveWindow && m_pressWindow && (event->buttons & Qt::LeftButton)
        && m_pressWindow->isInteractiveMove() && !m_pressWindow->isInteractiveResize()) {
        // The native-move signal can arrive after the first motion event when
        // the move was requested by a client-side decoration.
        beginNativeMove(m_pressWindow);
    }
    if (m_moveWindow) {
        updateMove(event->position);
        return true;
    }

    // An active implicit grab belongs to the client until every button is up.
    // Do not send pointer leave when the cursor leaves the drawn box.
    if (m_grabWindow) {
        if (event->buttons == Qt::NoButton) {
            m_grabWindow = nullptr;
        } else {
            if (enter(m_grabWindow, event->position, true, event->warp)) {
                forwardRelativeMotion(m_grabWindow, event);
            }
            return true;
        }
    }
    if (event->buttons != Qt::NoButton) {
        // Another component owns the implicit grab (for example an unscaled
        // window). Let KWin's normal pointer path deliver it.
        return false;
    }

    bool dead = false;
    Window *window = windowAt(event->position, &dead);
    if (window && isScaled(window)) {
        if (enter(window, event->position, false, event->warp)) {
            forwardRelativeMotion(window, event);
            return true;
        }
        if (m_hoverSurface) {
            leave();
        }
        sendDecorationHover(window, event->position);
        return true;
    }
    if (window && dead) {
        if (enter(window, event->position)) {
            return true;
        }
        return true;
    }

    if (m_hoverSurface) {
        leave();
    }
    return dead;
}

bool UltrabolicEffect::handlePointerButton(PointerButtonEvent *event)
{
    if (!m_enabled) {
        return false;
    }
    if (SeatInterface *seat = waylandServer()->seat()) {
        seat->setTimestamp(event->timestamp);
    }

    if (event->state == PointerButtonState::Released) {
        m_pressWindow = nullptr;
        if (m_resizeWindow) {
            finishResize();
            return true;
        }
        if (m_moveWindow) {
            const bool native = m_nativeMoveActive;
            finishMove();
            if (m_decorationWindow) {
                // Clear KWin's decoration policy state (double-click timer and
                // the pending pointer-button-down) for a titlebar press that
                // started a move.
                sendDecorationRelease(event);
            }
            // A native CSD move is owned by KWin's interactive-move filter;
            // let it see the release so it can leave move mode.
            return !native;
        }
        if (m_decorationWindow) {
            sendDecorationRelease(event);
            return true;
        }
        if (m_grabWindow) {
            Window *window = m_grabWindow;
            forwardButton(event);
            if (event->buttons == Qt::NoButton) {
                m_grabWindow = nullptr;
            }
            Q_UNUSED(window);
            return true;
        }
        return false;
    }

    if (m_grabWindow && event->buttons != Qt::NoButton) {
        enter(m_grabWindow, event->position, true);
        forwardButton(event);
        return true;
    }

    bool dead = false;
    Window *window = windowAt(event->position, &dead);
    qCDebug(lcUltrabolic) << "press" << event->position << "window" << (window ? window->caption() : QStringLiteral("-"))
                         << "scaled" << (window && isScaled(window)) << "dead" << dead;

    if (event->button == Qt::LeftButton && window && isFieldWindow(window)) {
        const double scale = scaleFor(window);
        if (scale > 0.001) {
            const RectF bbox = window->visibleGeometry();
            const RectF drawn = drawnBox(window);
            m_pressWindow = window;
            m_pressPosition = event->position;
            m_pressScale = scale;
            m_pressHotspot = (event->position - drawn.topLeft()) / scale;
            m_pressBboxOffset = bbox.topLeft() - window->frameGeometry().topLeft();
            m_pressExtent = bbox.size();
            m_pressInitialFrame = window->frameGeometry();
        }
    }

    if (event->button == Qt::LeftButton && (event->modifiers & Qt::AltModifier)) {
        if (Window *candidate = drawnWindowAt(event->position)) {
            workspace()->activateWindow(candidate);
            startMove(candidate, event->position);
            return true;
        }
    }

    if (window && isScaled(window)) {
        workspace()->activateWindow(window);

        const QPointF local = toReal(window, event->position) - window->pos();
        bool onButton = false;
        if (window->decoration()) {
            const auto buttons = window->decoration()->findChildren<KDecoration3::DecorationButton *>();
            for (KDecoration3::DecorationButton *button : buttons) {
                if (button->isVisible() && button->geometry().contains(local)) {
                    onButton = true;
                    break;
                }
            }
        }
        if (window->decoration() && onButton && sendDecorationPress(window, event)) {
            return true;
        }

        // Decoration buttons win over the resize border so a scaled close
        // button stays clickable.
        const int resizeEdges = event->button == Qt::LeftButton
            ? resizeEdgesAt(window, event->position)
            : 0;
        if (resizeEdges) {
            startResize(window, resizeEdges, event->position);
            return true;
        }

        qCDebug(lcUltrabolic) << "press local" << local << "deco" << (window->decoration() != nullptr)
                             << "onButton" << onButton
                             << "frame" << window->frameGeometry()
                             << "visible" << window->visibleGeometry()
                             << "scale" << scaleFor(window)
                             << "drawn" << drawnBox(window)
                             << "titleBar" << (window->decoration() ? window->decoration()->titleBar() : QRectF());
        if (window->decoration() && window->decoration()->titleBar().contains(local)) {
            // Run KWin's decoration policy first (double-click, raise, window
            // menu, mouse-command bindings). A normal left press leaves
            // KWin's interactive-move pointer-down flag set; start our own
            // move because KWin's hover model uses real geometry and would
            // never deliver processDecorationMove for a scaled window.
            const bool leftButton = event->button == Qt::LeftButton;
            const bool doubleClick = leftButton
                && m_titlebarClickWindow == window
                && m_titlebarClickClock.isValid()
                && m_titlebarClickClock.elapsed() <= QGuiApplication::styleHints()->mouseDoubleClickInterval();
            if (leftButton) {
                if (doubleClick) {
                    m_titlebarClickClock.invalidate();
                    m_titlebarClickWindow = nullptr;
                } else {
                    m_titlebarClickWindow = window;
                    m_titlebarClickClock.start();
                }
            }
            sendDecorationHover(window, event->position);
            window->processDecorationButtonPress(local, toReal(window, event->position), event->button);
            if (leftButton) {
                // processDecorationButtonPress also arms KWin's delayed
                // interactive move. KWin's hover model is based on real
                // geometry, so that move would never receive the scaled
                // motion. Cancel it and run the move below instead.
                window->processDecorationButtonRelease(Qt::LeftButton);
            }
            m_decorationWindow = window;
            m_decorationKWinPolicy = true;
            if (leftButton && !doubleClick) {
                startMove(window, event->position);
            }
            return true;
        }
        if (event->button == Qt::LeftButton && (event->modifiers & Qt::AltModifier)) {
            startMove(window, event->position);
            return true;
        }

        if (window->decoration() && sendDecorationPress(window, event)) {
            return true;
        }

        if (enter(window, event->position)) {
            forwardButton(event);
            m_grabWindow = window;
            return true;
        }
        return true;
    }

    if (window && dead) {
        if (enter(window, event->position)) {
            forwardButton(event);
            m_grabWindow = window;
            return true;
        }
        return true;
    }

    if (m_grabWindow) {
        forwardButton(event);
        return true;
    }
    return dead;
}

bool UltrabolicEffect::handlePointerAxis(PointerAxisEvent *event)
{
    if (!m_enabled) {
        return false;
    }
    if (SeatInterface *seat = waylandServer()->seat()) {
        seat->setTimestamp(event->timestamp);
    }

    bool dead = false;
    Window *window = m_grabWindow ? m_grabWindow.data() : windowAt(event->position, &dead);
    if (window && (m_grabWindow || isScaled(window))) {
        if (isScaled(window) && !enter(window, event->position, m_grabWindow != nullptr)) {
            // No client input surface (for example the titlebar of an SSD
            // window): offer the wheel to the decoration instead of eating it.
            if (sendDecorationAxis(window, event)) {
                return true;
            }
            return false;
        }
        return forwardAxis(event);
    }
    if (window && dead) {
        if (enter(window, event->position)) {
            return forwardAxis(event);
        }
        return true;
    }

    if (m_hoverSurface) {
        leave();
    }
    return dead;
}


bool UltrabolicEffect::handleTouchDown(TouchDownEvent *event)
{
    if (!m_enabled) {
        return false;
    }
    Window *window = m_touchWindow;
    if (!window) {
        window = windowAt(event->pos);
        if (!window || !isScaled(window) || !window->surface()) {
            return false;
        }
    }
    SeatInterface *seat = waylandServer()->seat();
    if (!seat) {
        return false;
    }
    seat->setTimestamp(event->time);
    const QPointF real = toReal(window, event->pos);
    if (!seat->notifyTouchDown(window->surface(), window->bufferGeometry().topLeft(), event->id, real)) {
        if (m_touchIds.isEmpty()) {
            m_touchWindow = nullptr;
        }
        return false;
    }
    m_touchWindow = window;
    m_touchIds.insert(event->id);
    return true;
}

bool UltrabolicEffect::handleTouchMotion(TouchMotionEvent *event)
{
    if (!m_enabled || !m_touchWindow || !m_touchIds.contains(event->id)) {
        return false;
    }
    SeatInterface *seat = waylandServer()->seat();
    if (!seat) {
        return false;
    }
    seat->setTimestamp(event->time);
    seat->notifyTouchMotion(event->id, toReal(m_touchWindow, event->pos));
    return true;
}

bool UltrabolicEffect::handleTouchUp(TouchUpEvent *event)
{
    if (!m_enabled || !m_touchWindow || !m_touchIds.contains(event->id)) {
        return false;
    }
    SeatInterface *seat = waylandServer()->seat();
    if (seat) {
        seat->setTimestamp(event->time);
        seat->notifyTouchUp(event->id);
    }
    m_touchIds.remove(event->id);
    if (m_touchIds.isEmpty()) {
        m_touchWindow = nullptr;
    }
    return true;
}

bool UltrabolicEffect::handleTouchCancel()
{
    if (!m_touchWindow) {
        m_touchIds.clear();
        return false;
    }
    if (SeatInterface *seat = waylandServer()->seat()) {
        seat->notifyTouchCancel();
    }
    m_touchWindow = nullptr;
    m_touchIds.clear();
    return true;
}

bool UltrabolicEffect::handleTouchFrame()
{
    if (!m_touchWindow) {
        return false;
    }
    if (SeatInterface *seat = waylandServer()->seat()) {
        seat->notifyTouchFrame();
    }
    return true;
}

void UltrabolicEffect::prePaintScreen(ScreenPrePaintData &data)
{
    widgetTick();
    effects->prePaintScreen(data);

    // KWin's interactive-move machinery can still nudge the real geometry
    // while a client-side move is in progress. Re-assert our computed target
    // every frame so the window cannot visibly drift to the native position
    // while the button is held.
    if (m_resizeWindow && m_resizeTargetValid) {
        if (m_resizeWindow->frameGeometry() != m_resizeTargetFrame) {
            m_resizeWindow->moveResize(m_resizeTargetFrame);
            effects->addRepaintFull();
        }
    }
    if (m_moveWindow && m_moveTargetValid) {
        if (m_moveWindow->frameGeometry().topLeft() != m_moveTargetPos) {
            m_moveWindow->move(m_moveTargetPos);
            effects->addRepaint(clipBox(m_moveWindow));
        }
    }

    if (data.screen) {
        const RowSet rows = rowSetFor(data.screen);
        const auto it = m_lastRows.find(data.screen);
        if (it == m_lastRows.end() || it.value() != rows) {
            // A highlight row is much wider than the damage produced by the
            // moving window. Repaint the whole output when the row set changes
            // so no tails or old rows survive.
            data.paint += data.screen->geometry();
            m_lastRows.insert(data.screen, rows);
        }
    }

    QSet<EffectWindow *> wanted;
    if (m_enabled) {
        const QList<EffectWindow *> windows = effects->stackingOrder();
        for (EffectWindow *window : windows) {
            Window *w = windowOf(window);
            if (!w) {
                continue;
            }
            connectMoveSignals(w);
            connectDamageSignals(w);
            if (isScaled(w)) {
                wanted.insert(window);
                // Track the full drawn box for damage; the tight frame box is
                // only used when clipping the grid.
                const RectF box = drawnBox(w);
                const auto it = m_lastDrawn.find(window);
                if (it == m_lastDrawn.end() || it.value() != box) {
                    if (it != m_lastDrawn.end()) {
                        data.paint += it.value().toAlignedRect();
                    }
                    data.paint += box.toAlignedRect();
                    m_lastDrawn.insert(window, box);
                }
            } else if (m_lastDrawn.contains(window)) {
                data.paint += m_lastDrawn.take(window).toAlignedRect();
            }
        }
    } else if (!m_lastDrawn.isEmpty()) {
        for (const RectF &box : std::as_const(m_lastDrawn)) {
            data.paint += box.toAlignedRect();
        }
        m_lastDrawn.clear();
    }

    for (EffectWindow *window : std::as_const(m_redirected)) {
        if (!wanted.contains(window)) {
            unredirectScaled(window);
        }
    }
    m_redirected = wanted;
    for (EffectWindow *window : std::as_const(m_redirected)) {
        redirectScaled(window);
    }
}

void UltrabolicEffect::prePaintWindow(RenderView *view, EffectWindow *window, WindowPrePaintData &data)
{
    if (m_enabled) {
        Window *w = windowOf(window);
        if (w && isScaled(w)) {
            // The drawn box is always smaller than the real box (edge_scale <=
            // 1), so the scene's real-geometry clip still contains it. Marking
            // the window transformed would force KWin to repaint the whole
            // screen every frame; translucency avoids occlusion culling without
            // paying that cost.
            data.setTranslucent();
        }
    }
    effects->prePaintWindow(view, window, data);
}

void UltrabolicEffect::apply(EffectWindow *window, int mask, WindowPaintData &data, WindowQuadList &quads)
{
    Q_UNUSED(mask);
    Q_UNUSED(data);

    Window *w = windowOf(window);
    if (!w || !m_enabled) {
        return;
    }
    const double scale = scaleFor(w);
    if (scale >= 0.999) {
        return;
    }

    // Positions passed to apply() are relative to the window's frame top-left.
    const RectF bbox = w->visibleGeometry().translated(-w->frameGeometry().topLeft());
    const QPointF anchor = bbox.center();
    for (WindowQuad &quad : quads) {
        for (int i = 0; i < 4; ++i) {
            const QPointF source(quad[i].x(), quad[i].y());
            const QPointF transformed = anchor + (source - anchor) * scale;
            quad[i].setX(transformed.x());
            quad[i].setY(transformed.y());
        }
    }
}

void UltrabolicEffect::postPaintScreen()
{
    effects->postPaintScreen();
}

RowSet UltrabolicEffect::rowSetFor(LogicalOutput *output) const
{
    RowSet rows;
    if (!m_enabled || !output || m_config->config().gridMode < 2 || !m_moveWindow) {
        return rows;
    }
    Window *window = m_moveWindow;
    if (window->output() != output) {
        return rows;
    }
    const double scale = scaleFor(window);
    if (scale <= 0.001) {
        return rows;
    }
    const RectF box = window->visibleGeometry();
    const double cy = box.center().y() - output->geometry().y();
    const double height = output->geometry().height();

    rows.active = true;
    rows.kc = qRound((cy - height / 2.0) / (CELL * scale));
    rows.span = std::max(0, qRound(box.height() / (2.0 * CELL)));
    return rows;
}

void UltrabolicEffect::invalidateOverlays()
{
    if (m_overlays) {
        if (!EglContext::currentContext() && effects->openglContext()) {
            (void)effects->openglContext()->makeCurrent();
        }
        m_overlays->clear();
    }
    m_lastRows.clear();
    ++m_overlayRevision;
}

void UltrabolicEffect::damageAll()
{
    effects->addRepaintFull();
}

bool UltrabolicEffect::paintScreen(const RenderTarget &renderTarget, const RenderViewport &viewport, int mask, const Region &deviceRegion, LogicalOutput *screen)
{
    ++m_frames;
    if (screen) {
        m_screenDamage.insert(screen, deviceRegion);
        m_gridDrawn.remove(screen);
    }

    if (!effects->paintScreen(renderTarget, viewport, mask, deviceRegion, screen)) {
        if (screen) {
            m_screenDamage.remove(screen);
            m_gridDrawn.remove(screen);
        }
        return false;
    }

    // If there was no window above the desktop layer, the grid still has to be
    // painted over the wallpaper/desktop background. Do not paint it over an
    // upper window that simply was not repainted in this frame.
    bool upperWindowInDamage = false;
    if (screen) {
        for (EffectWindow *window : effects->stackingOrder()) {
            Window *w = windowOf(window);
            if (!w || w->output() != screen || w->layer() <= DesktopLayer || w->isDeleted()
                || w->isMinimized() || w->isHidden() || w->isHiddenByShowDesktop()
                || !w->isOnCurrentDesktop() || !w->isOnCurrentActivity()) {
                continue;
            }
            if (deviceRegion.intersects(viewport.transform().map(
                    viewport.mapToDeviceCoordinatesAligned(clipBox(w)),
                    viewport.deviceSize()))) {
                upperWindowInDamage = true;
                break;
            }
        }
    }
    if (screen && !m_gridDrawn.contains(screen) && !upperWindowInDamage) {
        drawGrid(renderTarget, viewport, screen, deviceRegion);
        m_gridDrawn.insert(screen);
    }
    if (screen) {
        m_screenDamage.remove(screen);
    }
    return true;
}

bool UltrabolicEffect::paintWindow(const RenderTarget &renderTarget, const RenderViewport &viewport, EffectWindow *window, int mask, const Region &deviceRegion, WindowPaintData &data)
{
    Window *w = windowOf(window);
    if (w) {
        LogicalOutput *output = w->output();
        if (output && m_screenDamage.contains(output) && w->layer() > DesktopLayer && !m_gridDrawn.contains(output)) {
            // Draw the grid immediately before the first window above the
            // desktop layer. The scene has already painted the wallpaper and
            // shell background, but no normal/foreground window yet. This puts
            // the grid behind every window, panel, bar and popup instead of
            // trying to cut holes around them after the scene.
            drawGrid(renderTarget, viewport, output, m_screenDamage.value(output, deviceRegion));
            m_gridDrawn.insert(output);
        }
    }
    return effects->paintWindow(renderTarget, viewport, window, mask, deviceRegion, data);
}

void UltrabolicEffect::drawGrid(const RenderTarget &renderTarget, const RenderViewport &viewport, LogicalOutput *output, const Region &damage)
{
    if (!m_enabled || !output || m_config->config().gridMode <= 0) {
        return;
    }

    GLTexture *gridTexture = m_overlays->gridTextureFor(output, m_config->config(), m_overlayRevision);
    const HighlightTexture highlight = m_overlays->highlightTextureFor(output, m_config->config(), rowSetFor(output), m_overlayRevision);
    if (!gridTexture && !highlight.texture) {
        return;
    }

    // `damage` is in framebuffer (already transformed) coordinates. Clip it to
    // the full render target rather than the untransformed logical viewport:
    // on a rotated output the framebuffer has swapped dimensions.
    Region clip = damage.intersected(Region(renderTarget.transformedRect()));
    if (clip.isEmpty()) {
        return;
    }

    GLShader *shader = ShaderManager::instance()->shader(ShaderTrait::MapTexture | ShaderTrait::TransformColorspace);
    if (!shader) {
        return;
    }
    ShaderBinder binder(shader);

    const Rect geometry = output->geometry();
    const qreal scale = output->scale();
    const QSize deviceSize = viewport.deviceSize();
    QMatrix4x4 baseMvp = viewport.projectionMatrix();
    baseMvp.translate(geometry.x() * scale, geometry.y() * scale);
    shader->setColorspaceUniforms(ColorDescription::sRGB, renderTarget.colorDescription(), RenderingIntent::Perceptual);

    // GLTexture/GLVertexBuffer interpret the scissor region with a
    // bottom-left origin, while the damage region is top-left.
    Region scissor;
    const int framebufferHeight = renderTarget.transformedSize().height();
    for (const Rect &rect : clip.rects()) {
        scissor += Rect(rect.x(), framebufferHeight - (rect.y() + rect.height()), rect.width(), rect.height());
    }

    glEnable(GL_BLEND);
    glBlendFunc(GL_ONE, GL_ONE_MINUS_SRC_ALPHA);
    glEnable(GL_SCISSOR_TEST);
    if (gridTexture) {
        shader->setUniform(GLShader::Mat4Uniform::ModelViewProjectionMatrix, baseMvp);
        gridTexture->render(scissor, QSizeF(deviceSize), true);
    }
    if (highlight.texture) {
        // The highlight texture contains only the band that can hold the
        // moving window. Translate it to the band's output-local position
        // instead of stretching it over the whole output.
        QMatrix4x4 highlightMvp = baseMvp;
        highlightMvp.translate(0.0, std::round(highlight.top * scale));
        shader->setUniform(GLShader::Mat4Uniform::ModelViewProjectionMatrix, highlightMvp);
        highlight.texture->render(scissor,
                                  QSizeF(deviceSize.width(), std::round(highlight.height * scale)),
                                  true);
    }
    glDisable(GL_SCISSOR_TEST);
    glDisable(GL_BLEND);
}

} // namespace ultrabolic
