#include "fake_tinysa.h"

#include <QFile>
#include <QMutexLocker>
#include <cmath>
#include <cstdlib>
#include <fcntl.h>
#include <poll.h>
#include <sys/select.h>
#ifdef __APPLE__
#include <util.h>
#else
#include <pty.h>
#endif
#include <sys/ioctl.h>
#include <termios.h>
#include <unistd.h>

#include "protocol.h"

FakeTinySA::FakeTinySA(QObject *parent) : QThread(parent) {
    char name[128];
    termios raw{};
    ::cfmakeraw(&raw);
    if (::openpty(&m_master, &m_slave, name, &raw, nullptr) == 0)
        m_path = QString::fromLocal8Bit(name);
#ifdef __APPLE__
    // A tinySA's port vanishes from /dev when its cable is pulled, and that is
    // how Tinyview notices on a Mac. A pseudo-terminal stays, and macOS says
    // nothing when its other end closes, so the imitation is reached through
    // a link that unplugging removes.
    if (!m_path.isEmpty() && QFile::link(m_path, m_dir.filePath("tinysa")))
        m_path = m_dir.filePath("tinysa");
#endif
    ::fcntl(m_master, F_SETFL, O_NONBLOCK);
    m_trace.fill(-100, m_points);
    newSweep(1);
    start();
}

FakeTinySA::~FakeTinySA() {
    m_stop = true;
    wait();
    if (m_master >= 0) ::close(m_master);
    if (m_slave >= 0) ::close(m_slave);
}

void FakeTinySA::unplug() {
    m_stop = true;
    wait();
    ::close(m_master);
    ::close(m_slave);
    m_master = m_slave = -1;
#ifdef __APPLE__
    QFile::remove(m_path);
#endif
}

void FakeTinySA::forgetReservation() { ::ioctl(m_slave, TIOCNXCL); }

QStringList FakeTinySA::commands() const {
    QMutexLocker lock(&m_mutex);
    return m_commands;
}

QByteArray FakeTinySA::unit() const {
    QMutexLocker lock(&m_mutex);
    return m_unit;
}

void FakeTinySA::setUnit(const QByteArray &unit) {
    QMutexLocker lock(&m_mutex);
    m_unit = unit;
}

void FakeTinySA::touchRange(qint64 start, qint64 stop) {
    QMutexLocker lock(&m_mutex);
    m_start = start;
    m_stopHz = stop;
    abortSweep();
}

void FakeTinySA::touchRbw(double hz) {
    QMutexLocker lock(&m_mutex);
    m_rbw = hz;
    abortSweep();
}

void FakeTinySA::touch() {
    QMutexLocker lock(&m_mutex);
    abortSweep();
}

double FakeTinySA::actualRbw() const {
    return m_rbw > 0 ? m_rbw : tsa::autoRbwHz(double(m_stopHz - m_start) / (m_points - 1));
}

// A level far below the noise, different for every RBW.
double FakeTinySA::markOf(double rbwHz) { return -130 - std::log10(rbwHz); }

double FakeTinySA::markOfRange(qint64 startHz, qint64 stopHz) { return -130 - startHz / 1e9 - (stopHz - startHz) / 1e10; }

// As the firmware does it: one end pushes the other along.
void FakeTinySA::setStart(qint64 hz) {
    m_start = limitHz > 0 ? std::min<qint64>(hz, limitHz) : hz;
    m_stopHz = std::max(m_stopHz, m_start);
    collapses += m_start == m_stopHz;
}

void FakeTinySA::setStop(qint64 hz) {
    m_stopHz = limitHz > 0 ? std::min<qint64>(hz, limitHz) : hz;
    m_start = std::min(m_start, m_stopHz);
    collapses += m_start == m_stopHz;
}

// Noise with one carrier in it; only the given share of the range is renewed.
void FakeTinySA::newSweep(double share) {
    const double step = double(m_stopHz - m_start) / (m_points - 1);
    const double reach = std::max(step, actualRbw() / 2);
    if (frozen)
        return;
    for (int i = 0; i < int(m_points * share); ++i) {
        if (i >= m_points - steadyTail) { m_trace[i] = -47.5; continue; }
        const double noise = -95 + 8.0 * (rand_r(&m_seed) / double(RAND_MAX) - 0.5) + 10 * std::log10(actualRbw() / 100e3);
        const double away = std::abs(m_start + i * step - carrierHz);
        if (i == 3) { m_trace[i] = -100; continue; } // printed oddly by the real one
        if (i == 1 && markRbw) { m_trace[i] = markOf(actualRbw()); continue; }
        if (i == 2 && markRange) { m_trace[i] = markOfRange(m_start, m_stopHz); continue; }
        m_trace[i] = std::max(noise, carrierDbm - 6 * std::pow(away / reach, 2));
    }
}

void FakeTinySA::finishSweepIfDue() {
    if (m_once && m_sweep.elapsed() >= sweepMs) {
        newSweep(1);
        m_once = false;
        m_measured = true;
    } else if (m_once && touches > 0 && m_sweep.elapsed() >= std::min(touchAt * sweepMs + (touchAt < 0.5 ? 120 : 0), sweepMs - 6.0)
               && m_sweep.elapsed() < sweepMs) {
        --touches;
        abortSweep();
    }
}

void FakeTinySA::abortSweep() {
    if (!m_once)
        return;
    newSweep(std::min(0.992, m_sweep.elapsed() / double(sweepMs)));
    m_trace[0] = -11.5; // the mark of a sweep that was not finished
    m_once = false;
}

