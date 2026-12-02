// Checks saving and auto save on the real tinySA, without a window.
//
// It compares a saved file, point by point, with what the tinySA itself holds
// in its memory, read over a separate connection, and then makes a short run.

#include <QCoreApplication>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QGuiApplication>
#include <QProcess>
#include <QTemporaryDir>
#include <QThread>
#include <cmath>
#include <csignal>
#include <cstdio>
#include <unistd.h>

#include "backend.h"
#include "link.h"

static int s_failed = 0;
static volatile std::sig_atomic_t s_stop = 0; // Ctrl+C: put the settings back first

static bool check(bool ok, const QString &what) {
    printf("%s  %s\n", ok ? "PASS" : "FAIL", qPrintable(what));
    fflush(stdout);
    s_failed += !ok;
    return ok;
}

template <class F> static bool waitFor(F condition, int ms) {
    QElapsedTimer timer;
    timer.start();
    while (!s_stop && !condition() && timer.elapsed() < ms) {
        QCoreApplication::processEvents(QEventLoop::AllEvents, 10);
        QThread::msleep(2);
    }
    return condition();
}

// Answers the save dialog with a fixed place.
struct Picker : FilePicker {
    QString path;
    void saveCsv(const QString &) override { emit chosen(path); }
    void chooseFolder(const QString &) override {}
};

struct Pairs {
    QByteArray header;
    QVector<double> hz, dbm;
    bool ok = false;
};

static Pairs read(const QString &path) {
    Pairs pairs;
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly))
        return pairs;
    auto lines = file.readAll().split('\n');
    pairs.ok = lines.size() > 1 && lines.last().isEmpty();
    lines.removeLast();
    pairs.header = lines.takeFirst();
    for (const auto &line : lines) {
        const auto fields = line.split(',');
        bool a = false, b = false;
        pairs.hz << fields.value(0).toDouble(&a);
        pairs.dbm << fields.value(1).toDouble(&b);
        pairs.ok = pairs.ok && a && b && fields.size() == 2;
    }
    return pairs;
}

// Pauses part way through a sweep, saves, and stops dead, so that the tinySA
// keeps exactly what it held at that moment.
static int holdAndSave(const QString &path) {
    Backend backend({}, path + ".ini");
    auto owned = std::make_unique<Picker>();
    owned->path = path;
    backend.setPicker(std::move(owned));
    backend.start();
    if (!waitFor([&] { return backend.hasSweep(); }, 60000))
        ::_exit(2);
    QElapsedTimer since;
    since.start();
    waitFor([&] { return since.elapsed() > 900; }, 2000); // into the next sweep
    backend.toggleHold();
    if (!waitFor([&] { return backend.status() == "Paused"; }, 60000))
        ::_exit(3);
    backend.saveCsv();
    ::_exit(backend.messageKind() == "good" ? 0 : 4);
}

