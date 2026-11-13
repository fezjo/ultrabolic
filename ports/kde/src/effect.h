#pragma once

#include "config.h"
#include "overlay.h"

#include <effect/offscreeneffect.h>
#include <core/rect.h>
#include <core/region.h>

#include <QElapsedTimer>
#include <QHash>
#include <QPointer>
#include <QSet>
#include <QSizeF>
#include <QString>

#include <map>
#include <memory>
#include <vector>

namespace KWin
{
class EffectWindow;
class GLTexture;
class LogicalOutput;
class RenderTarget;
class RenderViewport;
class RenderView;
class SurfaceInterface;
class Window;
class WindowPaintData;
class WindowPrePaintData;
class WindowQuadList;
struct PointerAxisEvent;
struct PointerButtonEvent;
struct PointerMotionEvent;
struct TouchDownEvent;
struct TouchMotionEvent;
struct TouchUpEvent;
}

namespace ultrabolic
{

class UltrabolicInputFilter;
class ScaledWindowData;

class UltrabolicEffect : public KWin::OffscreenEffect
{
    Q_OBJECT
    Q_CLASSINFO("D-Bus Interface", "org.kde.kwin.ultrabolic")

public:
    UltrabolicEffect();
    ~UltrabolicEffect() override;

    static bool supported();

    void prePaintScreen(KWin::ScreenPrePaintData &data) override;
    bool paintScreen(const KWin::RenderTarget &renderTarget, const KWin::RenderViewport &viewport, int mask, const KWin::Region &deviceRegion, KWin::LogicalOutput *screen) override;
    bool paintWindow(const KWin::RenderTarget &renderTarget, const KWin::RenderViewport &viewport, KWin::EffectWindow *window, int mask, const KWin::Region &deviceRegion, KWin::WindowPaintData &data) override;
    bool drawWindow(const KWin::RenderTarget &renderTarget, const KWin::RenderViewport &viewport, KWin::EffectWindow *window, int mask, const KWin::Region &deviceRegion, KWin::WindowPaintData &data) override;
    bool blocksDirectScanout() const override;
    void prePaintWindow(KWin::RenderView *view, KWin::EffectWindow *window, KWin::WindowPrePaintData &data) override;
    void postPaintScreen() override;
    void apply(KWin::EffectWindow *window, int mask, KWin::WindowPaintData &data, KWin::WindowQuadList &quads) override;

    bool handlePointerMotion(KWin::PointerMotionEvent *event);
    bool handlePointerButton(KWin::PointerButtonEvent *event);
    bool handlePointerAxis(KWin::PointerAxisEvent *event);
    bool handleTouchDown(KWin::TouchDownEvent *event);
    bool handleTouchMotion(KWin::TouchMotionEvent *event);
    bool handleTouchUp(KWin::TouchUpEvent *event);
    bool handleTouchCancel();
    bool handleTouchFrame();

public Q_SLOTS:
    Q_SCRIPTABLE QString probe() const;
    Q_SCRIPTABLE QString state() const;
    Q_SCRIPTABLE void reload();
    Q_SCRIPTABLE void setEnabled(bool enabled);
    Q_SCRIPTABLE bool enabled() const;
    Q_SCRIPTABLE quint64 frameCount() const;

private:
    KWin::Window *windowOf(KWin::EffectWindow *window) const;
    bool isFieldWindow(KWin::Window *window) const;
    bool isScaled(KWin::Window *window) const;
    double scaleFor(KWin::EffectWindow *window) const;
    double scaleFor(KWin::Window *window) const;
    void setScaleOverride(KWin::Window *window, double scale);
    void clearScaleOverride(KWin::Window *window);
    void clearScaleOverrides();

    KWin::RectF drawnBox(KWin::Window *window) const;
    KWin::RectF drawnRect(KWin::Window *window, const KWin::RectF &real) const;
    KWin::RectF clipBox(KWin::Window *window) const;
    QPointF toReal(KWin::Window *window, const QPointF &point) const;
    KWin::Window *windowAt(const QPointF &point, bool *deadArea = nullptr) const;
    KWin::Window *drawnWindowAt(const QPointF &point) const;

    bool enter(KWin::Window *window, const QPointF &point, bool force = false, bool warp = false);
    void leave();
    bool forwardButton(KWin::PointerButtonEvent *event);
    bool forwardAxis(KWin::PointerAxisEvent *event);
    void forwardRelativeMotion(KWin::Window *window, KWin::PointerMotionEvent *event);
    void sendDecorationHover(KWin::Window *window, const QPointF &point);
    bool sendDecorationPress(KWin::Window *window, KWin::PointerButtonEvent *event);
    void sendDecorationRelease(KWin::PointerButtonEvent *event);
    bool sendDecorationAxis(KWin::Window *window, KWin::PointerAxisEvent *event);

    void reloadWidgets();
    void widgetMoveFinished(KWin::Window *window);
    void widgetWindowAdded(KWin::EffectWindow *window);
    void widgetWindowDeleted(KWin::Window *window);
    void widgetTick();
    void restoreWidgets();
    void placeWidget(KWin::Window *widget, KWin::LogicalOutput *output, bool atRight, int centreY, int width, int height);
    bool widgetLeavingStash(KWin::Window *widget, KWin::LogicalOutput *output) const;
    bool isWidgetWindow(KWin::Window *window) const;
    bool widgetTriggerEdge(KWin::Window *window, KWin::LogicalOutput *output, bool *atRight) const;
    void updateWidgetEdgeState(KWin::Window *window, KWin::LogicalOutput *output);

