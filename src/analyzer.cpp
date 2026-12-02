#include "analyzer.h"

#include <QCoreApplication>
#include <QDateTime>
#include <QDeadlineTimer>
#include <QDir>
#include <QElapsedTimer>
#include <QMutexLocker>
#include <cmath>
#ifndef Q_OS_LINUX
#include <QSerialPortInfo>
#endif

// A new sweep first has to take up its settings. Asking for the status before
// it has done so stops it; 150 ms was enough on every try, so leave some room.
static const int kSettleMs = 220;
static const int kPollMs = 25;
static const int kAnswerMs = 3000;

Analyzer::Analyzer(std::function<QString()> finder, QObject *parent)
    : QThread(parent), m_finder(finder ? std::move(finder) : &Analyzer::findDevice) {
    qRegisterMetaType<Sweep>();
    qRegisterMetaType<Settings>();
    qRegisterMetaType<tsa::Range>("tsa::Range");
}

Analyzer::~Analyzer() { finish(); }

// By its USB name, so another serial device is never spoken to by mistake.
QString Analyzer::findDevice() {
    const QString chosen = qEnvironmentVariable("TINYVIEW_DEVICE");
    if (!chosen.isEmpty())
        return chosen;
#ifdef Q_OS_LINUX
    const QDir directory("/dev/serial/by-id");
    const auto names = directory.entryList({"usb-tinysa.org_*"}, QDir::Files | QDir::System, QDir::Name);
    return names.isEmpty() ? QString() : directory.filePath(names.first());
#else
    QVector<tsa::Port> ports;
    for (const QSerialPortInfo &info : QSerialPortInfo::availablePorts()) {
#ifdef Q_OS_WIN
        const QString location = info.portName(); // COM5
#else
        const QString location = info.systemLocation();
#endif
        ports.append(tsa::Port{location, info.hasVendorIdentifier() ? info.vendorIdentifier() : quint16(0),
                               info.hasProductIdentifier() ? info.productIdentifier() : quint16(0),
                               info.manufacturer(), info.description()});
    }
    return tsa::pickPort(ports);
#endif
}

void Analyzer::setRange(qint64 startHz, qint64 stopHz) {
    QMutexLocker lock(&m_mutex);
    m_wantRange = tsa::Range{startHz, stopHz, 0};
    m_wake.wakeAll();
}

void Analyzer::setRbw(double rbwHz) {
    QMutexLocker lock(&m_mutex);
    m_wantRbw = rbwHz;
    m_wake.wakeAll();
}

void Analyzer::configure(qint64 startHz, qint64 stopHz, double rbwHz) {
    QMutexLocker lock(&m_mutex);
    m_wantRange = tsa::Range{startHz, stopHz, 0};
    m_wantRbw = rbwHz;
    m_wake.wakeAll();
}

void Analyzer::setHold(bool hold) {
    QMutexLocker lock(&m_mutex);
    m_wantHold = hold;
    m_holdTouched = true;
    m_wake.wakeAll();
}

void Analyzer::finish() {
    {
        QMutexLocker lock(&m_mutex);
        m_stop = true;
        m_wake.wakeAll();
    }
    wait(8000);
}

bool Analyzer::stopping() const {
    QMutexLocker lock(&m_mutex);
    return m_stop;
}

bool Analyzer::waitForRequest(int ms, bool holdToo) {
    QMutexLocker lock(&m_mutex);
    const auto due = [&] { return m_stop || m_wantRange || m_wantRbw || (holdToo && m_holdTouched); };
    QDeadlineTimer deadline(ms);
    while (!due() && m_wake.wait(&m_mutex, deadline)) {}
    return due();
}

void Analyzer::report(State state, const QString &detail) {
    if (m_reported && state == m_state && detail == m_detail)
        return;
    m_state = state;
    m_detail = detail;
    m_reported = true;
    emit stateChanged(state, detail);
}

Analyzer::Outcome Analyzer::ask(const QByteArray &command, QByteArray *reply) {
    switch (m_link.command(command, reply, kAnswerMs)) {
    case Link::Ok: return Done;
    case Link::Timeout: return NoAnswer;
    case Link::Gone: break;
    }
    return Lost;
}

void Analyzer::run() {
    while (!stopping()) {
        const QString path = m_finder();
        if (path.isEmpty()) {
            report(Searching);
            waitForRequest(500);
            continue;
        }
        QString error;
        if (!m_link.open(path, &error)) {
            report(CannotOpen, error);
            waitForRequest(800);
            continue;
        }
        m_whole = false;
        m_owed = m_hold ? 1 : 0;
        m_settingsSent = false;
        m_reread = false;
        forgetTimes();
        m_hzRange = {};
        m_lastRaw.clear();
        m_interruptions = 0;
        m_batteryAt = -1;
        if (identify())
            measure();
        if (m_link.isOpen()) {
            // Leave the tinySA sweeping on its own, the way it was found.
            m_link.command("resume", nullptr, 1500);
            m_link.close();
        }
        if (!stopping())
            waitForRequest(300);
    }
}

