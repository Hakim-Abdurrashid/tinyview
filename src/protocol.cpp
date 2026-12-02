#include "protocol.h"

#include <QRegularExpression>
#include <QStringList>
#include <algorithm>
#include <cmath>

namespace tsa {

static QString lastLine(const QByteArray &reply) {
    const auto lines = QString::fromLatin1(reply).split('\n', Qt::SkipEmptyParts);
    return lines.isEmpty() ? QString() : lines.last().trimmed();
}

std::optional<Range> parseRange(const QByteArray &reply) {
    const auto fields = QString::fromLatin1(reply).simplified().split(' ');
    if (fields.size() != 3)
        return {};
    bool a, b, c;
    Range range{fields[0].toLongLong(&a), fields[1].toLongLong(&b), fields[2].toInt(&c)};
    if (!a || !b || !c || range.points < 2 || range.startHz < 0 || range.stopHz < range.startHz)
        return {};
    return range;
}

std::optional<double> parseQuantity(const QString &text) {
    static const QRegularExpression form(R"(^\s*(-?\d+(?:\.\d+)?)\s*([numkMG]?)(?:Hz|s|V)?\s*$)");
    const auto match = form.match(text);
    if (!match.hasMatch())
        return {};
    double scale = 1;
    const QString prefix = match.captured(2);
    if (prefix == "n") scale = 1e-9;
    else if (prefix == "u") scale = 1e-6;
    else if (prefix == "m") scale = 1e-3;
    else if (prefix == "k") scale = 1e3;
    else if (prefix == "M") scale = 1e6;
    else if (prefix == "G") scale = 1e9;
    return match.captured(1).toDouble() * scale;
}

// Asked without a value, the tinySA prints how to use the command and then the
// current setting on the last line.
std::optional<double> parseLastQuantity(const QByteArray &reply) {
    return parseQuantity(lastLine(reply));
}

std::optional<bool> parsePaused(const QByteArray &reply) {
    const QString line = lastLine(reply);
    if (line == "Paused")
        return true;
    if (line == "Resumed")
        return false;
    return {};
}

std::optional<QVector<double>> parseNumbers(const QByteArray &reply, int expected) {
    QVector<double> values;
    values.reserve(expected);
    for (const auto &line : reply.split('\n')) {
        QByteArray field = line.trimmed();
        if (field.isEmpty())
            continue;
        // The firmware writes a rounded-up leading digit of ten as the
        // character after '9', so exactly -100 arrives as "-:.000000e+01".
        field.replace(':', "10");
        bool ok;
        const double value = field.toDouble(&ok);
        if (!ok)
            return {};
        values.append(value);
    }
    if (values.size() != expected)
        return {};
    return values;
}

QString parseUnit(const QByteArray &reply) {
    static const QRegularExpression form(R"(^\s*\d+:\s+(\S+))");
    const auto match = form.match(QString::fromLatin1(reply));
    return match.hasMatch() ? match.captured(1) : QString();
}

QStringList parseVersion(const QByteArray &reply) {
    const auto lines = QString::fromLatin1(reply).split('\n', Qt::SkipEmptyParts);
    QStringList result{"", ""};
    if (!lines.isEmpty())
        result[0] = lines.first().trimmed();
    for (const auto &line : lines)
        if (line.startsWith("HW Version:"))
            result[1] = line.mid(11).trimmed();
    return result;
}

// The tinySA reports in whichever unit its own screen uses. These are its
// conversions, for a 50 ohm input.
double toDbm(double value, const QString &unit) {
    if (unit == "dBmV")
        return value - (30 + 20 * std::log10(std::sqrt(50.0)));
    if (unit == "dBuV")
        return value - (90 + 20 * std::log10(std::sqrt(50.0)));
    if (unit == "V")
        return value > 0 ? 20 * std::log10(value / std::sqrt(50.0)) + 30 : -174;
    if (unit == "Vpp")
        return value > 0 ? 20 * std::log10(value / 2.828 / std::sqrt(50.0)) + 30 : -174;
    if (unit == "W")
        return value > 0 ? 10 * std::log10(value * 1000) : -174;
    return value;
}

qint64 unitHz(const QString &unit) {
    const QString u = unit.trimmed().toLower();
    if (u.startsWith('g')) return 1'000'000'000;
    if (u.startsWith('m')) return 1'000'000;
    if (u.startsWith('k')) return 1'000;
    return 1;
}

static QRegularExpressionMatch matchFrequency(const QString &text) {
    static const QRegularExpression form(R"(^\s*(\d{1,12})(?:\.(\d{0,12}))?\s*([kKmMgG]?)([hH][zZ])?\s*$)");
    return form.match(text);
}

QString typedUnit(const QString &text, const QString &unit) {
    const auto match = matchFrequency(text);
    const QString letter = match.captured(3).toLower();
    if (letter == "g") return QStringLiteral("GHz");
    if (letter == "m") return QStringLiteral("MHz");
    if (letter == "k") return QStringLiteral("kHz");
    return match.captured(4).isEmpty() ? unit : QStringLiteral("Hz");
}

// Digits only, worked out in whole hertz, so 4.115 GHz is exactly
// 4,115,000,000 and never a rounded neighbor.
std::optional<qint64> parseFrequency(const QString &text, const QString &unit) {
    const auto match = matchFrequency(text);
    if (!match.hasMatch())
        return {};
    const qint64 scale = unitHz(typedUnit(text, unit));
    qint64 whole = match.captured(1).toLongLong();
    if (whole > 1'000'000'000'000 / scale)
        return {};
    qint64 hz = whole * scale;
    qint64 place = scale;
    for (const QChar digit : match.captured(2)) {
        if (place % 10) {
            if (digit != '0')
                return {}; // finer than one hertz
            continue;
        }
        place /= 10;
        hz += place * digit.digitValue();
    }
    return hz;
}

QString numberIn(qint64 hz, const QString &unit) {
    const qint64 scale = unitHz(unit);
    QString text = QString::number(hz / scale);
    QString rest = QString::number(hz % scale).rightJustified(int(std::lround(std::log10(double(scale)))), '0');
    while (rest.endsWith('0'))
        rest.chop(1);
    return rest.isEmpty() ? text : text + '.' + rest;
}

QString textIn(qint64 hz, const QString &unit) { return numberIn(hz, unit) + QChar(0x00a0) + unit; }

static QString trimmedNumber(double value, int decimals) {
    QString text = QString::number(value, 'f', decimals);
    if (text.contains('.')) {
        while (text.endsWith('0'))
            text.chop(1);
        if (text.endsWith('.'))
            text.chop(1);
    }
    return text == "-0" ? QStringLiteral("0") : text;
}

Parts frequencyParts(double hz, int decimals) {
    const double size = std::abs(hz);
    if (size >= 1e9) return {trimmedNumber(hz / 1e9, decimals), "GHz"};
    if (size >= 1e6) return {trimmedNumber(hz / 1e6, std::min(decimals, 6)), "MHz"};
    if (size >= 1e3) return {trimmedNumber(hz / 1e3, std::min(decimals, 3)), "kHz"};
    return {trimmedNumber(hz, 0), "Hz"};
}

QString frequencyText(double hz, int decimals) {
    const Parts parts = frequencyParts(hz, decimals);
    return parts.number + QChar(0x00a0) + parts.unit;
}

QString pointText(double hz, const Range &range) {
    const QString unit = frequencyParts(double(range.stopHz)).unit;
    const double scale = double(unitHz(unit)), spacing = range.spacingHz() / scale;
    const int finest = scale >= 1e9 ? 9 : scale >= 1e6 ? 6 : scale >= 1e3 ? 3 : 0;
    const int decimals = spacing > 0 ? std::clamp(int(std::ceil(-std::log10(spacing))) + 1, 0, finest) : finest;
    return QString::number(hz / scale, 'f', decimals) + QChar(0x00a0) + unit;
}

// A true minus sign is as wide as a digit, so columns of levels line up.
QString powerText(double dbm, int decimals) {
    QString text = QString::number(dbm, 'f', decimals);
    if (text.startsWith('-')) {
        text.remove(0, 1);
        if (text.toDouble() != 0)
            text.prepend(QChar(0x2212));
    }
    return text;
}

QString wattText(double dbm) {
    const double watts = std::pow(10, dbm / 10) / 1000;
    struct Step { double size; const char *unit; };
    static const Step steps[] = {{1, "W"}, {1e-3, "mW"}, {1e-6, "µW"}, {1e-9, "nW"},
                                 {1e-12, "pW"}, {1e-15, "fW"}, {1e-18, "aW"}};
    for (const auto &step : steps)
        if (watts >= step.size) {
            const double value = watts / step.size;
            return QString::number(value, 'f', value < 10 ? 1 : 0) + QChar(0x00a0) + QString::fromUtf8(step.unit);
        }
    return QString::number(watts, 'g', 2) + QChar(0x00a0) + "W";
}

QString durationText(double seconds) {
    const QChar space(0x00a0);
    if (seconds < 9.95) return QString::number(seconds, 'f', 1) + space + "s";
    if (seconds < 99.5) return QString::number(seconds, 'f', 0) + space + "s";
    if (seconds < 99.5 * 60) return QString::number(seconds / 60, 'f', seconds < 595 ? 1 : 0) + space + "min";
    if (seconds < 47.5 * 3600) return QString::number(seconds / 3600, 'f', seconds < 35800 ? 1 : 0) + space + "h";
    return QString::number(seconds / 86400, 'f', 0) + space + "days";
}

QString rbwCommand(double rbwHz) {
    if (rbwHz <= 0)
        return "rbw auto";
    return "rbw " + trimmedNumber(rbwHz / 1000, 1);
}

// Plain digits with a point and an ASCII minus, whatever the desktop's language,
// so every program reads the file the same way. The tinySA measures in steps of
// 1/32 dB, which five decimals hold exactly.
QByteArray csvText(const QVector<double> &hz, const QVector<double> &dbm) {
    QByteArray text = "frequency(Hz),power(dBm)\n";
    for (qsizetype i = 0; i < hz.size() && i < dbm.size(); ++i) {
        text += QByteArray::number(qint64(std::llround(hz[i]))) + ',';
        if (std::isfinite(dbm[i]))
            text += trimmedNumber(dbm[i], 5).toLatin1();
        text += '\n';
    }
    return text;
}

// Says what was measured and when, and sorts by time.
QString csvName(const Range &range, double rbwHz, const QDateTime &when) {
    const auto plain = [](double hz) {
        const Parts parts = frequencyParts(hz);
        return parts.number + parts.unit;
    };
    return when.toString("yyyy-MM-dd_HH-mm-ss") + '_' + plain(double(range.startHz)) + '-' + plain(double(range.stopHz))
         + "_rbw-" + plain(rbwHz) + ".csv";
}

qint64 stepCount(qint64 startHz, qint64 stopHz, qint64 spanHz) {
    return (stopHz - startHz + spanHz - 1) / spanHz;
}

Range stepRange(qint64 startHz, qint64 stopHz, qint64 spanHz, qint64 index, int points) {
    const qint64 from = startHz + index * spanHz;
    return {from, std::min(from + spanHz, stopHz), points};
}

// Each end in the unit it was given in, and with "_" for the decimal point, so
// the only point in the name is the one before its ending.
QString rangeName(const Range &range, const QString &startUnit, const QString &stopUnit) {
    QString name = numberIn(range.startHz, startUnit) + startUnit + '-' + numberIn(range.stopHz, stopUnit) + stopUnit;
    return name.replace('.', '_');
}

// The receiver chip has exactly these filters; any other request is rounded up
// to the next one.
const QVector<double> &rbwFilters() {
    static const QVector<double> filters{200, 1e3, 3e3, 10e3, 30e3, 100e3, 300e3, 600e3, 850e3};
    return filters;
}

double autoRbwHz(double spacingHz) {
    for (const double filter : rbwFilters())
        if (2 * spacingHz <= filter)
            return filter;
    return rbwFilters().last();
}

// When the filter is narrower than twice the point spacing, the firmware takes
// several readings across each point's share of the range and keeps the
// strongest, so nothing between two points is missed.
int readingsPerPoint(double spacingHz, double rbwHz) {
    if (rbwHz <= 0 || spacingHz <= 0)
        return 1;
    return std::max(1, int(std::ceil(2 * spacingHz / rbwHz - 1e-9)));
}

// Time for one reading through each filter, measured on a tinySA Ultra
// (hardware V0.4.5.1.1, firmware v1.4-140).
double readingSeconds(double rbwHz) {
    if (rbwHz <= 200) return 0.018;
    if (rbwHz <= 1e3) return 0.00413;
    if (rbwHz <= 3e3) return 0.00173;
    if (rbwHz <= 10e3) return 0.00103;
    if (rbwHz <= 30e3) return 0.000527;
    if (rbwHz <= 100e3) return 0.000427;
    return 0.000277;
}

// Above 800 MHz the tinySA reads every point twice to reject its own false
// signals, and settles more slowly; three times the bare reading time matches
// what it measured there.
double estimateSeconds(const Range &range, double rbwHz) {
    const double perReading = readingSeconds(rbwHz) * (range.stopHz > 800'000'000 ? 3 : 1);
    return std::max(0.1, readingsPerPoint(range.spacingHz(), rbwHz) * double(range.points) * perReading);
}

double median(QVector<double> values) {
    values.erase(std::remove_if(values.begin(), values.end(), [](double v) { return !std::isfinite(v); }), values.end());
    if (values.isEmpty())
        return std::nan("");
    const auto middle = values.begin() + values.size() / 2;
    std::nth_element(values.begin(), middle, values.end());
    const double upper = *middle;
    if (values.size() % 2)
        return upper;
    return (upper + *std::max_element(values.begin(), middle)) / 2;
}

QVector<double> niceTicks(double low, double high, int most) {
    QVector<double> ticks;
    if (!(high > low) || most < 1)
        return ticks;
    const double rough = (high - low) / most;
    const double base = std::pow(10, std::floor(std::log10(rough)));
    double step = 10 * base;
    for (const double factor : {1.0, 2.0, 5.0})
        if (rough <= factor * base * (1 + 1e-9)) {
            step = factor * base;
            break;
        }
    const double slack = step * 1e-6;
    for (double n = std::ceil((low - slack) / step); n * step <= high + slack; ++n)
        ticks.append(n == 0 ? 0 : n * step);
    return ticks;
}

int tickDecimals(const QVector<double> &ticks) {
    if (ticks.isEmpty())
        return 0;
    if (ticks.size() == 1) { // as many as it takes to write it
        int decimals = 0;
        for (double value = std::abs(ticks[0]); decimals < 9 && std::abs(value - std::round(value)) > 1e-6; value *= 10)
            ++decimals;
        return decimals;
    }
    const double step = ticks[1] - ticks[0];
    return std::clamp(int(std::ceil(-std::log10(step) - 1e-9)), 0, 9);
}

// The tinySA uses the USB ID of STMicroelectronics' virtual serial port,
// 0483:5740, which other gadgets such as the NanoVNA share. macOS passes on the
// tinySA's own name. Windows shows only "USB Serial Device", so there the first
// port with that ID is taken. macOS lists every port twice; the /dev/cu one is
// the one to open, since /dev/tty waits for a carrier that never comes.
QString pickPort(const QVector<Port> &ports) {
    QString first;
    for (const Port &port : ports) {
        if (port.vendorId != 0x0483 || port.productId != 0x5740 || port.location.startsWith("/dev/tty."))
            continue;
        const QString names = port.manufacturer + ' ' + port.description;
        if (names.contains("tinysa", Qt::CaseInsensitive))
            return port.location;
        if (first.isEmpty() && !names.contains("nanovna", Qt::CaseInsensitive))
            first = port.location;
    }
    return first;
}

}
