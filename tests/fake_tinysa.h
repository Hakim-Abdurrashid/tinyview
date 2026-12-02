#pragma once

#include <QByteArray>
#include <QElapsedTimer>
#include <QMutex>
#include <QStringList>
#include <QTemporaryDir>
#include <QThread>
#include <QVector>
#include <atomic>

// An imitation tinySA on a pseudo-terminal, with the habits of the real one
// that matter here: it repeats what it is sent, most commands stop the sweep in
// progress, and asking for the status too soon after "resume 1" stops it too.
class FakeTinySA : public QThread {
public:
    explicit FakeTinySA(QObject *parent = nullptr);
    ~FakeTinySA() override;

    QString path() const { return m_path; }
    void unplug();
    // A USB line forgets that it was reserved when the last program lets go of
    // it. This one is never let go of, so it has to be told.
    void forgetReservation();

    // Knobs, set from the test.
    std::atomic<int> sweepMs{260};
    std::atomic<bool> silent{false};      // holds every answer back
    std::atomic<int> touches{0};          // this many coming sweeps are cut short by a touch
    std::atomic<double> touchAt{0.4};     // at this share of the sweep, plus the settling time
    std::atomic<bool> frozen{false};      // sweeps, but its trace stays as it is
    std::atomic<int> steadyTail{0};       // so many points at the end sit on a signal that never varies
    std::atomic<qint64> limitHz{0};       // refuses to go above this
    std::atomic<double> carrierHz{100e6}; // where its one signal is
    std::atomic<double> carrierDbm{-40};
    std::atomic<bool> swapAtResume{false}; // its range is changed just before the next sweep starts
    std::atomic<double> swapRbwAtResume{0};   // the same for its RBW
    std::atomic<bool> swapUnitAtResume{false}; // and for its unit, between dBm and dBuV
    std::atomic<bool> markRbw{false};     // the second point says which RBW the sweep was measured with
    static double markOf(double rbwHz);
    std::atomic<bool> markRange{false};   // and the third one which range
    static double markOfRange(qint64 startHz, qint64 stopHz);
    // Its range was a single frequency for a moment, which makes the real one
    // drop the sweep time that was set on it.
    std::atomic<int> collapses{0};
    std::atomic<bool> garbage{false};     // answers "data 2" with nonsense
    std::atomic<int> batteryMv{4200};
    std::atomic<int> spoiled{0};          // sweeps the app stopped by reading something
    std::atomic<int> earlyStatus{0};      // sweeps the app spoiled by asking too soon

    QVector<double> held() const { QMutexLocker lock(&m_mutex); return m_trace; }
    QStringList commands() const;
    QByteArray unit() const;
    void setUnit(const QByteArray &unit);
    void touchRange(qint64 start, qint64 stop); // changed on its own screen
    void touchRbw(double hz);
    void touch(); // of no consequence, but it ends the sweep
    bool freeRunning() const { return m_enabled; }

protected:
    void run() override;

private:
    QByteArray answer(const QByteArray &line);
    void finishSweepIfDue();
    void abortSweep();
    void newSweep(double share);
    double actualRbw() const;
    void setStart(qint64 hz);
    void setStop(qint64 hz);

    int m_master = -1, m_slave = -1;
    QString m_path;
#ifdef __APPLE__
    QTemporaryDir m_dir; // where its device name is, see the constructor
#endif
    std::atomic<bool> m_stop{false};
    std::atomic<bool> m_enabled{true};
    mutable QMutex m_mutex;
    QStringList m_commands;
    QByteArray m_unit = "dBm";
    qint64 m_start = 88000000, m_stopHz = 108000000;
    int m_points = 450;
    double m_rbw = 100e3; // 0 means auto
    QVector<double> m_trace;
    bool m_once = false;
    bool m_measured = true; // the last sweep was whole, so its time is known
    QElapsedTimer m_sweep;
    unsigned m_seed = 1;
};