bool Analyzer::identify() {
    while (!stopping()) {
        const auto synced = m_link.sync(1500);
        if (synced == Link::Gone)
            return false;
        QByteArray reply;
        if (synced == Link::Ok) {
            const Outcome outcome = ask("version", &reply);
            if (outcome == Lost)
                return false;
            const auto version = tsa::parseVersion(reply);
            if (outcome == Done && version[0].startsWith("tinySA")) {
                emit identified(version[0], version[1], m_finder());
                return true;
            }
        }
        report(Silent);
        waitForRequest(500);
    }
    return false;
}

void Analyzer::measure() {
    while (!stopping()) {
        Outcome outcome = applyRequests();
        if (outcome == Done) {
            if (m_hold && m_owed == 0) {
                // Holding still, but a change made on the tinySA's own screen
                // should still show up here.
                outcome = readSettings(true);
                if (outcome == Done) {
                    report(Paused);
                    waitForRequest(400);
                }
            } else {
                outcome = sweepOnce();
                if (outcome == Interrupted) {
                    emit sweepsInterrupted(++m_interruptions);
                    waitForRequest(100);
                } else if (outcome == Done) {
                    m_interruptions = 0;
                    if (m_owed > 0)
                        --m_owed;
                }
            }
        }
        if (outcome == Lost)
            return;
        if (outcome == NoAnswer)
            report(Silent);
    }
}

Analyzer::Outcome Analyzer::applyRequests() {
    std::optional<tsa::Range> range;
    std::optional<double> rbw;
    bool holdTouched;
    {
        QMutexLocker lock(&m_mutex);
        range.swap(m_wantRange);
        rbw.swap(m_wantRbw);
        holdTouched = m_holdTouched;
        m_holdTouched = false;
        m_hold = m_wantHold;
    }

    // Nothing may be lost when the tinySA is too busy to answer, so a request
    // that could not be carried out goes back, unless a newer one replaced it.
    const auto putBack = [&] {
        QMutexLocker lock(&m_mutex);
        if (range && !m_wantRange) m_wantRange = range;
        if (rbw && !m_wantRbw) m_wantRbw = rbw;
        if (holdTouched) m_holdTouched = true;
    };

    if (!m_settingsSent || holdTouched || range || rbw) {
        const Outcome outcome = ask("pause");
        if (outcome != Done) {
            putBack();
            return outcome;
        }
        // Holding means the tinySA and the window hold the same whole sweep, so
        // what is saved from either one is the same.
        if (holdTouched)
            m_owed = m_hold && !m_whole ? 1 : 0;
    }

    if (!m_settingsSent) {
        const Outcome outcome = readSettings(true);
        if (outcome != Done) {
            putBack();
            return outcome;
        }
    }

    QByteArray reply;
    if (range) {
        // The start must never reach the stop, not even between two commands.
        // That would be a single frequency, and the tinySA then drops the sweep
        // time that was set on it. So on the way up the stop goes first.
        const QByteArray start = QByteArray::number(range->startHz), stop = QByteArray::number(range->stopHz);
        Outcome outcome;
        if (range->startHz >= m_settings.range.stopHz) {
            outcome = ask("sweep stop " + stop);
            if (outcome == Done)
                outcome = ask("sweep start " + start);
        } else if (range->startHz > 0) {
            outcome = ask("sweep " + start + ' ' + stop);
        } else {
            outcome = ask("sweep start 0");
            if (outcome == Done)
                outcome = ask("sweep stop " + stop);
        }
        if (outcome == Done)
            outcome = ask("sweep", &reply);
        if (outcome != Done) {
            putBack();
            return outcome;
        }
        const tsa::Range asked = *range;
        range.reset();
        m_reread = true;
        if (const auto got = tsa::parseRange(reply))
            emit rangeAnswered(asked, *got);
        m_owed = 1;
    }
    if (rbw) {
        Outcome outcome = ask(tsa::rbwCommand(*rbw).toLatin1());
        if (outcome == Done)
            outcome = ask("rbw", &reply);
        if (outcome != Done) {
            putBack();
            return outcome;
        }
        const double asked = *rbw;
        rbw.reset();
        m_reread = true;
        emit rbwAnswered(asked, tsa::parseLastQuantity(reply).value_or(0));
        m_owed = 1;
    }
    return Done;
}

