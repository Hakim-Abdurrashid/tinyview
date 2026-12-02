#pragma once

#include <QByteArray>
#include <QDateTime>
#include <QString>
#include <QVector>
#include <optional>

// What the tinySA says and what it means, with no input or output of its own,
// so every rule here can be tested without the instrument.
namespace tsa {

struct Range {
    qint64 startHz = 0;
    qint64 stopHz = 0;
    int points = 0;

    bool operator==(const Range &o) const { return startHz == o.startHz && stopHz == o.stopHz && points == o.points; }
    bool operator!=(const Range &o) const { return !(*this == o); }
    double spacingHz() const { return points > 1 ? double(stopHz - startHz) / (points - 1) : 0; }
};

// The range printed on the case, and the narrowest span the firmware still
// treats as a sweep rather than as a single frequency.
constexpr qint64 kPrintedMinHz = 100'000;
constexpr qint64 kPrintedMaxHz = 5'300'000'000;
constexpr qint64 kMinSpanHz = 1'000;

// Replies.
std::optional<Range> parseRange(const QByteArray &reply);
std::optional<double> parseQuantity(const QString &text); // "600kHz", " 711ms", "4.15ks"
std::optional<double> parseLastQuantity(const QByteArray &reply);
std::optional<bool> parsePaused(const QByteArray &reply);
std::optional<QVector<double>> parseNumbers(const QByteArray &reply, int expected);
QString parseUnit(const QByteArray &reply); // the unit in a "trace" reply
QStringList parseVersion(const QByteArray &reply); // firmware, hardware
double toDbm(double value, const QString &unit);

// What people type and read.
struct Parts {
    QString number;
    QString unit;
};
qint64 unitHz(const QString &unit);
// The unit a typed frequency is in: a letter typed after the number wins over
// the unit chosen beside it.
QString typedUnit(const QString &text, const QString &unit);
std::optional<qint64> parseFrequency(const QString &text, const QString &unit);
// The same the other way round, exact to the hertz: 750000000 in GHz is "0.75".
QString numberIn(qint64 hz, const QString &unit);
QString textIn(qint64 hz, const QString &unit);
Parts frequencyParts(double hz, int decimals = 9);
QString frequencyText(double hz, int decimals = 9);
// A measured point: in the unit of the range's end, and no finer than the
// points are apart, so a column of them lines up and claims nothing extra.
QString pointText(double hz, const Range &range);
QString powerText(double dbm, int decimals = 1);
QString wattText(double dbm);
QString durationText(double seconds);
QString rbwCommand(double rbwHz); // 0 means auto

// Saving. One line per measured point, from the start of the range to its stop:
// the frequency in Hz, then the power in dBm. A point without a reading keeps
// its line, with nothing after the comma.
QByteArray csvText(const QVector<double> &hz, const QVector<double> &dbm);
QString csvName(const Range &range, double rbwHz, const QDateTime &when);

// Stepping through a range. Every step is a span wide and begins where the one
// before it ended, from the start up. The last one ends at the stop, so it is
// narrower when the span does not fit a whole number of times.
qint64 stepCount(qint64 startHz, qint64 stopHz, qint64 spanHz);
Range stepRange(qint64 startHz, qint64 stopHz, qint64 spanHz, qint64 index, int points = 0);
// What the files of a range are called: "0_5GHz-0_75GHz".
QString rangeName(const Range &range, const QString &startUnit, const QString &stopUnit);

// Measuring.
const QVector<double> &rbwFilters();
double autoRbwHz(double spacingHz);
int readingsPerPoint(double spacingHz, double rbwHz);
double readingSeconds(double rbwHz);
double estimateSeconds(const Range &range, double rbwHz);
double median(QVector<double> values);

// Axes.
QVector<double> niceTicks(double low, double high, int most);
int tickDecimals(const QVector<double> &ticks);

// Finding the tinySA on Windows and macOS, among the serial ports the system
// lists. (Linux names it in /dev/serial/by-id.)
struct Port {
    QString location; // what to open: "COM5", "/dev/cu.usbmodem4001"
    quint16 vendorId = 0;
    quint16 productId = 0;
    QString manufacturer;
    QString description;
};
QString pickPort(const QVector<Port> &ports);

}