QByteArray FakeTinySA::answer(const QByteArray &line) {
    QMutexLocker lock(&m_mutex);
    if (!line.isEmpty())
        m_commands.append(QString::fromLatin1(line));
    const auto words = line.split(' ');
    const QByteArray name = words.value(0);

    const bool gentle = name.isEmpty() || name == "status" || name == "frequencies" || name == "version";
    if (gentle && !name.isEmpty() && m_once && m_sweep.elapsed() < 120) {
        ++earlyStatus;
        abortSweep();
    }
    if (!gentle) {
        const bool order = name == "pause" || name == "resume" || words.size() > 1;
        if (m_once && (!order || name == "data"))
            ++spoiled;
        abortSweep();
    }

    if (name == "version") return "tinySA4_v1.4-140-g294ba13\r\nHW Version:V0.4.5.1.1\r\n";
    if (name == "status") return m_once || m_enabled ? "Resumed\r\n" : "Paused\r\n";
    if (name == "pause") { m_enabled = false; return {}; }
    if (name == "resume") {
        if (swapAtResume.exchange(false)) { m_start = 433000000; m_stopHz = 434000000; }
        if (const double hz = swapRbwAtResume.exchange(0); hz > 0) m_rbw = hz;
        if (swapUnitAtResume.exchange(false)) m_unit = m_unit == "dBm" ? "dBuV" : "dBm";
        if (words.size() > 1) { m_once = true; m_measured = false; m_sweep.start(); }
        else m_enabled = true;
        return {};
    }
    if (name == "sweep") {
        if (words.size() == 1)
            return QByteArray::number(m_start) + ' ' + QByteArray::number(m_stopHz) + ' ' + QByteArray::number(m_points) + "\r\n";
        const qint64 last = words.value(2).toLongLong();
        if (words[1] != "stop")
            setStart(words[1] == "start" ? last : words[1].toLongLong());
        if (words[1] != "start")
            setStop(last);
        return {};
    }
    if (name == "rbw") {
        if (words.size() == 1) {
            const double hz = actualRbw();
            return "usage: rbw 0.2..850|auto\r\n" + (hz >= 10000 || hz == 3000 ? QByteArray::number(hz / 1000) + "kHz" : QByteArray::number(hz) + "Hz") + "\r\n";
        }
        m_rbw = words[1] == "auto" ? 0 : words[1].toDouble() * 1000;
        return {};
    }
    if (name == "attenuate") return "usage: attenuate 0..31|auto\r\n   0\r\n";
    if (name == "trace") return "1: " + m_unit + " 0.000000000 10.000000000 \r\n";
    if (name == "sweeptime") {
        // Until a sweep is finished it only knows its own prediction.
        const int ms = m_measured ? int(sweepMs) : int(sweepMs * 0.66);
        return "usage: sweeptime 0.003..60\r\n" + (ms < 1000 ? ' ' + QByteArray::number(ms) + "ms" : QByteArray::number(ms / 1000.0, 'f', 3) + "s") + "\r\n";
    }
    if (name == "vbat") return QByteArray::number(batteryMv.load()) + " mV\r\n";
    if (name == "frequencies") {
        QByteArray all;
        for (int i = 0; i < m_points; ++i)
            all += QByteArray::number(qint64(m_start + double(m_stopHz - m_start) * i / (m_points - 1))) + "\r\n";
        return all;
    }
    if (name == "data") {
        if (garbage)
            return "-8.1e+01\r\nwhat\r\n";
        QByteArray all;
        for (const double dbm : m_trace) {
            double value = dbm;
            if (m_unit == "dBuV") value = dbm + 90 + 20 * std::log10(std::sqrt(50.0));
            if (m_unit == "W") value = std::pow(10, dbm / 10) / 1000;
            const QByteArray text = QByteArray::number(value, 'e', 6);
            all += (text == "-1.000000e+02" ? QByteArray("-:.000000e+01") : text) + "\r\n";
        }
        return all;
    }
    return name.isEmpty() ? QByteArray() : name + "?\r\n";
}

void FakeTinySA::run() {
    QByteArray line;
    char chunk[512];
    while (!m_stop) {
        {
            QMutexLocker lock(&m_mutex);
            finishSweepIfDue();
        }
#ifdef __APPLE__
        // poll() on macOS does not work with terminals, so wait with select().
        fd_set readable;
        FD_ZERO(&readable);
        FD_SET(m_master, &readable);
        timeval wait{0, 5000};
        if (::select(m_master + 1, &readable, nullptr, nullptr, &wait) <= 0)
            continue;
        const ssize_t n = ::read(m_master, chunk, sizeof chunk);
        if (n <= 0) { // the other end is closed
            msleep(5);
            continue;
        }
#else
        pollfd p{m_master, POLLIN, 0};
        if (::poll(&p, 1, 5) <= 0 || !(p.revents & POLLIN)) {
            if (p.revents & POLLHUP)
                msleep(5);
            continue;
        }
        const ssize_t n = ::read(m_master, chunk, sizeof chunk);
#endif
        for (ssize_t i = 0; i < n; ++i) {
            if (chunk[i] != '\r') {
                line += chunk[i];
                continue;
            }
            while (silent && !m_stop)
                msleep(5);
            QByteArray out = line + "\r\n" + answer(line) + "ch> ";
            line.clear();
            while (!out.isEmpty() && !m_stop) {
                const ssize_t sent = ::write(m_master, out.constData(), size_t(std::min<qsizetype>(out.size(), 1024)));
                if (sent > 0)
                    out.remove(0, sent);
                else
                    msleep(1);
            }
        }
    }
}