// Every question but "status" makes the tinySA redraw its screen before it
// answers, about 50 ms each. After a quick sweep that would cost more time than
// the sweep itself, so then the rest take turns, and only what decides what the
// numbers mean is asked for every time: the range and the unit.
//
// Only right after a whole sweep is the sweep time a measured one. At any other
// moment it may be a prediction, so then it is not asked for.
Analyzer::Outcome Analyzer::readSettings(bool all, bool afterSweep) {
    all = all || !m_settingsSent;
    Settings next = m_settings;
    QByteArray reply;
    Outcome outcome = ask("sweep", &reply);
    if (outcome != Done)
        return outcome;
    if (const auto range = tsa::parseRange(reply))
        next.range = *range;

    const int turn = m_turn++ % 3;
    if (all || m_strict || turn == 0) {
        if ((outcome = ask("rbw", &reply)) != Done)
            return outcome;
        if (const auto rbw = tsa::parseLastQuantity(reply))
            next.rbwHz = *rbw;
    }
    if (all || turn == 1) {
        if ((outcome = ask("attenuate", &reply)) != Done)
            return outcome;
        if (const auto attenuation = tsa::parseLastQuantity(reply))
            next.attenuationDb = *attenuation;
    }
    if ((outcome = ask("trace", &reply)) != Done)
        return outcome;
    next.unit = tsa::parseUnit(reply);
    if (next.range != m_settings.range || next.rbwHz != m_settings.rbwHz) {
        forgetTimes();
    } else if (afterSweep && (all || turn == 2)) {
        if ((outcome = ask("sweeptime", &reply)) != Done)
            return outcome;
        m_deviceSeconds = tsa::parseLastQuantity(reply).value_or(0);
    }

    const qint64 now = QDateTime::currentMSecsSinceEpoch();
    if (m_batteryAt < 0 || now - m_batteryAt > 30'000) {
        if ((outcome = ask("vbat", &reply)) != Done)
            return outcome;
        next.batteryMv = QString::fromLatin1(reply).simplified().section(' ', 0, 0).toInt();
        m_batteryAt = now;
    }

    const bool changed = !m_settingsSent || next.range != m_settings.range || next.rbwHz != m_settings.rbwHz
                      || next.attenuationDb != m_settings.attenuationDb || next.batteryMv != m_settings.batteryMv
                      || next.unit != m_settings.unit;
    m_settings = next;
    m_settingsSent = true;
    if (changed)
        emit settingsChanged(m_settings);
    return Done;
}

void Analyzer::forgetTimes() {
    m_lastSeconds = m_leastSeconds = m_deviceSeconds = m_predicted = 0;
}

// Asked in the middle of a sweep, the tinySA gives up the sweep and answers
// with the time it had predicted for it. (It is never right: on the real one it
// was between 9 % and 54 % off at every setting tried.) Left at 0 when the
// sweep was over too soon to ask.
Analyzer::Outcome Analyzer::predict() {
    m_predicted = 0;
    m_lastRaw.clear();
    m_whole = false;
    QByteArray reply;
    Outcome outcome = ask("resume 1");
    if (outcome != Done)
        return outcome;
    if (waitForRequest(kSettleMs, false))
        return Changed;
    if ((outcome = ask("status", &reply)) != Done)
        return outcome;
    if (tsa::parsePaused(reply).value_or(true))
        return Done;
    if ((outcome = ask("sweeptime", &reply)) == Done)
        m_predicted = tsa::parseLastQuantity(reply).value_or(0);
    return outcome;
}

