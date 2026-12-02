#include "plot.h"

#include <QFontMetricsF>
#include <QPainter>
#include <QPainterPath>
#include <cmath>

#include "backend.h"

SpectrumPlot::SpectrumPlot(QQuickItem *parent) : QQuickPaintedItem(parent) {
    setAntialiasing(true);
    connect(this, &SpectrumPlot::looksChanged, this, [this] { update(); });
}

void SpectrumPlot::setSource(Backend *source) {
    if (source == m_source)
        return;
    if (m_source)
        disconnect(m_source, nullptr, this, nullptr);
    m_source = source;
    if (m_source) {
        const auto redraw = [this] {
            m_layout.reset();
            update();
        };
        connect(m_source, &Backend::sweepChanged, this, redraw);
        connect(m_source, &Backend::axisChanged, this, redraw);
        connect(m_source, &Backend::settingsChanged, this, redraw);
    }
    m_layout.reset();
    emit sourceChanged();
    update();
}

void SpectrumPlot::setPointer(const QPointF &pointer) {
    if (pointer == m_pointer)
        return;
    m_pointer = pointer;
    emit pointerChanged();
    update();
}

QFont SpectrumPlot::labelFont(bool strong) const {
    QFont font;
    font.setPixelSize(13);
    if (strong)
        font.setWeight(QFont::DemiBold);
    return font;
}

double SpectrumPlot::xOf(const Layout &l, double hz) {
    return l.plot.left() + (hz - l.startHz) / (l.stopHz - l.startHz) * l.plot.width();
}

double SpectrumPlot::yOf(const Layout &l, double dbm) {
    return l.plot.bottom() - (dbm - l.low) / (l.high - l.low) * l.plot.height();
}

void SpectrumPlot::geometryChange(const QRectF &now, const QRectF &before) {
    QQuickPaintedItem::geometryChange(now, before);
    m_layout.reset();
}

const SpectrumPlot::Layout &SpectrumPlot::layout() const {
    if (!m_layout)
        m_layout = makeLayout();
    return *m_layout;
}

