#pragma once

#include <QElapsedTimer>
#include <QObject>
#include <QPointF>
#include <QPointer>
#include <QQuickItem>
#include <QQuickWindow>
#include <QRectF>
#include <QTimer>
#include <QVariant>

class Backend;

// Finds what is under the pointer and looks up its definition.
//
// Any item can carry a "def" property naming its entry in definitions.json,
// and a "defArg" to say which one of several it is. The topmost item that has
// one wins, so a label without its own entry falls back to the panel it is on.
class Guide : public QObject {
    Q_OBJECT
    Q_PROPERTY(bool enabled READ enabled WRITE setEnabled NOTIFY enabledChanged)
    Q_PROPERTY(bool shown READ shown NOTIFY changed)
    Q_PROPERTY(QString key READ key NOTIFY changed)
    Q_PROPERTY(QString term READ term NOTIFY changed)
    Q_PROPERTY(QString text READ text NOTIFY changed)
    Q_PROPERTY(QString now READ now NOTIFY changed)
    Q_PROPERTY(QRectF anchor READ anchor NOTIFY changed)
    Q_PROPERTY(QPointF pointer READ pointer NOTIFY changed)
    Q_PROPERTY(bool atPointer READ atPointer NOTIFY changed)
    Q_PROPERTY(bool beside READ beside NOTIFY changed)

public:
    struct Hit {
        QPointer<QQuickItem> item;
        QString key;
        QVariant arg;
    };

    explicit Guide(Backend *backend, QObject *parent = nullptr);
    void attach(QQuickWindow *window);

    bool enabled() const { return m_enabled; }
    void setEnabled(bool enabled);
    bool shown() const { return m_shown; }
    QString key() const { return m_hit.key; }
    QString term() const { return m_term; }
    QString text() const { return m_text; }
    QString now() const { return m_now; }
    QRectF anchor() const { return m_anchor; }
    QPointF pointer() const { return m_pointer; }
    bool atPointer() const { return m_atPointer; }
    bool beside() const { return m_beside; }

    Hit hitAt(const QPointF &scene) const;

signals:
    void enabledChanged();
    void changed();

protected:
    bool eventFilter(QObject *watched, QEvent *event) override;

private:
    Hit search(QQuickItem *item, const QPointF &scene) const;
    void moved(const QPointF &scene);
    void hide();
    void refresh();

    Backend *m_backend;
    QPointer<QQuickWindow> m_window;
    bool m_enabled = true;
    bool m_shown = false;
    Hit m_hit;
    QString m_term, m_text, m_now;
    QRectF m_anchor;
    QPointF m_pointer;
    bool m_atPointer = false, m_beside = false;
    QTimer m_delay;
};