Analyzer::Outcome Analyzer::sweepOnce() {
    Outcome outcome = Done;
    if (!m_settingsSent || m_reread) {
        if ((outcome = readSettings(true)) != Done)
            return outcome;
        m_reread = false;
    }
    const Settings settings = m_settings;
    QByteArray reply;
    if (m_hzRange != settings.range) {
        if ((outcome = ask("frequencies", &reply)) != Done)
            return outcome;
        const auto hz = tsa::parseNumbers(reply, settings.range.points);
        if (!hz)
            return Interrupted;
        m_hz = *hz;
        m_hzRange = settings.range;
    }
    if (m_lastRaw.size() != settings.range.points) {
        if ((outcome = ask("data 2", &reply)) != Done)
            return outcome;
        m_lastRaw = tsa::parseNumbers(reply, settings.range.points).value_or(QVector<double>());
    }

    const double expected = m_lastSeconds > 0 ? m_lastSeconds
                                              : tsa::estimateSeconds(settings.range, settings.rbwHz) + kSettleMs / 1000.0;
    // From here until the trace has been read, what the tinySA holds is not
    // known, whatever happens on the way.
    const QVector<double> before = m_lastRaw;
    m_lastRaw.clear();
    m_whole = false;
    if ((outcome = ask("resume 1")) != Done)
        return outcome;
    QElapsedTimer timer;
    timer.start();
    report(Sweeping);
    emit sweepStarted(expected);
    if (waitForRequest(kSettleMs, false))
        return Changed;

    while (true) {
        if ((outcome = ask("status", &reply)) != Done)
            return outcome;
        const auto paused = tsa::parsePaused(reply);
        if (paused && *paused)
            break;
        if (waitForRequest(kPollMs, false))
            return Changed;
    }
    const double elapsed = timer.elapsed() / 1000.0;

    if ((outcome = ask("data 2", &reply)) != Done)
        return outcome;
    const auto raw = tsa::parseNumbers(reply, settings.range.points);
    if (!raw)
        return Interrupted;

    m_lastRaw = *raw;

    // Touching the tinySA's screen also cuts a sweep short, and then its far
    // end still holds the sweep before. Noise hardly ever repeats itself, so
    // even a few points there that have not changed are suspicious. A steady
    // signal can do that too, though, and time tells the two apart: the tinySA
    // only replaces its predicted sweep time by the measured one at the end of
    // a whole sweep, and a whole sweep takes as long as the others did.
    const qsizetype count = raw->size();
    qsizetype stale = 0;
    while (before.size() == count && stale < count && (*raw)[count - 1 - stale] == before[count - 1 - stale])
        ++stale;
    bool sure = true;
    // With nothing to compare its time to, one or two points are let pass: a
    // chance repetition is likelier, and costs a whole sweep to rule out.
    if (stale >= (m_leastSeconds > 0 ? 1 : 3)) {
        if ((outcome = ask("sweeptime", &reply)) != Done)
            return outcome;
        const double reported = tsa::parseLastQuantity(reply).value_or(0);
        bool whole = false;
        if (m_leastSeconds > 0) {
            whole = elapsed >= m_leastSeconds * (1 - std::max(0.02, 0.03 / m_leastSeconds))
                 && (m_deviceSeconds <= 0 || std::abs(reported - m_deviceSeconds) <= 0.05 * m_deviceSeconds);
        } else {
            // Nothing to compare with yet. A whole sweep reports another time
            // than was predicted for it. The prediction has to be the same
            // before and after, or a setting that this program does not know of
            // was changed meanwhile, and then it proves nothing.
            const double before = m_predicted;
            if (before <= 0 || std::abs(reported - before) > 0.03 * before) {
                if ((outcome = predict()) != Done)
                    return outcome;
                if (before > 0 && std::abs(m_predicted - before) <= 0.005 * before) {
                    m_leastSeconds = elapsed;
                    m_deviceSeconds = reported;
                }
                if (m_predicted > 0)
                    return Interrupted; // the next one can be judged
            }
        }
        if (!whole) {
            // No one can interrupt it in the same way that often: the sweep is
            // simply like this now. It is shown, but marked as not certain, and
            // what was known about the times before does not hold any more.
            m_shortAlike = std::abs(elapsed - m_shortSeconds) < 0.1 * elapsed ? m_shortAlike + 1 : 0;
            m_shortSeconds = elapsed;
            if (m_shortAlike < 6)
                return Interrupted;
            sure = false;
        }
    }
    if (sure) {
        m_shortAlike = 0;
        m_shortSeconds = 0;
    }
    const QDateTime when = QDateTime::currentDateTime();

    // The settings may have been changed on the tinySA's own screen meanwhile.
    // Then this sweep is of neither one range nor the other.
    const bool first = m_leastSeconds <= 0 || m_deviceSeconds <= 0;
    if (sure)
        m_leastSeconds = m_leastSeconds > 0 ? std::min(m_leastSeconds, elapsed) : elapsed;
    else
        forgetTimes(); // nothing may be measured by a sweep that is not certain
    m_lastSeconds = elapsed;
    if ((outcome = readSettings(elapsed > 1.5 || first, sure)) != Done)
        return outcome;
    if (m_settings.range != settings.range || m_settings.rbwHz != settings.rbwHz || m_settings.unit != settings.unit)
        return Changed;

    Sweep sweep;
    sweep.hz = m_hz;
    sweep.range = settings.range;
    sweep.rbwHz = settings.rbwHz;
    sweep.attenuationDb = settings.attenuationDb;
    sweep.when = when;
    sweep.sure = sure;
    sweep.frozen = stale == raw->size();
    sweep.seconds = m_deviceSeconds > 0 ? m_deviceSeconds : elapsed;
    sweep.dbm.reserve(raw->size());
    for (const double value : *raw) {
        const double dbm = tsa::toDbm(value, settings.unit);
        sweep.dbm.append(dbm > -173.5 ? dbm : std::nan(""));
    }
    m_whole = true;
    emit sweepDone(sweep);
    return Done;
}