SpectrumPlot::Layout SpectrumPlot::makeLayout() const {
    Layout l;
    l.plot = QRectF(58, 34, std::max(10.0, width() - 58 - 22), std::max(10.0, height() - 34 - 54));
    if (!m_source)
        return l;
    const QFontMetricsF metrics(labelFont()), strong(labelFont(true));
    const double line = metrics.height();

    // A sweep of another range is not drawn at all: on these axes it would be
    // in the wrong place. One measured with another RBW stays, faded.
    const Sweep &sweep = m_source->sweep();
    const tsa::Range range = m_source->range();
    l.startHz = range.startHz;
    l.stopHz = range.stopHz;
    l.low = m_source->axisBottom();
    l.high = m_source->axisTop();
    const bool xUsable = l.stopHz > l.startHz, yUsable = l.high > l.low;

    // Power axis.
    if (yUsable) {
        l.yTicks = tsa::niceTicks(l.low, l.high, std::max(2, int(l.plot.height() / 38)));
        const int decimals = tsa::tickDecimals(l.yTicks);
        for (const double tick : l.yTicks) {
            const double y = yOf(l, tick);
            l.labels.append({QRectF(0, y - line / 2, l.plot.left() - 10, line), tsa::powerText(tick, decimals), "yaxis",
                             Qt::AlignRight | Qt::AlignVCenter});
        }
    }
    const QString power = tr("Power"), dbm = QStringLiteral("(dBm)");
    const double powerWidth = strong.horizontalAdvance(power);
    l.labels.append({QRectF(10, 6, powerWidth, line), power, "yaxis", Qt::AlignLeft | Qt::AlignVCenter, true});
    l.labels.append({QRectF(10 + powerWidth + 5, 6, metrics.horizontalAdvance(dbm), line), dbm, "unit.dBm",
                     Qt::AlignLeft | Qt::AlignVCenter});

    // Frequency axis: the ends are always named, round values fill in between.
    const double rowA = l.plot.bottom() + 7, rowB = rowA + line + 5;
    if (xUsable) {
        const QString unit = tsa::frequencyParts(l.stopHz).unit;
        const double scale = double(tsa::unitHz(unit));
        int most = std::max(2, int(l.plot.width() / 84));
        QVector<double> ticks;
        double widest = 0;
        // Narrow spans at high frequencies need long labels, so fit the count
        // to the labels rather than the other way round.
        for (; most >= 1; --most) {
            ticks = tsa::niceTicks(l.startHz / scale, l.stopHz / scale, most);
            const int decimals = tsa::tickDecimals(ticks);
            widest = 0;
            for (const double tick : ticks)
                widest = std::max(widest, metrics.horizontalAdvance(QString::number(tick, 'f', decimals)));
            const double gap = ticks.size() > 1
                ? (ticks[1] - ticks[0]) * scale / (l.stopHz - l.startHz) * l.plot.width() : l.plot.width();
            if (gap >= widest + 14)
                break;
        }
        const int decimals = tsa::tickDecimals(ticks);
        for (const double tick : ticks) {
            const double hz = tick * scale;
            l.xTicks.append(hz);
            l.labels.append({QRectF(xOf(l, hz) - widest / 2 - 2, rowA, widest + 4, line),
                             QString::number(tick, 'f', decimals), "xaxis"});
        }
        const QString start = tr("Start %1").arg(tsa::frequencyText(l.startHz));
        const QString stop = tr("Stop %1").arg(tsa::frequencyText(l.stopHz));
        const QString name = tr("Frequency"), unitText = "(" + unit + ")";
        const double startWidth = metrics.horizontalAdvance(start), stopWidth = metrics.horizontalAdvance(stop);
        const double nameWidth = strong.horizontalAdvance(name), unitWidth = metrics.horizontalAdvance(unitText);
        const double middle = l.plot.center().x() - (nameWidth + 5 + unitWidth) / 2;
        l.labels.append({QRectF(l.plot.left(), rowB, startWidth, line), start, "start", Qt::AlignLeft | Qt::AlignVCenter});
        l.labels.append({QRectF(l.plot.right() - stopWidth, rowB, stopWidth, line), stop, "stop",
                         Qt::AlignRight | Qt::AlignVCenter});
        // On a very narrow window the two ends matter more than the title.
        if (middle > l.plot.left() + startWidth + 12
            && middle + nameWidth + 5 + unitWidth < l.plot.right() - stopWidth - 12) {
            l.labels.append({QRectF(middle, rowB, nameWidth, line), name, "xaxis", Qt::AlignLeft | Qt::AlignVCenter, true});
            l.labels.append({QRectF(middle + nameWidth + 5, rowB, unitWidth, line), unitText, "unit." + unit,
                             Qt::AlignLeft | Qt::AlignVCenter});
        }
    }

    l.hasTrace = m_source->hasSweep() && sweep.range == range && xUsable && yUsable;
    if (!l.hasTrace)
        return l;
    const bool fresh = !m_source->outdated();

    // Noise floor, named above the plot so the name never sits on the trace.
    const double floor = m_source->floorDbm();
    double labelRight = l.plot.right();
    if (std::isfinite(floor) && fresh) {
        const double y = yOf(l, floor);
        if (y >= l.plot.top() && y <= l.plot.bottom())
            l.floorY = y;
        const QString text = tr("Noise floor %1 dBm").arg(tsa::powerText(floor));
        const double w = metrics.horizontalAdvance(text);
        l.labels.append({QRectF(labelRight - w, 6, w, line), text, "floor", Qt::AlignRight | Qt::AlignVCenter});
        labelRight -= w + 26;
    }
    l.peak = fresh ? m_source->peakPoint() : -1;
    if (l.peak >= 0) {
        l.peakPlace = QPointF(xOf(l, sweep.hz[l.peak]), std::clamp(yOf(l, sweep.dbm[l.peak]), l.plot.top(), l.plot.bottom()));
        const QString text = tr("Peak %1 dBm at %2")
            .arg(tsa::powerText(sweep.dbm[l.peak]), tsa::pointText(sweep.hz[l.peak], sweep.range));
        const double w = metrics.horizontalAdvance(text);
        // Leave the name out when it would run into the axis title; the
        // reading below the plot still has it.
        if (labelRight - w > 10 + powerWidth + 70)
            l.labels.append({QRectF(labelRight - w, 6, w, line), text, "peak", Qt::AlignRight | Qt::AlignVCenter});
    }
    return l;
}