int main(int argc, char *argv[]) {
    qputenv("QT_QPA_PLATFORM", "offscreen");
    qputenv("DBUS_SESSION_BUS_ADDRESS", "unix:path=/nonexistent");
    for (const char *name : {"WAYLAND_DISPLAY", "DISPLAY", "QT_QPA_PLATFORMTHEME", "XDG_CURRENT_DESKTOP"})
        qunsetenv(name);
    QGuiApplication app(argc, argv);
    if (argc == 3 && QByteArray(argv[1]) == "--hold")
        return holdAndSave(QString::fromLocal8Bit(argv[2]));

    const QString device = Analyzer::findDevice();
    if (device.isEmpty()) {
        fprintf(stderr, "No tinySA found. Connect it and switch it on.\n");
        return 2;
    }
    Link link;
    QString error;
    if (!link.open(device, &error)) {
        fprintf(stderr, "%s\n", qPrintable(error));
        return 2;
    }
    QByteArray reply;
    link.sync(3000);
    link.command("version", &reply);
    printf("%s\n", reply.simplified().constData());
    link.command("sweep", &reply);
    const auto range = tsa::parseRange(reply);
    link.command("rbw", &reply);
    const double rbw = tsa::parseLastQuantity(reply).value_or(0);
    if (!range || rbw <= 0) {
        link.command("resume");
        link.close();
        fprintf(stderr, "The tinySA did not report its settings.\n");
        return 2;
    }
    printf("set to %s to %s, RBW %s\n\n", qPrintable(tsa::frequencyText(range->startHz)),
           qPrintable(tsa::frequencyText(range->stopHz)), qPrintable(tsa::frequencyText(rbw)));
    fflush(stdout);
    std::signal(SIGINT, [](int) { s_stop = 1; });
    std::signal(SIGTERM, [](int) { s_stop = 1; });

    // Not whatever happens to be set: with a narrow RBW that could take hours.
    const tsa::Range known{2000000000, 4000000000, range->points};
    link.command("pause");
    link.command("sweep 2000000000 4000000000");
    link.command(tsa::rbwCommand(850e3).toLatin1());
    link.command("sweep", &reply);
    const auto set = tsa::parseRange(reply);
    link.command("resume");
    link.close();
    check(set && *set == known, "set to 2 GHz to 4 GHz, RBW 850 kHz, for this check");

    QTemporaryDir directory;

    printf("\nSaving, compared with the tinySA's own memory\n");
    for (int round = 1; round <= 3 && !s_stop; ++round) {
        const QString path = directory.filePath(QString("hold%1.csv").arg(round));
        QProcess child;
        child.setProcessChannelMode(QProcess::ForwardedErrorChannel);
        child.start(QCoreApplication::applicationFilePath(), {"--hold", path});
        child.waitForFinished(180000);
        if (s_stop)
            break;
        if (!check(child.exitStatus() == QProcess::NormalExit && child.exitCode() == 0,
                   QString("round %1: paused part way through a sweep and saved").arg(round)))
            break;
        QThread::msleep(200);
        QByteArray frequencies, data, status, trace;
        const bool opened = link.open(device, &error) && link.sync(3000) == Link::Ok;
        link.command("status", &status);
        link.command("frequencies", &frequencies);
        link.command("data 2", &data);
        link.command("trace", &trace);
        link.close();
        const auto hz = tsa::parseNumbers(frequencies, range->points), dbm = tsa::parseNumbers(data, range->points);
        const Pairs saved = read(path);
        check(opened && hz && dbm && tsa::parsePaused(status).value_or(false), "  the tinySA is paused and answers");
        check(saved.ok && saved.header == "frequency(Hz),power(dBm)", "  the file is whole, frequency first, power second");
        if (hz && dbm) {
            check(saved.hz == *hz && saved.hz.first() == 2e9 && saved.hz.last() == 4e9,
                  QString("  all %1 frequencies are identical").arg(hz->size()));
            // The tinySA answers in the unit it is set to; the file is in dBm.
            const QString unit = tsa::parseUnit(trace);
            bool same = saved.dbm.size() == dbm->size();
            for (int i = 0; same && i < dbm->size(); ++i)
                same = unit == "dBm" ? saved.dbm[i] == (*dbm)[i] : std::abs(saved.dbm[i] - tsa::toDbm((*dbm)[i], unit)) < 0.0001;
            check(same, QString("  all %1 powers are identical").arg(dbm->size()) + (unit == "dBm" ? "" : " (it is set to " + unit + ")"));
        }
    }

    if (!s_stop) {
        printf("\nAuto save, three files of 88 to 108 MHz at 100 kHz\n");
        QVector<Sweep> sweeps;
        Backend backend({}, directory.filePath("settings.ini"));
        QObject::connect(backend.autoSave(), &AutoSave::changed, &backend, [&] {
            if (backend.autoSave()->saved() > sweeps.size())
                sweeps << backend.sweep();
        });
        backend.start();
        check(waitFor([&] { return backend.connected(); }, 20000), "connected");
        waitFor([&] { return backend.hasSweep(); }, 30000);
        const QVariantMap boxes{{"start", "88"}, {"startUnit", "MHz"}, {"stop", "108"}, {"stopUnit", "MHz"}, {"rbw", 100e3},
                                {"name", "check"}, {"folder", directory.path()}, {"count", "3"}};
        const auto plan = backend.planAutoSave(boxes, true);
        QElapsedTimer took;
        took.start();
        check(backend.startAutoSave(boxes), "started");
        check(waitFor([&] { return !backend.autoSave()->active(); }, 90000), "ended by itself");
        printf("      %s\n      %s It took %.1f s.\n", qPrintable(backend.message()), qPrintable(plan["text"].toString()), took.elapsed() / 1000.0);
        check(QDir(directory.path()).entryList({"check_*"}) == QStringList{"check_1.csv", "check_2.csv", "check_3.csv"},
              "made check_1.csv, check_2.csv, and check_3.csv");
        for (int i = 0; i < 3 && i < sweeps.size(); ++i) {
            const Pairs saved = read(directory.filePath(QString("check_%1.csv").arg(i + 1)));
            bool same = saved.ok && saved.hz == sweeps[i].hz && saved.dbm.size() == sweeps[i].dbm.size();
            for (int k = 0; same && k < saved.dbm.size(); ++k)
                same = std::abs(saved.dbm[k] - sweeps[i].dbm[k]) <= 0.000005;
            check(same && saved.hz.first() == 88e6 && saved.hz.last() == 108e6 && sweeps[i].rbwHz == 100e3,
                  QString("check_%1.csv holds the sweep that was shown, 88 to 108 MHz").arg(i + 1));
        }
        check(sweeps.size() == 3 && sweeps[0].dbm != sweeps[1].dbm && sweeps[1].dbm != sweeps[2].dbm, "they are three different sweeps");
        QVariantMap endless = boxes;
        endless["untilStopped"] = true;
        check(backend.startAutoSave(endless), "started again, until stopped");
        check(waitFor([&] { return backend.autoSave()->saved() >= 2; }, 60000), "goes on after check_3.csv");
        backend.stopAutoSave();
        const int made = int(QDir(directory.path()).entryList({"check_*"}).size());
        waitFor([] { return false; }, 2500);
        check(made >= 5 && QDir(directory.path()).entryList({"check_*"}).size() == made
              && QFile::exists(directory.filePath("check_4.csv")), "makes no more files once it is stopped");
        printf("      %s\n", qPrintable(backend.message()));

        if (!s_stop) {
            printf("\nAuto save in steps of 0.25 GHz, two files each, 0.5 to 1.1 GHz at 600 kHz\n");
            const QVariantMap steps{{"start", "0.5"}, {"startUnit", "GHz"}, {"stop", "1.1"}, {"stopUnit", "GHz"}, {"stepping", true},
                                    {"span", "0.25"}, {"spanUnit", "GHz"}, {"rbw", 600e3}, {"folder", directory.path()}, {"count", "2"}};
            const QString text = backend.planAutoSave(steps, true)["text"].toString();
            QVector<Sweep> shown;
            QObject::connect(backend.autoSave(), &AutoSave::changed, &backend, [&] {
                if (backend.autoSave()->saved() > shown.size())
                    shown << backend.sweep();
            });
            took.start();
            check(backend.startAutoSave(steps), "started");
            check(waitFor([&] { return !backend.autoSave()->active(); }, 120000), "ended by itself");
            printf("      %s\n      %s It took %.1f s.\n", qPrintable(backend.message()), qPrintable(text), took.elapsed() / 1000.0);
            struct File { const char *name; double from, to; };
            const File files[] = {{"0_5GHz-0_75GHz_1.csv", 0.5e9, 0.75e9}, {"0_5GHz-0_75GHz_2.csv", 0.5e9, 0.75e9}, {"0_75GHz-1GHz_1.csv", 0.75e9, 1e9},
                                  {"0_75GHz-1GHz_2.csv", 0.75e9, 1e9}, {"1GHz-1_1GHz_1.csv", 1e9, 1.1e9}, {"1GHz-1_1GHz_2.csv", 1e9, 1.1e9}};
            check(QDir(directory.path()).entryList({"*Hz_*.csv"}).size() == 6 && shown.size() == 6, "made six files");
            for (int i = 0; i < 6; ++i) {
                const Pairs saved = read(directory.filePath(files[i].name));
                bool same = saved.ok && i < shown.size() && saved.hz == shown[i].hz && saved.dbm.size() == shown[i].dbm.size();
                for (int k = 0; same && k < saved.dbm.size(); ++k)
                    same = std::abs(saved.dbm[k] - shown[i].dbm[k]) <= 0.000005;
                check(same && saved.hz.first() == files[i].from && saved.hz.last() == files[i].to && shown[i].rbwHz == 600e3,
                      QString("%1 holds exactly that range, and the sweep that was shown").arg(files[i].name));
            }
        }
    }

    if (s_stop)
        s_failed = 0; // whatever the interruption broke says nothing
    printf("\n%sPutting the settings back\n", s_stop ? "Stopped early. " : "");
    if (link.open(device, &error) && link.sync(3000) == Link::Ok) {
        link.command("pause");
        link.command("sweep " + QByteArray::number(range->startHz) + ' ' + QByteArray::number(range->stopHz));
        link.command(tsa::rbwCommand(rbw).toLatin1());
        link.command("sweep", &reply);
        const auto now = tsa::parseRange(reply);
        link.command("rbw", &reply);
        const double rbwNow = tsa::parseLastQuantity(reply).value_or(0);
        link.command("resume");
        check(now && *now == *range && std::abs(rbwNow - rbw) < 1, "range and RBW are as they were (an Auto RBW is now set by hand)");
        link.close();
    } else {
        check(false, "could not reach the tinySA: " + error);
    }
    if (s_stop) {
        printf("\nStopped before it was finished, so it proves nothing.\n");
        return 130;
    }
    printf("\n%s\n", s_failed ? qPrintable(QString("%1 checks FAILED").arg(s_failed)) : "Everything passed.");
    return s_failed ? 1 : 0;
}