    struct WidgetSlot
    {
        QPointer<KWin::Window> original;
        QPointer<KWin::Window> widget;
        bool atRight = false;
    };

    struct PendingWidget
    {
        QPointer<KWin::Window> original;
        qint64 pid = 0;
        QString token;
        int width = 320;
        int height = 200;
        int centreY = 0;
        bool atRight = false;
        quint64 generation = 0;
    };

    void restoreWidgetSlot(WidgetSlot &slot);
    void repinWidget(WidgetSlot &slot);
    bool switchBackDuringMove(KWin::Window *widget, const QPointF &point, KWin::LogicalOutput *output);

    void startMove(KWin::Window *window, const QPointF &point);
    void beginNativeMove(KWin::Window *window);
    int resizeEdgesAt(KWin::Window *window, const QPointF &point) const;
    void startResize(KWin::Window *window, int edges, const QPointF &point);
    void updateResize(const QPointF &point);
    void finishResize();
    KWin::RectF realFrameForDrawnFrame(KWin::Window *window, const KWin::RectF &drawnFrame,
                                       KWin::LogicalOutput *output, double *scale) const;
    void connectMoveSignals(KWin::Window *window);
    void connectDamageSignals(KWin::Window *window);
    void updateMove(const QPointF &point, bool snap = false);
    KWin::LogicalOutput *moveOutput() const;
    void applyMovePosition();
    void finishMove();
    QPointF clampX(KWin::Window *window, const QPointF &pos, const QPointF &pointer, double scale, KWin::LogicalOutput *output = nullptr) const;

    RowSet rowSetFor(KWin::LogicalOutput *output) const;
    void drawGrid(const KWin::RenderTarget &renderTarget, const KWin::RenderViewport &viewport, KWin::LogicalOutput *output, const KWin::Region &damage);
    void redirectScaled(KWin::EffectWindow *window);
    void unredirectScaled(KWin::EffectWindow *window);
    void invalidateOverlays();
    void damageAll();

    ConfigLoader *m_config = nullptr;
    std::unique_ptr<OverlayCache> m_overlays;
    std::unique_ptr<UltrabolicInputFilter> m_inputFilter;
    quint64 m_overlayRevision = 1;
    bool m_enabled = true;
    quint64 m_frames = 0;

    QSet<KWin::EffectWindow *> m_redirected;
    std::map<KWin::EffectWindow *, std::unique_ptr<ScaledWindowData>> m_scaledWindows;
    QHash<KWin::EffectWindow *, double> m_scaleOverrides;
    QHash<KWin::EffectWindow *, KWin::RectF> m_lastDrawn;
    QHash<KWin::LogicalOutput *, RowSet> m_lastRows;
    QHash<KWin::LogicalOutput *, KWin::Region> m_screenDamage;
    QSet<KWin::LogicalOutput *> m_gridDrawn;
    QSet<KWin::Window *> m_moveConnected;
    QSet<KWin::Window *> m_damageConnected;

    QPointer<KWin::SurfaceInterface> m_hoverSurface;
    QPointer<KWin::Window> m_grabWindow;
    QPointer<KWin::Window> m_decorationWindow;
    bool m_decorationKWinPolicy = false;
    QPointer<KWin::Window> m_titlebarClickWindow;
    QElapsedTimer m_titlebarClickClock;

    QPointer<KWin::Window> m_touchWindow;
    QSet<qint32> m_touchIds;

    QPointer<KWin::Window> m_pressWindow;
    QPointF m_pressPosition;
    QPointF m_pressHotspot;
    QPointF m_pressBboxOffset;
    QSizeF m_pressExtent;
    KWin::RectF m_pressInitialFrame;
    double m_pressScale = 1.0;

    QPointer<KWin::Window> m_moveWindow;
    QPointF m_moveStart;
    QPointF m_moveLast;
    QPointF m_moveTargetPos;
    KWin::RectF m_moveInitialFrame;
    bool m_moveTargetValid = false;
    QPointF m_moveHotspot;
    QPointF m_moveBboxOffset;
    QSizeF m_moveExtent;
    double m_moveScale = 1.0;
    int m_moveSide = 0; // -1 left stash, 0 focus, +1 right stash
    bool m_moveMoved = false;
    bool m_nativeMoveActive = false;

    QPointer<KWin::Window> m_resizeWindow;
    int m_resizeEdges = 0;
    QPointF m_resizePress;
    KWin::RectF m_resizeInitialDrawn;
    QSizeF m_resizeMinDrawn;
    KWin::RectF m_resizeTargetFrame;
    double m_resizeScale = 1.0;
    bool m_resizeMoved = false;
    bool m_resizeTargetValid = false;

    // Switch-to-widget state. The original is hidden only once the widget has
    // mapped; a failed launch therefore leaves the normal scaled window.
    std::vector<WidgetSlot> m_widgetSlots;
    std::unique_ptr<PendingWidget> m_pendingWidget;
    QSet<KWin::Window *> m_widgetSuppressed;
    QPointer<KWin::Window> m_widgetRestoreFocus;
    bool m_widgetsValid = false;
    bool m_lastWidgetEnabled = false;
    QVector<WidgetRule> m_lastWidgetRules;
    quint64 m_widgetGeneration = 0;

    QPointer<KWin::Window> m_widgetEdgeWindow;
    QElapsedTimer m_widgetEdgeClock;
    bool m_widgetEdgeAtRight = false;
};

} // namespace ultrabolic