void SpectrumPlot::paint(QPainter *painter) {
    const Layout &l = layout();
    painter->setRenderHint(QPainter::Antialiasing, true);

    // Grid: solid hairlines, one step off the surface.
    painter->setPen(QPen(m_grid, 1));
    for (const double tick : l.yTicks) {
        const double y = std::round(yOf(l, tick)) + 0.5;
        painter->drawLine(QPointF(l.plot.left(), y), QPointF(l.plot.right(), y));
    }
    for (const double tick : l.xTicks) {
        const double x = std::round(xOf(l, tick)) + 0.5;
        painter->drawLine(QPointF(x, l.plot.top()), QPointF(x, l.plot.bottom()));
    }
    painter->setPen(QPen(m_muted, 1));
    painter->drawLine(QPointF(l.plot.left(), l.plot.top()), l.plot.bottomLeft());
    painter->drawLine(l.plot.bottomLeft(), l.plot.bottomRight());

    for (const Label &label : l.labels) {
        painter->setFont(labelFont(label.strong));
        painter->setPen(label.strong ? m_ink : m_muted);
        painter->drawText(label.rect.adjusted(-1, -1, 1, 1), label.flags, label.text);
    }

    if (l.hasTrace) {
        const Sweep &sweep = m_source->sweep();
        painter->save();
        painter->setOpacity(m_faded ? 0.35 : 1);
        painter->setClipRect(l.plot.adjusted(-1, -1, 1, 1));
        if (l.floorY >= 0) {
            painter->setPen(QPen(m_muted, 1));
            painter->drawLine(QPointF(l.plot.left(), l.floorY), QPointF(l.plot.right(), l.floorY));
        }
        // A point with no reading leaves a gap instead of a made-up value.
        QPainterPath path, wash;
        bool open = false;
        QPointF last;
        for (qsizetype i = 0; i <= sweep.dbm.size(); ++i) {
            const bool ok = i < sweep.dbm.size() && std::isfinite(sweep.dbm[i]);
            if (ok) {
                last = QPointF(xOf(l, sweep.hz[i]), yOf(l, sweep.dbm[i]));
                if (!open) {
                    path.moveTo(last);
                    wash.moveTo(last.x(), l.plot.bottom());
                    wash.lineTo(last);
                } else {
                    path.lineTo(last);
                    wash.lineTo(last);
                }
                open = true;
            } else if (open) {
                wash.lineTo(last.x(), l.plot.bottom());
                wash.closeSubpath();
                open = false;
            }
        }
        QColor fill = m_trace;
        fill.setAlphaF(0.10f);
        painter->fillPath(wash, fill);
        painter->setPen(QPen(m_trace, 2, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
        painter->setBrush(Qt::NoBrush);
        painter->drawPath(path);
        painter->restore();

        if (l.peak >= 0 && !m_faded) {
            // A downward triangle above the point, ringed in the surface color.
            const QPointF p = l.peakPlace - QPointF(0, 5);
            QPolygonF mark{p, p + QPointF(-6, -10), p + QPointF(6, -10)};
            painter->setPen(QPen(m_surface, 2));
            painter->setBrush(m_ink);
            painter->drawPolygon(mark);
        }

        const int point = pointAt(m_pointer);
        if (point >= 0 && !m_faded && std::isfinite(sweep.dbm[point])) {
            const QPointF p(xOf(l, sweep.hz[point]), std::clamp(yOf(l, sweep.dbm[point]), l.plot.top(), l.plot.bottom()));
            painter->setPen(QPen(m_muted, 1));
            painter->drawLine(QPointF(p.x(), l.plot.top()), QPointF(p.x(), l.plot.bottom()));
            painter->setPen(QPen(m_surface, 2));
            painter->setBrush(m_trace);
            painter->drawEllipse(p, 5, 5);
        }
    }
}

QRectF SpectrumPlot::plotRect() const { return layout().plot; }

QPointF SpectrumPlot::placeOf(int point) const {
    const Layout &l = layout();
    if (!l.hasTrace || point < 0 || point >= m_source->sweep().dbm.size())
        return {};
    return {xOf(l, m_source->sweep().hz[point]), yOf(l, m_source->sweep().dbm[point])};
}

int SpectrumPlot::pointAt(const QPointF &place) const {
    const Layout &l = layout();
    if (!l.hasTrace || !l.plot.adjusted(-6, 0, 6, 0).contains(place))
        return -1;
    const qsizetype count = m_source->sweep().dbm.size();
    const double share = (place.x() - l.plot.left()) / l.plot.width();
    return int(std::clamp<double>(std::round(share * double(count - 1)), 0, double(count - 1)));
}

QString SpectrumPlot::defAt(const QPointF &place) const {
    const Layout &l = layout();
    if (l.peak >= 0 && QRectF(l.peakPlace.x() - 12, l.peakPlace.y() - 22, 24, 26).contains(place))
        return "peak";
    // Names above and below the plot first: they are small and exact.
    for (const Label &label : l.labels)
        if (label.key != "xaxis" && label.key != "yaxis" && label.rect.adjusted(-4, -4, 4, 4).contains(place))
            return label.key;
    if (!l.plot.contains(place)) {
        if (place.x() < l.plot.left() && place.y() < l.plot.bottom() + 8)
            return "yaxis";
        if (place.y() > l.plot.bottom())
            return "xaxis";
        return "plot";
    }
    if (l.hasTrace) {
        // Compare with the stretch of trace under the pointer, not just one
        // point: between two points the line can be steep.
        const Sweep &sweep = m_source->sweep();
        const int point = pointAt(place);
        double top = 1e9, bottom = -1e9;
        for (int i = std::max(0, point - 1); i <= std::min(int(sweep.dbm.size()) - 1, point + 1); ++i)
            if (std::isfinite(sweep.dbm[i])) {
                top = std::min(top, yOf(l, sweep.dbm[i]));
                bottom = std::max(bottom, yOf(l, sweep.dbm[i]));
            }
        if (place.y() >= top - 8 && place.y() <= bottom + 8)
            return "trace";
        if (l.floorY >= 0 && std::abs(place.y() - l.floorY) <= 4)
            return "floor";
    }
    for (const double tick : l.yTicks)
        if (std::abs(yOf(l, tick) - place.y()) <= 3)
            return "grid.power";
    for (const double tick : l.xTicks)
        if (std::abs(xOf(l, tick) - place.x()) <= 3)
            return "grid.frequency";
    if (l.hasTrace) {
        const int point = pointAt(place);
        const double dbm = m_source->sweep().dbm[point];
        if (std::isfinite(dbm))
            return place.y() < yOf(l, dbm) ? "plot.above" : "plot.below";
    }
    return "plot";
}

QVariantMap SpectrumPlot::argAt(const QPointF &place) const {
    const Layout &l = layout();
    QVariantMap arg{{"point", pointAt(place)}};
    for (const double tick : l.yTicks)
        if (std::abs(yOf(l, tick) - place.y()) <= 3)
            arg["tickDbm"] = tick;
    for (const double tick : l.xTicks)
        if (std::abs(xOf(l, tick) - place.x()) <= 3)
            arg["tickHz"] = tick;
    return arg;
}
