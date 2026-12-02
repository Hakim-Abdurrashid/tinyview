#pragma once

#include <QColor>
#include <QQuickPaintedItem>
#include <QVariantMap>
#include <QVector>
#include <optional>

#include "backend.h"

// Draws the sweep and knows what is at every place in it. Painting and hover
// share one layout, so what a definition is shown for is what is drawn there.
class SpectrumPlot : public QQuickPaintedItem {
    Q_OBJECT
    Q_PROPERTY(Backend *source READ source WRITE setSource NOTIFY sourceChanged)
    Q_PROPERTY(QColor trace MEMBER m_trace NOTIFY looksChanged)
    Q_PROPERTY(QColor ink MEMBER m_ink NOTIFY looksChanged)
    Q_PROPERTY(QColor muted MEMBER m_muted NOTIFY looksChanged)
    Q_PROPERTY(QColor grid MEMBER m_grid NOTIFY looksChanged)
    Q_PROPERTY(QColor surface MEMBER m_surface NOTIFY looksChanged)
    Q_PROPERTY(bool faded MEMBER m_faded NOTIFY looksChanged)
    Q_PROPERTY(QPointF pointer READ pointer WRITE setPointer NOTIFY pointerChanged)

public:
    explicit SpectrumPlot(QQuickItem *parent = nullptr);

    Backend *source() const { return m_source; }
    void setSource(Backend *source);
    QPointF pointer() const { return m_pointer; }
    void setPointer(const QPointF &pointer);

    void paint(QPainter *painter) override;

    // What is drawn at a place, as the key of its definition.
    Q_INVOKABLE QString defAt(const QPointF &place) const;
    // Which point, level, and grid line that is.
    QVariantMap argAt(const QPointF &place) const;
    // The measured point nearest to a place, or -1 outside the plot.
    Q_INVOKABLE int pointAt(const QPointF &place) const;
    Q_INVOKABLE QRectF plotRect() const;
    Q_INVOKABLE QPointF placeOf(int point) const;

protected:
    void geometryChange(const QRectF &now, const QRectF &before) override;

signals:
    void sourceChanged();
    void looksChanged();
    void pointerChanged();

private:
    struct Label {
        QRectF rect;
        QString text;
        QString key;
        int flags = Qt::AlignCenter;
        bool strong = false;
    };
    struct Layout {
        QRectF plot;
        QVector<double> xTicks, yTicks;
        QVector<Label> labels;
        double startHz = 0, stopHz = 0, low = -100, high = -50;
        bool hasTrace = false;
        int peak = -1;
        QPointF peakPlace;
        double floorY = -1;
    };
    const Layout &layout() const;
    Layout makeLayout() const;
    QFont labelFont(bool strong = false) const;
    static double xOf(const Layout &l, double hz);
    static double yOf(const Layout &l, double dbm);

    Backend *m_source = nullptr;
    QColor m_trace = "#ff9f0a", m_ink = "#f5f5f7", m_muted = "#a1a1a6", m_grid = "#2c2c2e", m_surface = "#141416";
    bool m_faded = false;
    QPointF m_pointer{-1, -1};
    mutable std::optional<Layout> m_layout; // until something it depends on changes
};
