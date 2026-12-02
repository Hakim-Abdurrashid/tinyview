#pragma once

#include <QMutex>
#include <QString>
#include <QThread>
#include <QVector>
#include <QWaitCondition>
#include <atomic>
#include <functional>
#include <optional>

#include "link.h"
#include "protocol.h"

// One finished sweep, with the settings it was measured under.
struct Sweep {
    QVector<double> hz;
    QVector<double> dbm; // NaN where the tinySA had nothing to report
    tsa::Range range;
    double rbwHz = 0;
    double seconds = 0;
    double attenuationDb = 0;
    QDateTime when; // the moment it was finished
    bool sure = true; // false if it may not be whole; shown, but never saved by itself
    bool frozen = false; // not one point changed since the sweep before
};
Q_DECLARE_METATYPE(Sweep)

// Settings as the tinySA reports them, sent whenever one of them changes.
struct Settings {
    tsa::Range range;
    double rbwHz = 0;
    double attenuationDb = 0;
    int batteryMv = 0;
    QString unit;
};
Q_DECLARE_METATYPE(Settings)

// Runs the tinySA from its own thread, so the window never waits for it.
//
// The tinySA abandons a sweep half way when most commands arrive, including
// the one that reads the trace. So it is kept paused, asked for one sweep at a
// time, and only read once that sweep has finished; "status" is the one
// question it answers without stopping.
class Analyzer : public QThread {
    Q_OBJECT

public:
    enum State { Searching, CannotOpen, Silent, Sweeping, Paused };
    Q_ENUM(State)

    // The finder says where the tinySA is; tests point it at an imitation.
    explicit Analyzer(std::function<QString()> finder = {}, QObject *parent = nullptr);
    ~Analyzer() override;

    static QString findDevice();

    void setRange(qint64 startHz, qint64 stopHz);
    void setRbw(double rbwHz); // 0 means auto
    void configure(qint64 startHz, qint64 stopHz, double rbwHz); // both at once
    void setHold(bool hold);
    // While every sweep becomes a file, none may be of an RBW that was changed on
    // the tinySA a moment ago.
    void setStrict(bool strict) { m_strict = strict; }
    void finish();

signals:
    void stateChanged(int state, const QString &detail);
    void identified(const QString &firmware, const QString &hardware, const QString &path);
    void settingsChanged(const Settings &settings);
    void sweepStarted(double expectedSeconds);
    void sweepDone(const Sweep &sweep);
    void sweepsInterrupted(int inARow);
    void rangeAnswered(const tsa::Range &asked, const tsa::Range &got);
    void rbwAnswered(double askedHz, double gotHz);

protected:
    void run() override;

private:
    enum Outcome { Done, Interrupted, Changed, NoAnswer, Lost };

    bool identify();
    void measure();
    Outcome applyRequests();
    Outcome sweepOnce();
    Outcome readSettings(bool all, bool afterSweep = false);
    Outcome predict();
    void forgetTimes();
    Outcome ask(const QByteArray &command, QByteArray *reply = nullptr);
    void report(State state, const QString &detail = {});
    // True when there is something to do. A hold can wait for the sweep to end.
    bool waitForRequest(int ms, bool holdToo = true);
    bool stopping() const;

    std::function<QString()> m_finder;
    Link m_link;

    mutable QMutex m_mutex;
    QWaitCondition m_wake;
    bool m_stop = false;
    std::optional<tsa::Range> m_wantRange;
    std::optional<double> m_wantRbw;
    bool m_wantHold = false;
    bool m_holdTouched = false;
    std::atomic<bool> m_strict{false};

    // Only touched by the measuring thread.
    bool m_hold = false;
    bool m_whole = false; // the tinySA holds exactly the sweep that was last shown
    int m_owed = 0; // sweeps still due while holding, after a setting changed
    Settings m_settings;
    bool m_settingsSent = false;
    bool m_reread = false; // an order was carried out since the settings were read
    QVector<double> m_hz;
    tsa::Range m_hzRange;
    QVector<double> m_lastRaw; // what the tinySA held after the last look at it
    double m_lastSeconds = 0; // wall time of the last sweep under these settings
    double m_leastSeconds = 0; // and of the quickest
    double m_deviceSeconds = 0; // the sweep time the tinySA itself reports
    double m_predicted = 0; // and what it predicts, if that had to be asked for
    int m_turn = 0; // which setting is looked at next
    int m_interruptions = 0;
    double m_shortSeconds = 0; // how long the last cut-short sweep ran
    int m_shortAlike = 0;
    qint64 m_batteryAt = -1;
    State m_state = Searching;
    QString m_detail;
    bool m_reported = false;
};
