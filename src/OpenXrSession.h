#pragma once

#include <QImage>
#include <QMutex>
#include <QObject>
#include <QSize>

#include <atomic>
#include <functional>
#include <memory>

class QOffscreenSurface;
class QThread;
class VrOverlay;

// An OpenXR session that mirrors Kaon's window into the headset.
//
// When the runtime advertises XR_EXTX_overlay (WiVRn and Monado do; SteamVR's
// OpenXR runtime does not), the session is created as an overlay: its
// composition layers are drawn on top of whatever else is running, so Kaon
// can sit beside a game. Otherwise this is an ordinary session and Kaon is
// the main headset app. Layers are submitted with xrEndFrame either way.
//
// The OpenXR loader is opened at runtime (libopenxr_loader.so.1). Kaon still
// starts when it is not installed; this session simply never comes up.
class OpenXrSession : public QObject
{
    Q_OBJECT

public:
    explicit OpenXrSession(VrOverlay *overlay);
    ~OpenXrSession() override;

    // True when the loader library can be dlopen'd. Does not contact a runtime.
    static bool loaderPresent();

    // False while the previous session's thread is still winding down; try
    // again later.
    bool start(quint64 generation);
    // Asks the session thread to finish and returns at once. The thread is
    // cleaned up when it signals that it is done.
    void stop();
    // stop(), then waits at most timeoutMs for the thread. Only for quitting.
    void stopAndWait(int timeoutMs);
    bool busy() const { return m_thread != nullptr; }
    // The runtime shows the panel right now. Grabs are wasted otherwise.
    bool rendering() const { return m_rendering; }

    // Latest window grab, top-down RGBA8888. Copied off for the session thread.
    void submitFrame(const QImage &image, QSize windowSize);

signals:
    void connected(bool overlaySession, quint64 generation);
    // runtimeMissing: the runtime is not running (as opposed to refusing).
    void failed(const QString &message, bool runtimeMissing, quint64 generation);
    // exitRequested: the runtime asked the session to end (closed from the
    // headset), rather than going away.
    void disconnected(quint64 generation, bool exitRequested);
    void renderingChanged(bool rendering, quint64 generation);

private:
    friend struct OpenXrLoop;

    void run();
    void setRendering(bool rendering);
    void queueMove(QPointF pos);
    void queueButton(QPointF pos, bool down);
    void queueScroll(QPointF pos, float dx, float dy);
    void deliverMove(QPointF pos);
    void deliverButton(QPointF pos, bool down);
    void deliverScroll(QPointF pos, float dx, float dy);

    VrOverlay *m_overlay = nullptr;
    QThread *m_thread = nullptr;
    std::unique_ptr<QOffscreenSurface> m_surface;

    std::atomic<bool> m_stop{false};
    std::atomic<bool> m_acceptInput{false};
    std::atomic<bool> m_rendering{false};
    QMutex m_exitMutex;
    std::function<void()> m_requestExit;
    quint64 m_generation = 0;
    // Captured on the UI thread; the session thread only reads them.
    void *m_waylandDisplay = nullptr;
    void *m_x11Display = nullptr;

    // Written on the UI thread, read on the session thread.
    class Frame;
    std::unique_ptr<Frame> m_frame;
};
