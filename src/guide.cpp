#include "guide.h"

#include <QMouseEvent>
#include <algorithm>

#include "backend.h"
#include "plot.h"

// Long enough not to flash while the pointer crosses the window, short enough
// to feel like an answer.
static const int kDelayMs = 220;

Guide::Guide(Backend *backend, QObject *parent) : QObject(parent), m_backend(backend) {
    m_delay.setSingleShot(true);
    m_delay.setInterval(kDelayMs);
    connect(&m_delay, &QTimer::timeout, this, [this] {
        if (!m_enabled || m_hit.key.isEmpty())
            return;
        m_shown = true;
        refresh();
    });
    // What is under a pointer that rests can change too: a notice appears, a
    // sweep replaces another.
    const auto live = [this] {
        if (m_shown)
            moved(m_pointer);
    };
    connect(backend, &Backend::sweepChanged, this, live);
    connect(backend, &Backend::settingsChanged, this, live);
    connect(backend, &Backend::stateChanged, this, live);
    connect(backend, &Backend::progressChanged, this, live);
    connect(backend, &Backend::axisChanged, this, live);
}

void Guide::attach(QQuickWindow *window) {
    m_window = window;
    window->installEventFilter(this);
}

void Guide::setEnabled(bool enabled) {
    if (enabled == m_enabled)
        return;
    m_enabled = enabled;
    if (!enabled) {
        hide();
    } else if (!m_hit.key.isEmpty()) {
        m_delay.start();
    }
    emit enabledChanged();
}

Guide::Hit Guide::search(QQuickItem *item, const QPointF &scene) const {
    if (!item->isVisible() || item->opacity() <= 0 || item->property("guideIgnore").toBool())
        return {};
    const QPointF local = item->mapFromScene(scene);
    if (item->clip() && !QRectF(0, 0, item->width(), item->height()).contains(local))
        return {};

    auto children = item->childItems();
    std::stable_sort(children.begin(), children.end(), [](QQuickItem *a, QQuickItem *b) { return a->z() < b->z(); });
    for (auto it = children.rbegin(); it != children.rend(); ++it) {
        const Hit hit = search(*it, scene);
        if (hit.item)
            return hit;
    }
    if (!QRectF(0, 0, item->width(), item->height()).contains(local))
        return {};
    if (auto *plot = qobject_cast<SpectrumPlot *>(item))
        return {item, plot->defAt(local), plot->argAt(local)};
    const QString key = item->property("def").toString();
    if (key.isEmpty())
        return {};
    return {item, key, item->property("defArg")};
}

Guide::Hit Guide::hitAt(const QPointF &scene) const {
    return m_window ? search(m_window->contentItem(), scene) : Hit{};
}

void Guide::moved(const QPointF &scene) {
    m_pointer = scene;
    const Hit hit = hitAt(scene);
    const bool sameThing = hit.item == m_hit.item && hit.key == m_hit.key;
    m_hit = hit;
    if (hit.key.isEmpty() || !m_enabled) {
        hide();
        return;
    }
    if (m_shown)
        refresh();
    else if (!sameThing || !m_delay.isActive())
        m_delay.start();
}

void Guide::hide() {
    m_delay.stop();
    if (!m_shown)
        return;
    m_shown = false;
    emit changed();
}

void Guide::refresh() {
    if (!m_hit.item) {
        hide();
        return;
    }
    const QVariantMap entry = m_backend->describe(m_hit.key, m_hit.arg);
    m_term = entry.value("term").toString();
    m_text = entry.value("text").toString();
    m_now = entry.value("now").toString();
    m_anchor = m_hit.item->mapRectToScene(QRectF(0, 0, m_hit.item->width(), m_hit.item->height()));
    // Beside something large the card would be far from the pointer, so there
    // it keeps to the pointer instead.
    m_atPointer = m_anchor.width() > 420 || m_anchor.height() > 90;
    m_beside = m_hit.item->property("guideBeside").toBool();
    emit changed();
}

bool Guide::eventFilter(QObject *watched, QEvent *event) {
    if (watched == m_window) {
        switch (event->type()) {
        case QEvent::MouseMove:
            moved(static_cast<QMouseEvent *>(event)->scenePosition());
            break;
        // Get out of the way of whatever is being clicked, typed, or scrolled.
        case QEvent::MouseButtonPress:
        case QEvent::Wheel:
        case QEvent::KeyPress:
        case QEvent::ShortcutOverride: // a key that is a shortcut arrives only as this
            hide();
            break;
        case QEvent::Leave:
            m_hit = {};
            hide();
            break;
        default:
            break;
        }
    }
    return false;
}
