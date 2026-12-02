#include <QDir>
#include <QFile>
#include <QGuiApplication>
#include <QJSValue>
#include <QProcess>
#include <QJsonDocument>
#include <QJsonObject>
#include <QQmlApplicationEngine>
#include <QQmlContext>
#include <QQuickStyle>
#include <QQuickWindow>
#include <QRegularExpression>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QtTest>
#include <cmath>
#include <memory>
#ifdef Q_OS_LINUX // the desktop portal, which only Linux asks for its dialogs
#include <QDBusArgument>
#include <QDBusConnection>
#include <QDBusConnectionInterface>
#include <QDBusContext>
#include <QDBusMessage>
#include <QDBusObjectPath>
#include <QDBusReply>
#endif

#include "backend.h"
#include "fake_tinysa.h"
#include "guide.h"
#include "plot.h"
#ifdef Q_OS_LINUX
#include "portalfilepicker.h"
#endif
#include "theme.h"

using namespace tsa;

static const QString kNbsp(QChar(0x00a0));

// Answers the save dialog the way a test tells it to.
class FakePicker : public FilePicker {
public:
    QStringList asked, askedFolder;
    void saveCsv(const QString &suggestedPath) override { asked << suggestedPath; }
    void chooseFolder(const QString &current) override { askedFolder << current; }
    void pickFolder(const QString &folder) { emit folderChosen(folder); }
    void choose(const QString &path) { emit chosen(path); }
    void cancel() { emit canceled(); }
    void fail(const QString &message) { emit failed(message); }
};

#ifdef Q_OS_LINUX
// An imitation of the desktop's save dialog service, for a private message bus.
class FakePortal : public QObject, protected QDBusContext {
    Q_OBJECT
    Q_CLASSINFO("D-Bus Interface", "org.freedesktop.portal.FileChooser")

public:
    explicit FakePortal(const QDBusConnection &bus) : m_bus(bus) {
        m_ok = m_bus.registerObject("/org/freedesktop/portal/desktop", this, QDBusConnection::ExportAllSlots)
            && m_bus.registerService("org.freedesktop.portal.Desktop");
    }
    bool ok() const { return m_ok; }
    void respond(uint code, const QVariantMap &results) {
        QDBusMessage signal = QDBusMessage::createSignal(lastPath, "org.freedesktop.portal.Request", "Response");
        signal << code << results;
        m_bus.send(signal);
    }
    QString lastPath, title;
    QVariantMap options;
    QByteArray folder;
    QString filterSignature;
    bool ownPath = false; // like an old portal, which ignores the token
    int calls = 0;

    QString method;

public slots:
    QDBusObjectPath OpenFile(const QString &parent, const QString &askedTitle, const QVariantMap &askedOptions) {
        const auto path = SaveFile(parent, askedTitle, askedOptions);
        method = "OpenFile";
        return path;
    }
    QDBusObjectPath SaveFile(const QString &, const QString &askedTitle, const QVariantMap &askedOptions) {
        ++calls;
        method = "SaveFile";
        title = askedTitle;
        options = askedOptions;
        folder = askedOptions.value("current_folder").toByteArray();
        filterSignature = askedOptions.value("filters").value<QDBusArgument>().currentSignature();
        QString sender = message().service().mid(1);
        sender.replace('.', '_');
        lastPath = "/org/freedesktop/portal/desktop/request/" + sender + '/'
                 + (ownPath ? QString("other") : askedOptions.value("handle_token").toString());
        return QDBusObjectPath(lastPath);
    }

private:
    QDBusConnection m_bus;
    bool m_ok = false;
};

// A message bus of its own that can start nothing. The ordinary session setup
// would start the real desktop services when one is called, and they would open
// windows on the screen of whoever runs the tests. This one names no services
// at all, and is given no screen and a runtime directory of its own besides.
struct PrivateBus {
    QTemporaryDir directory;
    QProcess daemon;
    QString address;
    PrivateBus() {
        QFile config(directory.filePath("bus.conf"));
        if (!config.open(QIODevice::WriteOnly))
            return;
        config.write("<busconfig><type>session</type><listen>unix:path=" + directory.filePath("bus").toUtf8()
                     + "</listen><policy context=\"default\"><allow send_destination=\"*\"/><allow receive_sender=\"*\"/>"
                       "<allow own=\"*\"/></policy></busconfig>");
        config.close();
        QProcessEnvironment environment;
        environment.insert("PATH", qEnvironmentVariable("PATH"));
        environment.insert("XDG_RUNTIME_DIR", directory.path());
        daemon.setProcessEnvironment(environment);
        daemon.start("dbus-daemon", {"--config-file=" + config.fileName(), "--nofork", "--print-address=1"});
        if (daemon.waitForStarted(3000) && daemon.waitForReadyRead(3000))
            address = QString::fromLatin1(daemon.readLine()).trimmed();
    }
    ~PrivateBus() {
        daemon.terminate();
        if (!daemon.waitForFinished(2000))
            daemon.kill();
    }
    QDBusConnection connect(const QString &name) const { return QDBusConnection::connectToBus(address, name); }
};

#endif

// What would be in the form's boxes.
static QVariantMap form(const QString &start, const QString &startUnit, const QString &stop, const QString &stopUnit, double rbwHz,
                        const QString &name, const QString &folder, const QString &count, bool noLimit = false) {
    return {{"start", start}, {"startUnit", startUnit}, {"stop", stop}, {"stopUnit", stopUnit}, {"rbw", rbwHz},
            {"name", name}, {"folder", folder}, {"count", count}, {"untilStopped", noLimit}};
}
static QVariantMap stepForm(const QString &start, const QString &startUnit, const QString &stop, const QString &stopUnit,
                            const QString &span, const QString &spanUnit, double rbwHz, const QString &folder, const QString &count) {
    QVariantMap all = form(start, startUnit, stop, stopUnit, rbwHz, "unused", folder, count);
    all["stepping"] = true;
    all["span"] = span;
    all["spanUnit"] = spanUnit;
    return all;
}

// The whole app on an imitation tinySA: real window, real measuring thread.
struct App {
    FakeTinySA device;
    QString path;
    Theme theme{QDir::tempPath() + "/tinyview-no-theme"};
    QTemporaryDir home; // its own settings and files, never the user's
    std::unique_ptr<Backend> backend;
    FakePicker *picker = nullptr;
    std::unique_ptr<Guide> guide;
    QStringList warnings;
    std::unique_ptr<QQmlApplicationEngine> engine;
    QQuickWindow *window = nullptr;

    explicit App(bool present = true, const QString &settings = {}) : path(present ? device.path() : QString()) {
        backend = std::make_unique<Backend>([this] { return path; }, settings.isEmpty() ? home.filePath("settings.ini") : settings);
        auto owned = std::make_unique<FakePicker>();
        picker = owned.get();
        backend->setPicker(std::move(owned));
        guide = std::make_unique<Guide>(backend.get());
        engine = std::make_unique<QQmlApplicationEngine>();
        QObject::connect(engine.get(), &QQmlEngine::warnings, [this](const QList<QQmlError> &list) {
            for (const auto &w : list) warnings << w.toString();
        });
        engine->rootContext()->setContextProperty("theme", &theme);
        engine->rootContext()->setContextProperty("backend", backend.get());
        engine->rootContext()->setContextProperty("guide", guide.get());
        engine->load(QUrl("qrc:/Main.qml"));
        if (engine->rootObjects().isEmpty())
            return;
        window = qobject_cast<QQuickWindow *>(engine->rootObjects().first());
        guide->attach(window);
        backend->start();
    }
    ~App() {
        engine.reset();
        guide.reset();
        backend.reset();
    }
    QQuickItem *item(const QString &name) const { return find(window->contentItem(), name); }
    static QQuickItem *find(QQuickItem *root, const QString &name) {
        if (root->objectName() == name)
            return root;
        for (auto *child : root->childItems())
            if (auto *found = find(child, name))
                return found;
        return nullptr;
    }
    QPointF center(const QString &name) const {
        auto *i = item(name);
        return i ? i->mapToScene({i->width() / 2, i->height() / 2}) : QPointF(-1, -1);
    }
    void hover(const QPointF &p) const { QTest::mouseMove(window, p.toPoint()); }
    void click(const QString &name) const {
        QTest::mouseClick(window, Qt::LeftButton, {}, center(name).toPoint());
        QTest::qWait(30); // no one types in the same instant
    }
    QString text(const QString &name) const { auto *i = item(name); return i ? i->property("text").toString() : QString("?"); }
    // Starts a run straight from the app's own function.
    bool autoSave(const QString &name, const QString &count, bool noLimit = false, const QString &start = "88", const QString &startUnit = "MHz",
                  const QString &stop = "108", const QString &stopUnit = "MHz", double rbwHz = 100e3, QString folder = {}) {
        if (folder.isEmpty()) {
            folder = home.filePath("out");
            QDir().mkpath(folder);
        }
        return backend->startAutoSave(form(start, startUnit, stop, stopUnit, rbwHz, name, folder, count.isEmpty() ? "1000" : count, noLimit));
    }
    // And one in steps.
    bool autoSteps(const QString &start, const QString &startUnit, const QString &stop, const QString &stopUnit, const QString &span,
                   const QString &spanUnit, const QString &count, double rbwHz = 600e3, QString folder = {}) {
        if (folder.isEmpty()) {
            folder = home.filePath("out");
            QDir().mkpath(folder);
        }
        return backend->startAutoSave(stepForm(start, startUnit, stop, stopUnit, span, spanUnit, rbwHz, folder, count));
    }
    QStringList outFiles() const { return QDir(home.filePath("out")).entryList(QDir::AllEntries | QDir::Hidden | QDir::NoDotAndDotDot); }
    QString out(const QString &name) const { return home.filePath("out/" + name); }
    void type(const QString &text) const {
        for (const QChar c : text) QTest::keyClick(window, c.toLatin1());
    }
};

// Every place in the window must lead to a definition with a name and a text.
static QString undefinedPlace(const App &app, int step = 6) {
    for (int y = 1; y < app.window->height(); y += step)
        for (int x = 1; x < app.window->width(); x += step) {
            const auto hit = app.guide->hitAt(QPointF(x, y));
            const auto entry = app.backend->describe(hit.key, hit.arg);
            if (hit.key.isEmpty() || entry["term"].toString().isEmpty() || entry["text"].toString().size() < 20)
                return QString("(%1, %2): key '%3'").arg(x).arg(y).arg(hit.key);
        }
    return {};
}

static QSet<QString> keysOnScreen(const App &app, int step = 3) {
    QSet<QString> keys;
    for (int y = 1; y < app.window->height(); y += step)
        for (int x = 1; x < app.window->width(); x += step)
            keys.insert(app.guide->hitAt(QPointF(x, y)).key);
    return keys;
}

// Reads a saved file back the way another program would.
struct Saved {
    QByteArray header;
    QVector<double> dbm, hz;
    bool ok = false;
};
static Saved readCsv(const QString &path) {
    Saved saved;
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly))
        return saved;
    const QByteArray all = file.readAll();
    auto lines = all.split('\n');
    saved.ok = all.endsWith('\n') && !all.contains('\r');
    lines.removeLast();
    saved.header = lines.takeFirst();
    for (const auto &line : lines) {
        const auto fields = line.split(',');
        bool a = false, b = false;
        saved.hz << double(fields.value(0).toLongLong(&a));
        saved.dbm << fields.value(1).toDouble(&b);
        saved.ok = saved.ok && a && b && fields.size() == 2;
    }
    return saved;
}

    // Keeps every sweep as it is saved, to hold the files against.
    struct Kept {
        QVector<Sweep> sweeps;
        explicit Kept(Backend *backend) {
            QObject::connect(backend->autoSave(), &AutoSave::changed, backend, [this, backend] {
                if (backend->autoSave()->saved() > sweeps.size())
                    sweeps << backend->sweep();
            });
        }
    };
#define VERIFY_FILE(path, sweep) do { const Saved file = readCsv(path); \
        QVERIFY2(file.ok, qPrintable(path)); QCOMPARE(file.header, QByteArray("frequency(Hz),power(dBm)")); \
        QCOMPARE(file.hz, (sweep).hz); QCOMPARE(file.dbm.size(), (sweep).dbm.size()); \
        for (int k = 0; k < file.dbm.size(); ++k) QVERIFY2(std::abs(file.dbm[k] - (sweep).dbm[k]) <= 0.000005, qPrintable(path)); } while (0)

// The range and number a file's name claims, read the way a person would.
struct Claim {
    qint64 startHz = -1, stopHz = -1;
    int number = -1;
};
static Claim claimOf(const QString &name) {
    static const QRegularExpression form("^(\\d+(?:_\\d+)?)(GHz|MHz|kHz|Hz)-(\\d+(?:_\\d+)?)(GHz|MHz|kHz|Hz)_(\\d+)\\.csv$");
    const auto match = form.match(name);
    Claim claim;
    if (!match.hasMatch())
        return claim;
    claim.startHz = parseFrequency(match.captured(1).replace('_', '.'), match.captured(2)).value_or(-1);
    claim.stopHz = parseFrequency(match.captured(3).replace('_', '.'), match.captured(4)).value_or(-1);
    claim.number = match.captured(5).toInt();
    return claim;
}
// Empty if the file holds a whole sweep of exactly the range in its name. The
// imitation has to mark its sweeps with their range, so that one with the right
// frequencies but another range's powers is noticed too.
static QString notWhatItSays(const QString &path) {
    const QString name = QFileInfo(path).fileName();
    const Claim claim = claimOf(name);
    const Saved file = readCsv(path);
    if (claim.startHz < 0)
        return name + ": the name does not say a range";
    if (!file.ok || file.header != "frequency(Hz),power(dBm)" || file.hz.size() != 450)
        return name + ": not a whole file";
    if (file.hz.first() != double(claim.startHz) || file.hz.last() != double(claim.stopHz))
        return QString("%1 holds %2 to %3").arg(name).arg(file.hz.first(), 0, 'f', 0).arg(file.hz.last(), 0, 'f', 0);
    if (std::abs(file.dbm[2] - FakeTinySA::markOfRange(claim.startHz, claim.stopHz)) > 0.001)
        return QString("%1 holds powers of another range (mark %2)").arg(name).arg(file.dbm[2]);
    if (file.dbm[0] > -12)
        return name + ": a sweep that was cut short";
    return {};
}

class TinyviewTests : public QObject {
    Q_OBJECT

private slots:
    void initTestCase() {
        QQuickStyle::setStyle("Material");
        qmlRegisterType<SpectrumPlot>("Tinyview", 1, 0, "SpectrumPlot");
        qmlRegisterUncreatableType<Backend>("Tinyview", 1, 0, "Backend", "");
        qmlRegisterUncreatableType<PointModel>("Tinyview", 1, 0, "PointModel", "");
    }

    // What the tinySA says -------------------------------------------------

    void readsRanges() {
        const auto r = parseRange("3000000000 4115000000 450 \n");
        QVERIFY(r.has_value());
        QCOMPARE(r->startHz, 3000000000LL);
        QCOMPARE(r->stopHz, 4115000000LL);
        QCOMPARE(r->points, 450);
        QCOMPARE(qRound(r->spacingHz()), 2483296);
        for (const char *bad : {"", "3000000000 4115000000", "a b c", "5 4 450", "1 2 3 4", "-1 5 450", "1 2 1"})
            QVERIFY2(!parseRange(bad), bad);
    }

    void readsQuantities_data() {
        QTest::addColumn<QString>("text");
        QTest::addColumn<double>("value");
        QTest::newRow("kHz") << "600kHz" << 600e3;
        QTest::newRow("plain Hz") << "1000Hz" << 1000.0;
        QTest::newRow("padded ms") << " 711ms" << 0.711;
        QTest::newRow("long") << "4.15ks" << 4150.0;
        QTest::newRow("seconds") << " 3.41s" << 3.41;
        QTest::newRow("fraction") << "77.1ms" << 0.0771;
        QTest::newRow("dB") << "   0" << 0.0;
    }
    void readsQuantities() {
        QFETCH(QString, text);
        QFETCH(double, value);
        const auto got = parseQuantity(text);
        QVERIFY(got.has_value());
        QVERIFY2(std::abs(*got - value) < 1e-6 * std::max(1.0, value), qPrintable(QString::number(*got)));
    }
    void refusesNonsenseQuantities() {
        for (const char *bad : {"", "kHz", "12 apples", "1.2.3kHz", "usage: rbw 0.2..850|auto"})
            QVERIFY2(!parseQuantity(bad), bad);
    }

    void readsTheOtherReplies() {
        QCOMPARE(parseLastQuantity("usage: rbw 0.2..850|auto\n600kHz\n").value(), 600e3);
        QCOMPARE(parsePaused("Paused\n").value(), true);
        QCOMPARE(parsePaused("Resumed\n").value(), false);
        QVERIFY(!parsePaused("what"));
        QCOMPARE(parseUnit("1: dBm 0.000000000 10.000000000 \n"), QString("dBm"));
        QCOMPARE(parseVersion("tinySA4_v1.4-140-g294ba13\nHW Version:V0.4.5.1.1\n"),
                 (QStringList{"tinySA4_v1.4-140-g294ba13", "V0.4.5.1.1"}));
        QCOMPARE(parseNumbers("-8.88e+01\n-9.0e+01\n", 2).value(), (QVector<double>{-88.8, -90}));
        QVERIFY(!parseNumbers("-8.88e+01\n", 2));
        // A quirk of the real one: exactly -100 is written with a colon.
        QCOMPARE(parseNumbers("-:.000000e+01\n-9.9e+01\n", 2).value(), (QVector<double>{-100, -99}));
        QVERIFY(!parseNumbers("-8.88e+01\nch?\n", 2));
    }

    void convertsUnits() {
        QCOMPARE(toDbm(-88.5, "dBm"), -88.5);
        QVERIFY(std::abs(toDbm(0, "dBuV") + 106.99) < 0.01);
        QVERIFY(std::abs(toDbm(0, "dBmV") + 46.99) < 0.01);
        QVERIFY(std::abs(toDbm(0.001, "W")) < 1e-9);
        QVERIFY(std::abs(toDbm(std::sqrt(0.05), "V")) < 1e-9);
        QVERIFY(std::abs(toDbm(2.828 * std::sqrt(0.05), "Vpp")) < 1e-9);
    }

    // What people type and read --------------------------------------------

    void readsTypedFrequencies_data() {
        QTest::addColumn<QString>("text");
        QTest::addColumn<QString>("unit");
        QTest::addColumn<qint64>("hz");
        QTest::newRow("GHz") << "4.115" << "GHz" << 4115000000LL;
        QTest::newRow("whole") << "3" << "GHz" << 3000000000LL;
        QTest::newRow("letter wins") << "88M" << "GHz" << 88000000LL;
        QTest::newRow("small letter") << "88m" << "GHz" << 88000000LL;
        QTest::newRow("long unit") << "455 kHz" << "GHz" << 455000LL;
        QTest::newRow("typed Hz") << "100000 Hz" << "MHz" << 100000LL;
        QTest::newRow("exact hertz") << "2.437000001" << "GHz" << 2437000001LL;
        QTest::newRow("trailing point") << "5." << "MHz" << 5000000LL;
        QTest::newRow("plain Hz") << "450" << "Hz" << 450LL;
        QTest::newRow("awkward binary") << "0.1" << "GHz" << 100000000LL;
    }
    void readsTypedFrequencies() {
        QFETCH(QString, text);
        QFETCH(QString, unit);
        QFETCH(qint64, hz);
        const auto got = parseFrequency(text, unit);
        QVERIFY(got.has_value());
        QCOMPARE(*got, hz);
    }
    void refusesNonsenseFrequencies() {
        for (const char *bad : {"", "abc", "4,115", "-3", "1e9", "3 3", "0.5 Hz", "2.4370000001", "99999999999"})
            QVERIFY2(!parseFrequency(bad, "GHz"), bad);
    }

    void writesNumbersPeopleCanRead() {
        QCOMPARE(frequencyText(4115000000.0), "4.115" + kNbsp + "GHz");
        QCOMPARE(frequencyText(3557500000.0, 6), "3.5575" + kNbsp + "GHz");
        QCOMPARE(frequencyText(100000), "100" + kNbsp + "kHz");
        QCOMPARE(frequencyText(200), "200" + kNbsp + "Hz");
        QCOMPARE(powerText(-84.75), QString(QChar(0x2212)) + "84.8");
        QCOMPARE(powerText(-0.01), QString("0.0"));
        QCOMPARE(powerText(3.2), QString("3.2"));
        const Range wide{3000000000, 4115000000, 450};
        QCOMPARE(pointText(3000000000.0, wide), "3.0000" + kNbsp + "GHz");
        QCOMPARE(pointText(3924748032.0, wide), "3.9247" + kNbsp + "GHz");
        QCOMPARE(pointText(100000, {100000, 800000000, 450}), "0.1" + kNbsp + "MHz");
        QCOMPARE(pointText(433002227, {433000000, 434000000, 450}), "433.0022" + kNbsp + "MHz");
        QCOMPARE(wattText(-90), "1.0" + kNbsp + "pW");
        QCOMPARE(wattText(-30), "1.0" + kNbsp + "µW");
        QCOMPARE(wattText(0), "1.0" + kNbsp + "mW");
        QCOMPARE(durationText(0.24), "0.2" + kNbsp + "s");
        QCOMPARE(durationText(3.41), "3.4" + kNbsp + "s");
        QCOMPARE(durationText(29), "29" + kNbsp + "s");
        QCOMPARE(durationText(660), "11" + kNbsp + "min");
        QCOMPARE(durationText(3.5 * 3600), "3.5" + kNbsp + "h");
        QCOMPARE(durationText(400000), "5" + kNbsp + "days");
        QCOMPARE(rbwCommand(0), QString("rbw auto"));
        QCOMPARE(rbwCommand(200), QString("rbw 0.2"));
        QCOMPARE(rbwCommand(600e3), QString("rbw 600"));
    }
    void durationsNeverRoundIntoTheWrongUnit() {
        for (double s = 0.1; s < 1e6; s *= 1.003) {
            const QString text = durationText(s);
            const double n = text.section(kNbsp, 0, 0).toDouble();
            const QString u = text.section(kNbsp, 1);
            const double back = n * (u == "s" ? 1 : u == "min" ? 60 : u == "h" ? 3600 : 86400);
            QVERIFY2(std::abs(back - s) <= 0.06 + 0.26 * s, qPrintable(text));
            QVERIFY2(n < 100, qPrintable(text));
        }
    }

    // Measuring ------------------------------------------------------------

    void followsTheFirmwareOnReadingsPerPoint() {
        const double wide = 1115e6 / 449, fm = 20e6 / 449;
        QCOMPARE(readingsPerPoint(wide, 600e3), 9);   // measured on the real one
        QCOMPARE(readingsPerPoint(wide, 850e3), 6);
        QCOMPARE(readingsPerPoint(wide, 300e3), 17);
        QCOMPARE(readingsPerPoint(fm, 100e3), 1);
        QCOMPARE(readingsPerPoint(fm, 10e3), 9);
        QCOMPARE(readingsPerPoint(0, 100e3), 1);
        QCOMPARE(autoRbwHz(wide), 850e3);
        QCOMPARE(autoRbwHz(fm), 100e3);
        QCOMPARE(autoRbwHz(1e6 / 449), 10e3);
    }
    void estimatesMatchTheRealOne() {
        struct Case { Range range; double rbw, seconds; };
        for (const Case &c : {Case{{3000000000, 4115000000, 450}, 600e3, 3.41}, Case{{3000000000, 4115000000, 450}, 300e3, 6.33},
                              Case{{88000000, 108000000, 450}, 10e3, 4.585}, Case{{100000, 800000000, 450}, 600e3, 0.798}}) {
            const double guess = estimateSeconds(c.range, c.rbw);
            QVERIFY2(guess > 0.6 * c.seconds && guess < 1.6 * c.seconds, qPrintable(QString::number(guess)));
        }
        // The tinySA's own prediction overflows here and claims 70 minutes.
        QVERIFY(estimateSeconds({3000000000, 4115000000, 450}, 200) > 2 * 86400);
    }
    void findsTheMedian() {
        QCOMPARE(median({3, 1, 2}), 2.0);
        QCOMPARE(median({4, 1, 3, 2}), 2.5);
        QCOMPARE(median({1, std::nan(""), 3}), 2.0);
        QVERIFY(std::isnan(median({})));
    }
    void writesNumbersInTheUnitAskedFor() {
        QCOMPARE(numberIn(750000000, "GHz"), QString("0.75"));
        QCOMPARE(numberIn(1000000000, "GHz"), QString("1"));
        QCOMPARE(numberIn(5000000000, "MHz"), QString("5000"));
        QCOMPARE(numberIn(2402483296, "GHz"), QString("2.402483296")); // exact to the hertz
        QCOMPARE(numberIn(2402483296, "kHz"), QString("2402483.296"));
        QCOMPARE(numberIn(100, "GHz"), QString("0.0000001"));
        QCOMPARE(numberIn(1, "MHz"), QString("0.000001"));
        QCOMPARE(numberIn(1234, "Hz"), QString("1234"));
        QCOMPARE(numberIn(0, "GHz"), QString("0"));
        QCOMPARE(textIn(750000000, "GHz"), "0.75" + kNbsp + "GHz");
    }

    void theUnitTypedWinsOverTheOneBesideIt() {
        QCOMPARE(typedUnit("0.5", "GHz"), QString("GHz"));
        QCOMPARE(typedUnit("500", "MHz"), QString("MHz"));
        QCOMPARE(typedUnit("0.5G", "MHz"), QString("GHz"));
        QCOMPARE(typedUnit("500m", "GHz"), QString("MHz"));
        QCOMPARE(typedUnit("100 kHz", "GHz"), QString("kHz"));
        QCOMPARE(typedUnit("5000000 Hz", "GHz"), QString("Hz"));
        QCOMPARE(typedUnit("nonsense", "GHz"), QString("GHz"));
    }

    void stepsCoverTheRangeExactly_data() {
        QTest::addColumn<qint64>("start");
        QTest::addColumn<qint64>("stop");
        QTest::addColumn<qint64>("span");
        QTest::addColumn<int>("steps");
        QTest::newRow("the example") << 500000000LL << 5000000000LL << 250000000LL << 18;
        QTest::newRow("a narrower last one") << 500000000LL << 5100000000LL << 250000000LL << 19;
        QTest::newRow("one hertz more") << 500000000LL << 5000001000LL << 250000000LL << 19;
        QTest::newRow("a single one") << 88000000LL << 108000000LL << 20000000LL << 1;
        QTest::newRow("from zero") << 0LL << 800000000LL << 100000000LL << 8;
        QTest::newRow("odd numbers") << 100000001LL << 100999999LL << 1234LL << 811;
        QTest::newRow("three thirds") << 1LL << 1000000000LL << 333333333LL << 3;
        QTest::newRow("many") << 0LL << 5300000000LL << 530000LL << 10000;
    }
    void stepsCoverTheRangeExactly() {
        QFETCH(qint64, start);
        QFETCH(qint64, stop);
        QFETCH(qint64, span);
        QFETCH(int, steps);
        QCOMPARE(stepCount(start, stop, span), qint64(steps));
        qint64 at = start;
        for (int i = 0; i < steps; ++i) {
            const Range range = stepRange(start, stop, span, i);
            QCOMPARE(range.startHz, at); // where the one before ended
            QVERIFY(range.stopHz > range.startHz);
            if (i < steps - 1)
                QCOMPARE(range.stopHz - range.startHz, span);
            else
                QVERIFY(range.stopHz - range.startHz <= span);
            at = range.stopHz;
        }
        QCOMPARE(at, stop); // and no further
    }

    void namesRangesInTheUnitsChosen() {
        const auto name = [](qint64 a, qint64 b, const char *x, const char *y) { return rangeName({a, b, 0}, x, y); };
        QCOMPARE(name(500000000, 750000000, "GHz", "GHz"), QString("0_5GHz-0_75GHz")); // the example
        QCOMPARE(name(750000000, 1000000000, "GHz", "GHz"), QString("0_75GHz-1GHz"));
        QCOMPARE(name(4750000000, 5000000000, "GHz", "GHz"), QString("4_75GHz-5GHz"));
        QCOMPARE(name(500000000, 750000000, "MHz", "MHz"), QString("500MHz-750MHz"));
        QCOMPARE(name(88000000, 88500000, "MHz", "MHz"), QString("88MHz-88_5MHz"));
        QCOMPARE(name(750000000, 1000000000, "MHz", "GHz"), QString("750MHz-1GHz"));
        QCOMPARE(name(100000, 150500, "kHz", "kHz"), QString("100kHz-150_5kHz"));
        QCOMPARE(name(100000, 150500, "Hz", "Hz"), QString("100000Hz-150500Hz"));
        QCOMPARE(name(0, 100000000, "GHz", "GHz"), QString("0GHz-0_1GHz"));
        QCOMPARE(name(2402483296, 2402484296, "GHz", "GHz"), QString("2_402483296GHz-2_402484296GHz"));
        // No two steps of a run are ever called the same, and every name can be
        // read back exactly and used as a file's name.
        for (const char *unit : {"GHz", "MHz", "kHz", "Hz"}) {
            QSet<QString> names;
            for (int i = 0; i < 811; ++i) {
                const Range range = stepRange(100000001, 100999999, 1234, i);
                const QString made = rangeName(range, unit, unit);
                names.insert(made);
                QVERIFY2(AutoSave::nameProblem(made).isEmpty(), qPrintable(made));
                const Claim claim = claimOf(made + "_7.csv");
                QCOMPARE(claim.startHz, range.startHz);
                QCOMPARE(claim.stopHz, range.stopHz);
                QCOMPARE(claim.number, 7);
            }
            QCOMPARE(names.size(), 811);
        }
    }

    void ticksAreRoundAndInside() {
        QCOMPARE(niceTicks(-100, -50, 5), (QVector<double>{-100, -90, -80, -70, -60, -50}));
        for (double low : {0.0, 3.0, 88.0, 2400.0}) for (double span : {0.0001, 0.02, 1.115, 20.0, 5300.0}) for (int most : {1, 2, 5, 12}) {
            const auto t = niceTicks(low, low + span, most);
            QVERIFY(t.size() <= most + 1);
            for (double v : t) QVERIFY(v >= low - span * 1e-5 && v <= low + span * (1 + 1e-5));
        }
        QVERIFY(niceTicks(5, 5, 4).isEmpty());
        QCOMPARE(tickDecimals({3.0, 3.2, 3.4}), 1);
        QCOMPARE(tickDecimals({100, 200}), 0);
        QCOMPARE(tickDecimals({-100}), 0); // one on its own, in a small window
        QCOMPARE(tickDecimals({2.45}), 2);
        QCOMPARE(tickDecimals({}), 0);
    }

    // Running the instrument -----------------------------------------------

    void plotsWholeSweepsWithoutSpoilingThem() {
        App app;
        QTRY_VERIFY_WITH_TIMEOUT(app.backend->hasSweep(), 5000);
        QSignalSpy sweeps(app.backend.get(), &Backend::sweepChanged);
        QTRY_VERIFY_WITH_TIMEOUT(sweeps.size() >= 6, 8000);
        const Sweep &s = app.backend->sweep();
        QCOMPARE(s.dbm.size(), 450);
        QCOMPARE(s.hz.size(), 450);
        QCOMPARE(s.hz.first(), 88e6);
        QCOMPARE(s.hz.last(), 108e6);
        // The carrier at 100 MHz is found where it is, at its power.
        QVERIFY(std::abs(s.hz[app.backend->peakPoint()] - 100e6) < 50e3);
        QVERIFY(std::abs(s.dbm[app.backend->peakPoint()] + 40) < 1);
        QVERIFY(app.backend->floorDbm() < -85);
        QCOMPARE(app.device.earlyStatus.load(), 0);
        // It never reads anything that would stop a sweep in progress.
        QCOMPARE(app.device.spoiled.load(), 0);
        const auto log = app.device.commands();
        QVERIFY(log.contains("pause"));
    }

    void onlyEverSendsHarmlessCommands() {
        App app;
        QTRY_VERIFY_WITH_TIMEOUT(app.backend->hasSweep(), 5000);
        QVERIFY(app.backend->applyRange("2.4", "GHz", "2.5", "GHz"));
        app.backend->setRbw(300e3);
        app.backend->setRbw(0);
        app.backend->toggleHold();
        QTest::qWait(900);
        static const QRegularExpression allowed("^(version|status|pause|resume( 1)?|sweep|sweep (start |stop |\\d+ )\\d+|rbw|rbw (auto|[\\d.]+)|"
                                                "attenuate|trace|sweeptime|vbat|frequencies|data 2)$");
        for (const auto &c : app.device.commands())
            QVERIFY2(allowed.match(c).hasMatch(), qPrintable(c));
    }

    void setsTheRangeAndConfirmsIt() {
        App app;
        QTRY_VERIFY_WITH_TIMEOUT(app.backend->hasSweep(), 5000);
        QVERIFY(app.backend->applyRange("3.0", "GHz", "4.115", "GHz"));
        QTRY_COMPARE_WITH_TIMEOUT(app.backend->sweep().range.startHz, 3000000000LL, 5000);
        QCOMPARE(app.backend->sweep().range.stopHz, 4115000000LL);
        QCOMPARE(app.backend->sweep().hz.first(), 3e9);
        QCOMPARE(app.backend->sweep().hz.last(), 4.115e9);
        QCOMPARE(app.backend->messageKind(), QString("good"));
        QCOMPARE(app.device.commands().filter(QRegularExpression("^sweep .")), (QStringList{"sweep stop 4115000000", "sweep start 3000000000"}));
        QVERIFY(!app.backend->outdated());
    }

    void saysSoWhenTheRangeIsNotTaken() {
        App app;
        app.device.limitHz = 5400000000LL;
        QTRY_VERIFY_WITH_TIMEOUT(app.backend->hasSweep(), 5000);
        QVERIFY(app.backend->applyRange("5", "GHz", "6", "GHz"));
        QTRY_COMPARE_WITH_TIMEOUT(app.backend->messageKind(), QString("caution"), 5000);
        QVERIFY(app.backend->message().contains("5.4"));
    }

    void refusesRangesThatMakeNoSense() {
        App app;
        QTRY_VERIFY_WITH_TIMEOUT(app.backend->hasSweep(), 5000);
        const auto before = app.device.commands().filter(QRegularExpression("^sweep .")).size();
        QVERIFY(!app.backend->applyRange("4.115", "GHz", "3", "GHz"));
        QVERIFY(!app.backend->applyRange("3", "GHz", "3", "GHz"));
        QVERIFY(!app.backend->applyRange("100", "MHz", "100.0005", "MHz"));
        QVERIFY(!app.backend->applyRange("abc", "GHz", "3", "GHz"));
        QVERIFY(!app.backend->applyRange("1", "GHz", "", "GHz"));
        QTest::qWait(400);
        QCOMPARE(app.device.commands().filter(QRegularExpression("^sweep .")).size(), before);
        QVERIFY(!app.backend->rangeCaution("5", "GHz", "6", "GHz").isEmpty());
        QVERIFY(!app.backend->rangeCaution("50", "kHz", "1", "MHz").isEmpty());
        QVERIFY(app.backend->rangeCaution("100", "kHz", "5.3", "GHz").isEmpty());
    }

    void neverDrawsAnOldSweepOnANewRange() {
        App app;
        QTRY_VERIFY_WITH_TIMEOUT(app.backend->hasSweep(), 5000);
        bool mixed = false;
        connect(app.backend.get(), &Backend::sweepChanged, app.backend.get(), [&] {
            const Sweep &s = app.backend->sweep();
            if (s.hz.first() != double(s.range.startHz) || s.hz.last() != double(s.range.stopHz))
                mixed = true;
        });
        app.device.sweepMs = 700;
        QVERIFY(app.backend->applyRange("400", "MHz", "500", "MHz"));
        QTRY_VERIFY_WITH_TIMEOUT(app.backend->outdated(), 3000);
        QVERIFY(app.backend->waitingFor().contains("400"));
        // Nothing measured on the old range is left standing beside the new one.
        for (const char *key : {"peakPower", "peakFrequency", "floor", "sweeptime"})
            QCOMPARE(app.backend->readings()[key].toMap()["number"].toString(), QString("–"));
        auto *plot = qobject_cast<SpectrumPlot *>(app.item("plot"));
        QCOMPARE(plot->pointAt(plot->plotRect().center()), -1);
        QCOMPARE(plot->defAt(plot->plotRect().center() + QPointF(7, 7)), QString("plot"));
        QTRY_VERIFY_WITH_TIMEOUT(!app.backend->outdated(), 4000);
        QCOMPARE(app.backend->sweep().range.startHz, 400000000LL);
        QVERIFY(!mixed);
    }

    void setsTheRbw() {
        App app;
        QTRY_VERIFY_WITH_TIMEOUT(app.backend->hasSweep(), 5000);
        for (const double hz : rbwFilters()) {
            app.backend->setRbw(hz);
            QTRY_COMPARE_WITH_TIMEOUT(app.backend->sweep().rbwHz, hz, 4000);
            QCOMPARE(app.backend->rbwLabel(), frequencyText(hz));
            QCOMPARE(app.backend->messageKind(), QString("good"));
            QCOMPARE(app.backend->rbwIndex(), int(rbwFilters().indexOf(hz)) + 1);
        }
        app.backend->setRbw(0);
        QTRY_COMPARE_WITH_TIMEOUT(app.backend->rbwIndex(), 0, 4000);
        QTRY_VERIFY_WITH_TIMEOUT(app.backend->rbwLabel().contains("Auto") && app.backend->rbwLabel().contains("100"), 4000);
        QVERIFY(app.device.commands().contains("rbw auto"));
        QVERIFY(app.device.commands().contains("rbw 0.2"));
    }

    void followsChangesMadeOnTheTinySA() {
        App app;
        QTRY_VERIFY_WITH_TIMEOUT(app.backend->hasSweep(), 5000);
        app.device.touchRange(433000000, 434000000);
        QTRY_COMPARE_WITH_TIMEOUT(app.backend->sweep().range.startHz, 433000000LL, 5000);
        QTRY_COMPARE(app.item("startInput")->property("hz").toDouble(), 433e6);
        QCOMPARE(app.text("startField"), QString("433"));
    }

    // The imitation marks the first point of every sweep that was not finished.
    static bool torn(const Sweep &sweep) { return !sweep.dbm.isEmpty() && sweep.dbm.first() > -12; }

    void throwsAwaySweepsCutShort() {
        App app;
        app.device.sweepMs = 600;
        int tornSweeps = 0;
        connect(app.backend.get(), &Backend::sweepChanged, app.backend.get(), [&] { tornSweeps += torn(app.backend->sweep()); });
        app.device.touches = 2; // also the very first sweeps, with nothing to compare to
        QTRY_VERIFY_WITH_TIMEOUT(app.backend->hasSweep(), 9000);
        QTest::qWait(900);
        app.device.touches = 3;
        QTRY_COMPARE_WITH_TIMEOUT(app.device.touches.load(), 0, 6000);
        QSignalSpy sweeps(app.backend.get(), &Backend::sweepChanged);
        QTRY_VERIFY_WITH_TIMEOUT(sweeps.size() >= 2, 6000); // and carries on
        QCOMPARE(tornSweeps, 0);
        QVERIFY(app.backend->connected());
    }

    void orderingWhileItSweepsNeverShowsAMixture() {
        App app;
        app.device.sweepMs = 500;
        QTRY_VERIFY_WITH_TIMEOUT(app.backend->hasSweep(), 5000);
        int tornSweeps = 0, mixed = 0;
        connect(app.backend.get(), &Backend::sweepChanged, app.backend.get(), [&] {
            const Sweep &s = app.backend->sweep();
            tornSweeps += torn(s);
            mixed += s.hz.first() != double(s.range.startHz) || s.hz.last() != double(s.range.stopHz);
        });
        for (int i = 0; i < 12; ++i) { // at every moment of a sweep
            QTest::qWait(60 + 70 * i % 530);
            if (i % 3 == 0) app.backend->setRbw(rbwFilters()[5 + i % 4]);
            else if (i % 3 == 1) app.backend->applyRange(QString::number(100 + i), "MHz", QString::number(200 + i), "MHz");
            else app.device.touchRange(300000000 + i, 400000000 + i);
        }
        QVERIFY(app.backend->applyRange("144", "MHz", "148", "MHz"));
        QTRY_COMPARE_WITH_TIMEOUT(app.backend->sweep().range.startHz, 144000000LL, 6000);
        QCOMPARE(tornSweeps, 0);
        QCOMPARE(mixed, 0);
    }

    void aRangeChangedInTheGapBetweenSweepsIsNotMislabeled() {
        App app;
        QTRY_VERIFY_WITH_TIMEOUT(app.backend->hasSweep(), 5000);
        int mislabeled = 0;
        connect(app.backend.get(), &Backend::sweepChanged, app.backend.get(), [&] {
            // The carrier is inside 88 to 108 MHz and far outside 433 to 434.
            const Sweep &s = app.backend->sweep();
            const bool carrier = s.dbm[app.backend->peakPoint()] > -60;
            mislabeled += carrier != (s.range.startHz == 88000000);
        });
        app.device.swapAtResume = true;
        QTRY_COMPARE_WITH_TIMEOUT(app.backend->sweep().range.startHz, 433000000LL, 6000);
        QCOMPARE(mislabeled, 0);
    }

    void followsAnRbwChosenOnTheTinySA() {
        App app;
        QTRY_VERIFY_WITH_TIMEOUT(app.backend->hasSweep(), 5000);
        app.device.touchRbw(300e3);
        QTRY_COMPARE_WITH_TIMEOUT(app.backend->sweep().rbwHz, 300e3, 6000);
        QCOMPARE(app.backend->rbwLabel(), frequencyText(300e3));
        app.device.touchRbw(0); // Auto, which picks 100 kHz for this range
        QTRY_COMPARE_WITH_TIMEOUT(app.backend->rbwIndex(), 0, 6000);
    }

    void holdsStill() {
        App app;
        QTRY_VERIFY_WITH_TIMEOUT(app.backend->hasSweep(), 5000);
        app.backend->toggleHold();
        QTRY_COMPARE_WITH_TIMEOUT(app.backend->status(), QString("Paused"), 3000);
        const auto kept = app.backend->sweep().dbm;
        QTest::qWait(900);
        QCOMPARE(app.backend->sweep().dbm, kept);
        // A new setting is worth one sweep, and then it holds again.
        QVERIFY(app.backend->applyRange("144", "MHz", "148", "MHz"));
        QTRY_COMPARE_WITH_TIMEOUT(app.backend->sweep().range.startHz, 144000000LL, 4000);
        const auto after = app.backend->sweep().dbm;
        QTest::qWait(900);
        QCOMPARE(app.backend->sweep().dbm, after);
        QCOMPARE(app.backend->status(), QString("Paused"));
        app.backend->toggleHold();
        QTRY_VERIFY_WITH_TIMEOUT(app.backend->sweep().dbm != after, 4000);
    }

    void pausingLeavesBothWithTheSameSweep() {
        App app;
        app.device.sweepMs = 700;
        QTRY_VERIFY_WITH_TIMEOUT(app.backend->hasSweep(), 6000);
        for (int i = 0; i < 8; ++i) { // at every moment of a sweep
            QTest::qWait(110 * i);
            if (i == 5) app.device.touches = 1; // and when a touch cuts it short
            app.backend->toggleHold();
            QTRY_COMPARE_WITH_TIMEOUT(app.backend->status(), QString("Paused"), 6000);
            QTest::qWait(150);
            const auto held = app.device.held();
            QCOMPARE(held.size(), 450);
            for (int k = 0; k < 450; ++k)
                QVERIFY2(std::abs(held[k] - app.backend->sweep().dbm[k]) < 0.001, qPrintable(QString("round %1 point %2").arg(i).arg(k)));
            app.backend->toggleHold();
        }
    }

    void leavesTheTinySASweepingOnItsOwn() {
        FakeTinySA device;
        {
            const QString path = device.path();
            Backend backend([path] { return path; }, "/nonexistent/settings.ini");
            backend.start();
            QTRY_VERIFY_WITH_TIMEOUT(backend.hasSweep(), 5000);
            QVERIFY(!device.freeRunning());
        }
        QTRY_VERIFY(device.freeRunning());
        QCOMPARE(device.commands().last(), QString("resume"));
    }

    void waitsWhileTheTinySAIsBusy() {
        App app;
        QTRY_VERIFY_WITH_TIMEOUT(app.backend->hasSweep(), 5000);
        app.device.silent = true;
        QTRY_COMPARE_WITH_TIMEOUT(app.backend->status(), QString("Not answering"), 8000);
        QVERIFY(app.backend->problem().contains("not answering"));
        app.device.silent = false;
        QTRY_VERIFY_WITH_TIMEOUT(app.backend->connected(), 8000);
        QSignalSpy sweeps(app.backend.get(), &Backend::sweepChanged);
        QTRY_VERIFY_WITH_TIMEOUT(sweeps.size() >= 2, 6000);
        QCOMPARE(app.backend->sweep().dbm.size(), 450);
    }

    void keepsARequestMadeWhileTheTinySAIsBusy() {
        App app;
        QTRY_VERIFY_WITH_TIMEOUT(app.backend->hasSweep(), 5000);
        app.device.silent = true;
        QTRY_COMPARE_WITH_TIMEOUT(app.backend->status(), QString("Not answering"), 8000);
        app.device.silent = false;
        app.backend->setRbw(30e3); // refused politely while it is not connected
        QCOMPARE(app.backend->messageKind(), QString("error"));
        QTRY_VERIFY_WITH_TIMEOUT(app.backend->connected(), 8000);
        QVERIFY(app.backend->applyRange("1", "GHz", "2", "GHz"));
        app.device.silent = true;
        QTest::qWait(200);
        app.device.silent = false;
        QTRY_COMPARE_WITH_TIMEOUT(app.backend->sweep().range.startHz, 1000000000LL, 9000);
    }

    void survivesNonsense() {
        App app;
        QTRY_VERIFY_WITH_TIMEOUT(app.backend->hasSweep(), 5000);
        app.device.garbage = true;
        QTest::qWait(2600);
        QCOMPARE(app.backend->sweep().dbm.size(), 450);
        QVERIFY(app.backend->problem().contains("keeps stopping"));
        app.device.garbage = false;
        QTRY_VERIFY_WITH_TIMEOUT(app.backend->problem().isEmpty(), 5000);
    }

    void readsOtherUnitsAsPower() {
        for (const QByteArray &unit : {QByteArray("dBuV"), QByteArray("W")}) {
            App app;
            app.device.setUnit(unit);
            QTRY_VERIFY_WITH_TIMEOUT(app.backend->hasSweep(), 5000);
            QVERIFY2(std::abs(app.backend->sweep().dbm[app.backend->peakPoint()] + 40) < 1, unit.constData());
        }
    }

    void noticesPluggingAndUnplugging() {
        App app(false);
        QTRY_COMPARE(app.backend->status(), QString("Not connected"));
        QVERIFY(app.text("notice").contains("No tinySA found"));
        app.path = app.device.path();
        QTRY_VERIFY_WITH_TIMEOUT(app.backend->hasSweep(), 6000);
        app.path.clear();
        app.device.unplug();
        QTRY_COMPARE_WITH_TIMEOUT(app.backend->status(), QString("Not connected"), 6000);
        QVERIFY(!app.backend->connected());
        QVERIFY(!app.backend->applyRange("1", "GHz", "2", "GHz"));
        QCOMPARE(app.backend->messageKind(), QString("error"));
    }

    void doesNotShareTheTinySA() {
        App app;
        QTRY_VERIFY_WITH_TIMEOUT(app.backend->hasSweep(), 5000);
        const QString path = app.device.path();
        Backend second([path] { return path; }, "/nonexistent/settings.ini");
        second.start();
        QTRY_COMPARE_WITH_TIMEOUT(second.status(), QString("Not available"), 4000);
        QVERIFY(second.problem().contains("Another program"));
        QVERIFY(app.backend->connected());
    }

    // The power axis ---------------------------------------------------------

    void fitsTheAxisToTheTrace() {
        App app;
        app.device.carrierDbm = -12;
        QTRY_VERIFY_WITH_TIMEOUT(app.backend->hasSweep(), 5000);
        QVERIFY(app.backend->axisTop() >= -12 && app.backend->axisTop() <= 10);
        for (const double v : app.backend->sweep().dbm)
            QVERIFY(v > app.backend->axisBottom() && v < app.backend->axisTop());
        QVERIFY(app.backend->axisTop() - app.backend->axisBottom() >= 50);
        const QString minus(QChar(0x2212));
        QCOMPARE(app.backend->setAxis(minus + "20", minus + "120"), QString());
        QVERIFY(!app.backend->axisAuto());
        QCOMPARE(app.backend->axisTop(), -20.0);
        QCOMPARE(app.backend->axisBottom(), -120.0);
        for (const auto &bad : {QStringList{"-120", "-20"}, {"x", "-20"}, {"", ""}, {"-20", "-20"}, {"500", "-20"}})
            QVERIFY(!app.backend->setAxis(bad[0], bad[1]).isEmpty());
        QCOMPARE(app.backend->axisTop(), -20.0);
        QTest::qWait(700);
        QCOMPARE(app.backend->axisTop(), -20.0); // held still
        app.backend->fitAxis();
        QVERIFY(app.backend->axisAuto());
        QVERIFY(app.backend->axisTop() > -12);
    }

    // Definitions ------------------------------------------------------------

    void everyDefinitionIsComplete() {
        App app(false);
        for (const auto &key : app.backend->definedKeys()) {
            const auto entry = app.backend->describe(key);
            QVERIFY2(!entry["term"].toString().isEmpty(), qPrintable(key));
            const QString text = entry["text"].toString();
            QVERIFY2(text.size() >= 20 && text.endsWith('.'), qPrintable(key));
        }
    }

    void everyKeyInTheCodeHasADefinition() {
        App app(false);
        const auto known = app.backend->definedKeys();
        static const QRegularExpression inQml("(?:\\bdef|endDef): *(?:[^\\x22\\n]*\\? *)?\\x22([a-z.A-Z]+)\\x22(?: *: *\\x22([a-z.A-Z]+)\\x22)?");
        static const QRegularExpression inHelp("\\x22(help\\.[a-z]+)\\x22");
        int found = 0;
        for (const auto &file : QDir(":/").entryInfoList({"*.qml"})) {
            QFile f(file.filePath());
            QVERIFY(f.open(QIODevice::ReadOnly));
            const QString source = QString::fromUtf8(f.readAll());
            for (const auto &form : {inQml, inHelp}) {
                auto it = form.globalMatch(source);
                while (it.hasNext()) {
                    const auto m = it.next();
                    for (int i = 1; i <= m.lastCapturedIndex(); ++i) {
                        const QString key = m.captured(i);
                        if (key.isEmpty() || key.endsWith('.'))
                            continue;
                        ++found;
                        QVERIFY2(known.contains(key), qPrintable(file.fileName() + ": " + key));
                    }
                }
            }
        }
        QVERIFY2(found > 60, qPrintable(QString::number(found)));
        for (const char *key : {"trace", "peak", "floor", "grid.power", "grid.frequency", "plot", "plot.above", "plot.below", "xaxis",
                                "yaxis", "unit.dBm", "unit.GHz", "unit.MHz", "unit.kHz", "unit.Hz", "rbw.auto", "rbw.option", "point"})
            QVERIFY2(known.contains(key), key);
    }

    void everyPlaceHasADefinition_data() {
        QTest::addColumn<QSize>("size");
        QTest::addColumn<QString>("scene");
        for (const QSize size : {QSize(1256, 664), QSize(1200, 700), QSize(620, 664), QSize(560, 420), QSize(1256, 430), QSize(1900, 1040), QSize(621, 328), QSize(306, 670), QSize(420, 500)})
            for (const char *scene : {"sweeping", "table", "help", "rbw list", "unit list", "waiting", "unplugged", "wrong range", "saved", "auto", "auto wrong", "auto running", "auto unplugged", "auto list", "quit"})
                QTest::addRow("%s at %dx%d", scene, size.width(), size.height()) << size << scene;
    }
    void everyPlaceHasADefinition() {
        QFETCH(QSize, size);
        QFETCH(QString, scene);
        const bool unplugged = scene.endsWith("unplugged");
        App app(!unplugged);
        QVERIFY(app.window);
        app.window->resize(size);
        if (!unplugged)
            QTRY_VERIFY_WITH_TIMEOUT(app.backend->hasSweep(), 5000);
        if (scene == "table") app.window->setProperty("tableVisible", true);
        if (scene == "help") app.window->setProperty("helpVisible", true);
        if (scene == "rbw list") QTest::keyClick(app.window, Qt::Key_R);
        if (scene == "unit list") app.click("stopUnit");
        if (scene == "wrong range") {
            QTest::keyClick(app.window, Qt::Key_S);
            app.type("999G");
        }
        if (scene.startsWith("auto")) app.window->setProperty("autoVisible", true);
        if (scene == "auto wrong") app.item("auto.nameField")->setProperty("text", "a/b");
        if (scene == "auto list") app.item("auto.rbwChoice")->property("popup").value<QObject *>()->setProperty("visible", true);
        if (scene == "auto running" || scene == "quit") QVERIFY(app.autoSave("sweep", "", scene == "quit"));
        if (scene == "quit") QTest::keyClick(app.window, Qt::Key_Q);
        if (scene == "saved") {
            app.backend->saveCsv();
            app.picker->choose(app.home.filePath("sweep.csv"));
        }
        if (scene == "waiting") {
            app.device.sweepMs = 20000;
            QVERIFY(app.backend->applyRange("3", "GHz", "4.115", "GHz"));
            QTRY_VERIFY_WITH_TIMEOUT(app.backend->outdated(), 3000);
        }
        QTest::qWait(250);
        const QString gap = undefinedPlace(app);
        QVERIFY2(gap.isEmpty(), qPrintable(gap));
        QVERIFY2(app.warnings.isEmpty(), qPrintable(app.warnings.join('\n')));
    }

    void everythingDrawnCanBePointedAt() {
        App app;
        app.window->resize(1256, 664);
        QTRY_VERIFY_WITH_TIMEOUT(app.backend->hasSweep(), 5000);
        app.window->setProperty("tableVisible", true);
        QTest::qWait(300);
        const auto keys = keysOnScreen(app, 2);
        for (const char *key : {"device", "status", "hint", "auto.button", "table.button", "save", "pause", "help.button", "header", "settings", "start", "stop",
                                "unit.MHz", "unit.kHz", "unit.dBm", "unit.dB", "unit.s", "unit.V", "setrange", "rbw", "axis", "axis.auto",
                                "axis.top", "axis.bottom", "message", "plot", "trace", "peak", "floor", "grid.power", "grid.frequency",
                                "plot.above", "plot.below", "xaxis", "yaxis", "table", "table.number", "table.frequency", "table.power",
                                "point", "readings.panel", "peak.power", "peak.frequency", "center", "span", "points", "spacing",
                                "readings", "sweeptime", "attenuation", "battery"})
            if (!(QString(key) == "plot" && keys.contains("plot.above")))
                QVERIFY2(keys.contains(key), key);
        app.window->setProperty("helpVisible", true);
        QTest::qWait(60);
        const auto help = keysOnScreen(app, 3);
        for (const char *key : {"help", "help.space", "help.save", "help.f", "help.s", "help.e", "help.r", "help.a", "help.t", "help.d", "help.help", "help.q"})
            QVERIFY2(help.contains(key), key);
        app.window->setProperty("helpVisible", false);
        QTest::keyClick(app.window, Qt::Key_R);
        QTest::qWait(300);
        const auto list = keysOnScreen(app, 3);
        for (const char *key : {"rbw.auto", "rbw.option", "rbw.time"})
            QVERIFY2(list.contains(key), key);
    }

    void pointingShowsTheDefinition() {
        App app;
        QTRY_VERIFY_WITH_TIMEOUT(app.backend->hasSweep(), 5000);
        auto *card = app.item("card");
        QVERIFY(card);
        struct Case { const char *item, *term; };
        for (const Case &c : {Case{"startField", "Start frequency"}, Case{"stopField", "Stop frequency"}, Case{"startUnit", "MHz (megahertz)"},
                              Case{"setButton", "Set range"}, Case{"rbwChoice", "Resolution bandwidth (RBW)"}, Case{"autoButton", "Auto scale"},
                              Case{"topField", "Top of the power axis"}, Case{"bottomField", "Bottom of the power axis"},
                              Case{"pauseButton", "Pause and Resume"}, Case{"saveButton", "Save CSV"}, Case{"tableButton", "Table"}, Case{"helpButton", "Shortcuts"},
                              Case{"statusText", "Status"}, Case{"definitionsButton", "Definitions"}}) {
            QVERIFY2(app.item(c.item), c.item);
            app.hover(app.center(c.item));
            QTRY_COMPARE_WITH_TIMEOUT(app.text("cardTerm"), QString(c.term), 1500);
            QVERIFY2(card->isVisible(), c.item);
            QVERIFY(app.text("cardText").size() > 20);
            // Inside the window, and not over what it explains.
            const QRectF at = card->mapRectToScene(QRectF(0, 0, card->width(), card->height()));
            QVERIFY(QRectF(0, 0, app.window->width(), app.window->height()).contains(at));
            QVERIFY2(!at.contains(app.center(c.item)), c.item);
        }
    }

    void theCardNeverCoversThePointerOrLeavesTheWindow() {
        for (const QSize size : {QSize(1256, 664), QSize(620, 664), QSize(560, 420), QSize(306, 670)}) {
            App app;
            app.window->resize(size);
            QTRY_VERIFY_WITH_TIMEOUT(app.backend->hasSweep(), 5000);
            app.window->setProperty("tableVisible", size.width() > 540);
            QTest::qWait(200);
            app.hover({5, 5});
            QTRY_VERIFY(app.guide->shown());
            auto *card = app.item("card");
            for (int y = 3; y < size.height(); y += 23)
                for (int x = 3; x < size.width(); x += 29) {
                    app.hover(QPointF(x, y));
                    if (!app.guide->shown()) continue;
                    const QRectF at = card->mapRectToScene(QRectF(0, 0, card->width(), card->height()));
                    QVERIFY2(!at.contains(QPointF(x, y)), qPrintable(QString("%1,%2 %3").arg(x).arg(y).arg(app.guide->key())));
                    QVERIFY2(at.left() >= 0 && at.top() >= 0 && at.right() <= size.width() && at.bottom() <= size.height(),
                             qPrintable(QString("%1,%2 %3").arg(x).arg(y).arg(app.guide->key())));
                }
        }
    }

    void thePlotExplainsWhatIsUnderThePointer() {
        App app;
        QTRY_VERIFY_WITH_TIMEOUT(app.backend->hasSweep(), 5000);
        app.backend->toggleHold();
        QTRY_COMPARE_WITH_TIMEOUT(app.backend->status(), QString("Paused"), 3000);
        auto *plot = qobject_cast<SpectrumPlot *>(app.item("plot"));
        QVERIFY(plot);
        QTest::qWait(100);
        const int peak = app.backend->peakPoint();
        QCOMPARE(plot->defAt(plot->placeOf(peak) - QPointF(0, 10)), QString("peak"));
        for (const int point : {20, 100, 250, 400, 449}) {
            const QPointF p = plot->placeOf(point);
            QCOMPARE(plot->pointAt(p), point);
            QCOMPARE(plot->defAt(p), QString("trace"));
            app.hover(plot->mapToScene(p));
            QTRY_COMPARE_WITH_TIMEOUT(app.text("cardTerm"), QString("Trace"), 1500);
            const QString now = app.text("cardNow");
            QVERIFY2(now.contains(QString("point %1 of 450").arg(point + 1)), qPrintable(now));
            QVERIFY2(now.contains(powerText(app.backend->sweep().dbm[point])), qPrintable(now));
            QVERIFY2(now.contains(pointText(app.backend->sweep().hz[point], app.backend->sweep().range)), qPrintable(now));
        }
        const QRectF area = plot->plotRect();
        QCOMPARE(plot->defAt({area.left() - 20, area.center().y()}), QString("yaxis"));
        QCOMPARE(plot->defAt({area.center().x() - 80, area.bottom() + 14}), QString("xaxis"));
        QVERIFY(plot->defAt({area.left() + 8, area.top() + 8}).startsWith("plot.above"));
        QCOMPARE(plot->pointAt({area.left() - 40, area.center().y()}), -1);
        QCOMPARE(plot->pointAt({area.left(), area.center().y()}), 0);
        QCOMPARE(plot->pointAt({area.right(), area.center().y()}), 449);
    }

    void theCardMakesWayForTheListAndTheListFitsTheWindow() {
        for (const QSize size : {QSize(1256, 664), QSize(621, 328), QSize(560, 420)}) {
            App app;
            app.window->resize(size);
            QTRY_VERIFY_WITH_TIMEOUT(app.backend->hasSweep(), 5000);
            app.hover(app.center("rbwChoice"));
            QTRY_VERIFY_WITH_TIMEOUT(app.guide->shown(), 2000);
            QTest::keyClick(app.window, Qt::Key_R);
            QVERIFY(!app.guide->shown());
            auto *popup = app.item("rbwChoice")->property("popup").value<QObject *>();
            QTRY_VERIFY(popup->property("opened").toBool());
            QTest::qWait(250);
            auto *content = qvariant_cast<QQuickItem *>(popup->property("contentItem"));
            QVERIFY(content);
            const QRectF at = content->mapRectToScene(QRectF(0, 0, content->width(), content->height()));
            QVERIFY2(QRectF(QPointF(0, 0), QSizeF(size)).contains(at), qPrintable(QString("%1x%2").arg(size.width()).arg(size.height())));
            QVERIFY(!app.guide->shown());
            QTest::keyClick(app.window, Qt::Key_Escape);
            // The list of shortcuts fits too.
            QTest::keyClick(app.window, Qt::Key_Question, Qt::ShiftModifier);
            QTest::qWait(60);
            const auto keys = keysOnScreen(app, 3);
            for (const char *key : {"help.space", "help.q"})
                QVERIFY2(keys.contains(key), key);
            QVERIFY(undefinedPlace(app).isEmpty());
        }
    }

    void definitionsCanBeTurnedOff() {
        App app;
        QTRY_VERIFY_WITH_TIMEOUT(app.backend->hasSweep(), 5000);
        app.hover(app.center("rbwChoice"));
        QTRY_VERIFY(app.guide->shown());
        QTest::keyClick(app.window, Qt::Key_D);
        QVERIFY(!app.guide->enabled());
        app.hover(app.center("startField"));
        QTest::qWait(400);
        QVERIFY(!app.guide->shown());
        QTest::keyClick(app.window, Qt::Key_D);
        app.hover(app.center("stopField"));
        QTRY_VERIFY(app.guide->shown());
    }

    // The window -------------------------------------------------------------

    void typingARangeSetsIt() {
        App app;
        QTRY_VERIFY_WITH_TIMEOUT(app.backend->hasSweep(), 5000);
        QTest::keyClick(app.window, Qt::Key_S);
        app.type("3.0G");
        QVERIFY(app.item("startInput")->property("edited").toBool());
        QVERIFY(app.text("messageText").contains("must be below")); // 3 GHz is above the present stop
        QTest::keyClick(app.window, Qt::Key_Return);
        QCOMPARE(app.device.commands().filter(QRegularExpression("^sweep .")).size(), 0);
        app.click("stopField");
        app.type("4.115G");
        QVERIFY(!app.text("messageText").contains("must be below"));
        QTest::keyClick(app.window, Qt::Key_Return);
        QTRY_COMPARE_WITH_TIMEOUT(app.backend->sweep().range.stopHz, 4115000000LL, 5000);
        QCOMPARE(app.backend->sweep().range.startHz, 3000000000LL);
        QTRY_COMPARE(app.text("startField"), QString("3"));
        QTRY_COMPARE(app.text("stopField"), QString("4.115"));
        QVERIFY(!app.item("startInput")->property("edited").toBool());
    }

    void theUnitListSetsTheUnit() {
        App app;
        QTRY_VERIFY_WITH_TIMEOUT(app.backend->hasSweep(), 5000);
        app.click("stopField");
        app.type("2");
        app.click("stopUnit");
        QTRY_VERIFY(app.item("stopUnit")->property("popup").value<QObject *>()->property("opened").toBool());
        QTest::keyClick(app.window, Qt::Key_Up);
        QTest::keyClick(app.window, Qt::Key_Return);
        QTRY_COMPARE(app.item("stopUnit")->property("currentText").toString(), QString("GHz"));
        app.click("setButton");
        QTRY_COMPARE_WITH_TIMEOUT(app.backend->sweep().range.stopHz, 2000000000LL, 5000);
    }

    void pickingAnRbwSetsIt() {
        App app;
        app.window->resize(1256, 664);
        QTRY_VERIFY_WITH_TIMEOUT(app.backend->hasSweep(), 5000);
        app.click("rbwChoice");
        auto *popup = app.item("rbwChoice")->property("popup").value<QObject *>();
        QTRY_VERIFY(popup->property("opened").toBool());
        QTest::keyClick(app.window, Qt::Key_Up);
        QTest::keyClick(app.window, Qt::Key_Return);
        QTRY_COMPARE_WITH_TIMEOUT(app.backend->sweep().rbwHz, 30e3, 5000);
        QVERIFY(app.device.commands().contains("rbw 30"));
        // By mouse: the last row is the widest filter.
        QTest::keyClick(app.window, Qt::Key_R);
        QTRY_VERIFY(popup->property("opened").toBool());
        QTest::qWait(250);
        QPointF row(-1, -1);
        for (int y = 0; y < app.window->height() && row.x() < 0; y += 4)
            for (int x = 0; x < app.window->width(); x += 8) {
                const auto hit = app.guide->hitAt({double(x), double(y)});
                if (hit.key == "rbw.option" && hit.arg.toDouble() == 850e3) { row = {double(x + 4), double(y + 4)}; break; }
            }
        QVERIFY(row.x() > 0);
        QTest::mouseClick(app.window, Qt::LeftButton, {}, row.toPoint());
        QTRY_COMPARE_WITH_TIMEOUT(app.backend->sweep().rbwHz, 850e3, 5000);
    }

    void lettersTypedInABoxAreNotShortcuts() {
        App app;
        QTRY_VERIFY_WITH_TIMEOUT(app.backend->hasSweep(), 5000);
        QTest::keyClick(app.window, Qt::Key_S);
        app.type("tdqa 88 M");
        QVERIFY(app.window->isVisible());
        QVERIFY(!app.window->property("tableVisible").toBool());
        QVERIFY(app.guide->enabled());
        QVERIFY(!app.backend->held());
        QTest::keyClick(app.window, Qt::Key_Escape);
        QCOMPARE(app.text("startField"), QString("88"));
        QVERIFY(!app.item("startInput")->property("edited").toBool());
        QTest::keyClick(app.window, Qt::Key_T);
        QVERIFY(app.window->property("tableVisible").toBool());
        QTest::keyClick(app.window, Qt::Key_Space);
        QVERIFY(app.backend->held());
        QTest::keyClick(app.window, Qt::Key_Question, Qt::ShiftModifier);
        QVERIFY(app.window->property("helpVisible").toBool());
        QTest::keyClick(app.window, Qt::Key_Escape);
        QVERIFY(!app.window->property("helpVisible").toBool());
    }

    void aSweepDoesNotOverwriteWhatIsBeingTyped() {
        App app;
        QTRY_VERIFY_WITH_TIMEOUT(app.backend->hasSweep(), 5000);
        QTest::keyClick(app.window, Qt::Key_S);
        app.type("90");
        app.device.touchRange(433000000, 434000000);
        QTRY_COMPARE_WITH_TIMEOUT(app.backend->sweep().range.startHz, 433000000LL, 5000);
        QCOMPARE(app.text("startField"), QString("90"));
        QCOMPARE(app.text("stopField"), QString("434"));
    }

    void nothingOverlapsInTheTitleBar() {
        for (const int width : {306, 359, 360, 420, 579, 580, 621, 699, 700, 899, 900, 1039, 1040, 1256})
        for (const int ms : {260, 6000}) for (const bool saving : {false, true}) {
            App app;
            app.window->resize(width, 670);
            QTRY_VERIFY_WITH_TIMEOUT(app.backend->hasSweep(), 5000);
            if (saving)
                QVERIFY(app.autoSave("sweep", "", true, ms > 1000 ? "3" : "88", ms > 1000 ? "GHz" : "MHz",
                                     ms > 1000 ? "4.115" : "108", ms > 1000 ? "GHz" : "MHz", 100e3));
            app.device.sweepMs = ms;
            if (ms > 1000 && !saving) { // a range this wide is expected to take long
                QVERIFY(app.backend->applyRange("3", "GHz", "4.115", "GHz"));
            }
            if (ms > 1000)
                QTRY_VERIFY_WITH_TIMEOUT(app.backend->showProgress(), 4000);
            QTest::qWait(60);
            QList<QPair<QString, QRectF>> taken;
            for (const char *name : {"statusText", "autoSaveButton", "definitionsButton", "tableButton", "saveButton", "pauseButton", "helpButton"}) {
                auto *i = app.item(name);
                if (!i->isVisible())
                    continue;
                const QRectF at = i->mapRectToScene(QRectF(0, 0, i->width(), i->height()));
                QVERIFY2(at.left() >= 0 && at.right() <= width, qPrintable(QString("%1 at %2").arg(name).arg(width)));
                for (const auto &other : taken)
                    QVERIFY2(!at.intersects(other.second), qPrintable(QString("%1 on %2 at %3").arg(name, other.first).arg(width)));
                taken.append({name, at});
            }
            QVERIFY2(taken.size() >= 6, qPrintable(QString::number(width)));
            // The progress of a slow sweep can always be seen and pointed at.
            if (ms > 1000) {
                bool found = false;
                for (int x = 1; x < width && !found; x += 3)
                    for (int y = 1; y < 90 && !found; y += 2)
                        found = app.guide->hitAt({double(x), double(y)}).key == "progress";
                QVERIFY2(found, qPrintable(QString("progress at %1").arg(width)));
            }
        }
    }

    void theCardFollowsWhatAppearsUnderAStillPointer() {
        App app;
        QTRY_VERIFY_WITH_TIMEOUT(app.backend->hasSweep(), 5000);
        auto *plot = app.item("plot");
        app.hover(plot->mapToScene({plot->width() / 2, plot->height() * 0.36}));
        QTRY_VERIFY(app.guide->shown());
        QVERIFY(app.guide->key() != "plot.problem");
        app.path.clear();
        app.device.unplug();
        QTRY_COMPARE_WITH_TIMEOUT(app.guide->key(), QString("plot.problem"), 6000);
    }

    // Saving -----------------------------------------------------------------

    void writesPairsOfFrequencyAndPower() {
        QCOMPARE(csvText({88000000, 88044543, 88089086}, {-88.5625, std::nan(""), 3}),
                 QByteArray("frequency(Hz),power(dBm)\n88000000,-88.5625\n88044543,\n88089086,3\n"));
        QCOMPARE(csvText({4115000000.0}, {-100}), QByteArray("frequency(Hz),power(dBm)\n4115000000,-100\n"));
        QCOMPARE(csvText({}, {}), QByteArray("frequency(Hz),power(dBm)\n"));
        // Every step the tinySA can report survives exactly, in any language.
        const QLocale before;
        QLocale::setDefault(QLocale(QLocale::German));
        QVector<double> hz, dbm;
        for (int i = -174 * 32; i <= 20 * 32; ++i) {
            hz << 1e6 + i;
            dbm << i / 32.0;
        }
        const auto lines = csvText(hz, dbm).split('\n');
        QLocale::setDefault(before);
        for (int i = 0; i < dbm.size(); ++i) {
            const auto fields = lines[i + 1].split(',');
            QCOMPARE(fields.size(), 2);
            QCOMPARE(fields[0].toLongLong(), qint64(hz[i]));
            QCOMPARE(fields[1].toDouble(), dbm[i]);
        }
    }

    void namesTheFileAfterWhatWasMeasured() {
        const QDateTime when(QDate(2026, 11, 30), QTime(14, 5, 33));
        QCOMPARE(csvName({3000000000, 4115000000, 450}, 600e3, when), QString("2026-11-30_14-05-33_3GHz-4.115GHz_rbw-600kHz.csv"));
        QCOMPARE(csvName({100000, 800000000, 450}, 200, when), QString("2026-11-30_14-05-33_100kHz-800MHz_rbw-200Hz.csv"));
    }

    void savesTheSweepThatWasOnTheScreen() {
        App app;
        QTRY_VERIFY_WITH_TIMEOUT(app.backend->hasSweep(), 5000);
        QVERIFY(app.backend->applyRange("3", "GHz", "4.115", "GHz"));
        QTRY_COMPARE_WITH_TIMEOUT(app.backend->sweep().range.startHz, 3000000000LL, 5000);
        app.click("saveButton");
        QCOMPARE(app.picker->asked.size(), 1);
        // The button is pressed, and then the dialog stays open while sweeps
        // and even the range go on changing.
        app.backend->toggleHold();
        QTRY_COMPARE_WITH_TIMEOUT(app.backend->status(), QString("Paused"), 3000);
        app.click("saveButton");
        QCOMPARE(app.picker->asked.size(), 2);
        const Sweep shown = app.backend->sweep();
        QCOMPARE(QFileInfo(app.picker->asked.last()).fileName(), csvName(shown.range, shown.rbwHz, shown.when));
        QVERIFY(std::abs(shown.when.msecsTo(QDateTime::currentDateTime())) < 10000);
        app.backend->toggleHold();
        QVERIFY(app.backend->applyRange("88", "MHz", "108", "MHz"));
        QTRY_COMPARE_WITH_TIMEOUT(app.backend->sweep().range.startHz, 88000000LL, 5000);
        QVERIFY(app.backend->sweep().dbm != shown.dbm);

        const QString path = app.home.filePath("out.csv");
        app.picker->choose(path);
        const Saved saved = readCsv(path);
        QVERIFY(saved.ok);
        QCOMPARE(saved.header, QByteArray("frequency(Hz),power(dBm)"));
        QCOMPARE(saved.hz.size(), 450);
        QCOMPARE(saved.hz, shown.hz);
        QCOMPARE(saved.hz.first(), 3e9);
        QCOMPARE(saved.hz.last(), 4.115e9);
        QVERIFY(std::is_sorted(saved.hz.begin(), saved.hz.end()));
        for (int i = 0; i < 450; ++i)
            QVERIFY(std::abs(saved.dbm[i] - shown.dbm[i]) <= 0.000005);
        QCOMPARE(app.backend->messageKind(), QString("good"));
        QVERIFY(app.backend->message().contains("Saved 450 points to out.csv"));
        QCOMPARE(QDir(app.home.path()).entryList(QDir::Files), (QStringList{"out.csv", "settings.ini"})); // nothing left beside it
    }

    void savesFromTheKeyboardEvenWhileTyping() {
        App app;
        QTRY_VERIFY_WITH_TIMEOUT(app.backend->hasSweep(), 5000);
        QTest::keyClick(app.window, Qt::Key_S, Qt::ControlModifier);
        QCOMPARE(app.picker->asked.size(), 1);
        QTest::keyClick(app.window, Qt::Key_S); // S alone is still the start box
        app.type("90");
        QTest::keyClick(app.window, Qt::Key_S, Qt::ControlModifier);
        QCOMPARE(app.picker->asked.size(), 2);
        QCOMPARE(app.text("startField"), QString("90"));
    }

    void cancelingSavesNothing() {
        App app;
        QTRY_VERIFY_WITH_TIMEOUT(app.backend->hasSweep(), 5000);
        app.backend->saveCsv();
        app.picker->cancel();
        QVERIFY(QDir(app.home.path()).entryList(QDir::Files).isEmpty());
        QVERIFY(app.backend->message().isEmpty());
        app.picker->fail("The save dialog did not open: because.");
        QCOMPARE(app.backend->messageKind(), QString("error"));
        QCOMPARE(app.backend->message(), QString("The save dialog did not open: because."));
    }

    void savesOnlyAFinishedSweepOfTheseSettings() {
        App app(false);
        QTest::qWait(100);
        QVERIFY(!app.backend->canSave());
        QVERIFY(!app.item("saveButton")->isEnabled());
        app.backend->saveCsv();
        QCOMPARE(app.picker->asked.size(), 0);
        QCOMPARE(app.backend->messageKind(), QString("error"));
        QVERIFY(app.backend->describe("save")["now"].toString().contains("no finished sweep"));

        app.path = app.device.path();
        QTRY_VERIFY_WITH_TIMEOUT(app.backend->hasSweep(), 6000);
        QVERIFY(app.item("saveButton")->isEnabled());
        QVERIFY(app.backend->describe("save")["now"].toString().contains("450 points"));
        app.device.sweepMs = 900;
        QVERIFY(app.backend->applyRange("400", "MHz", "500", "MHz"));
        QTRY_VERIFY_WITH_TIMEOUT(app.backend->outdated(), 3000);
        QVERIFY(!app.item("saveButton")->isEnabled());
        app.backend->saveCsv();
        QCOMPARE(app.picker->asked.size(), 0);
        QTRY_VERIFY_WITH_TIMEOUT(app.backend->canSave(), 5000);

        // Unplugging does not take away what is on the screen.
        app.path.clear();
        app.device.unplug();
        QTRY_VERIFY_WITH_TIMEOUT(!app.backend->connected(), 6000);
        QVERIFY(app.item("saveButton")->isEnabled());
        app.click("saveButton");
        QCOMPARE(app.picker->asked.size(), 1);
        app.picker->choose(app.home.filePath("last.csv"));
        QCOMPARE(readCsv(app.home.filePath("last.csv")).hz.first(), 400e6);
    }

    void remembersTheFolder() {
        App app;
        QTRY_VERIFY_WITH_TIMEOUT(app.backend->hasSweep(), 5000);
        QVERIFY(QDir(app.home.path()).mkdir("captures"));
        app.backend->saveCsv();
        const QString first = QFileInfo(app.picker->asked.last()).absolutePath();
        QVERIFY(QFileInfo(first).isDir());
        app.picker->choose(app.home.filePath("captures/a.csv"));
        app.backend->saveCsv();
        QCOMPARE(QFileInfo(app.picker->asked.last()).absolutePath(), app.home.filePath("captures"));
        // A folder that has gone since is not offered.
        QVERIFY(QDir(app.home.filePath("captures")).removeRecursively());
        app.backend->saveCsv();
        QCOMPARE(QFileInfo(app.picker->asked.last()).absolutePath(), first);
    }

    void replacesAFileWholeOrNotAtAll() {
        App app;
        QTRY_VERIFY_WITH_TIMEOUT(app.backend->hasSweep(), 5000);
        const QString path = app.home.filePath("keep.csv");
        const auto put = [&](const QByteArray &text) {
            QFile f(path);
            return f.open(QIODevice::WriteOnly) && f.write(text) == text.size();
        };
        const auto get = [&] {
            QFile f(path);
            return f.open(QIODevice::ReadOnly) ? f.readAll() : QByteArray();
        };
        QVERIFY(put("mine"));
        QVERIFY(QDir(app.home.path()).mkdir("locked"));
        QVERIFY(QFile::setPermissions(app.home.filePath("locked"), QFile::ReadOwner | QFile::ExeOwner));
        app.backend->saveCsv();
        app.picker->choose(app.home.filePath("locked/a.csv"));
        QCOMPARE(app.backend->messageKind(), QString("error"));
        QVERIFY(app.backend->message().startsWith("The file was not saved"));
        app.picker->choose(app.home.filePath("missing/a.csv"));
        QCOMPARE(app.backend->messageKind(), QString("error"));
        QVERIFY(QFile::setPermissions(app.home.filePath("locked"), QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner));
        QVERIFY(QDir(app.home.filePath("locked")).isEmpty());
        // A full disk, as far as a program can tell: no file may grow.
        QCOMPARE(get(), QByteArray("mine"));
        app.picker->choose(path); // the dialog has asked about replacing it
        QCOMPARE(readCsv(path).hz.size(), 450);
    }

    void givesANameWithoutAnEndingOne() {
        App app;
        QTRY_VERIFY_WITH_TIMEOUT(app.backend->hasSweep(), 5000);
        app.backend->saveCsv();
        app.picker->choose(app.home.filePath("plain"));
        QVERIFY(QFile::exists(app.home.filePath("plain.csv")));
        QVERIFY(!QFile::exists(app.home.filePath("plain")));
        // But never over a file the dialog did not ask about.
        QFile other(app.home.filePath("plain.csv"));
        QVERIFY(other.open(QIODevice::WriteOnly));
        other.write("mine");
        other.close();
        app.picker->choose(app.home.filePath("plain"));
        QVERIFY(QFile::exists(app.home.filePath("plain")));
        QVERIFY(other.open(QIODevice::ReadOnly));
        QCOMPARE(other.readAll(), QByteArray("mine"));
        app.picker->choose(app.home.filePath("as typed.txt"));
        QVERIFY(QFile::exists(app.home.filePath("as typed.txt")));
    }

    // Auto save --------------------------------------------------------------

    void namesAndFoldersAreChecked() {
        QCOMPARE(AutoSave::cleanName("  test.csv "), QString("test"));
        QCOMPARE(AutoSave::cleanName("test.CSV"), QString("test"));
        QCOMPARE(AutoSave::cleanName("my sweep 2.4"), QString("my sweep 2.4"));
        for (const char *good : {"sweep", "my sweep 2.4", "a_1", "é", "[x]*(1)+"})
            QVERIFY2(AutoSave::nameProblem(good).isEmpty(), good);
        for (const char *bad : {"", "a/b", "/", ".hidden", "a\nb", "a\tb"})
            QVERIFY2(!AutoSave::nameProblem(bad).isEmpty(), bad);
        QVERIFY(!AutoSave::nameProblem(QString(300, 'x')).isEmpty());
        QVERIFY(AutoSave::nameProblem(QString(240, 'x')).isEmpty());
        QCOMPARE(AutoSave::cleanFolder(" ~/x/ "), QDir::homePath() + "/x");
        QCOMPARE(AutoSave::cleanFolder("~"), QDir::homePath());
        QCOMPARE(AutoSave::cleanFolder("/tmp//a/../b"), QString("/tmp/b"));
        QTemporaryDir dir;
        QVERIFY(AutoSave::folderProblem(dir.path()).isEmpty());
        QVERIFY(!AutoSave::folderProblem("").isEmpty());
        QVERIFY(!AutoSave::folderProblem("captures").isEmpty());
        QVERIFY(!AutoSave::folderProblem(dir.filePath("missing")).isEmpty());
        QFile file(dir.filePath("file"));
        QVERIFY(file.open(QIODevice::WriteOnly));
        QVERIFY(!AutoSave::folderProblem(dir.filePath("file")).isEmpty());
        QVERIFY(!AutoSave::folderProblem("/proc").isEmpty());
        QCOMPARE(shortPath(QDir::homePath() + "/a"), QString("~/a"));
        QCOMPARE(shortPath(QDir::homePath() + "x/a"), QDir::homePath() + "x/a");
    }

    void numbersGoOnAfterTheHighest() {
        QTemporaryDir dir;
        const auto touch = [&](const QString &name) { QFile f(dir.filePath(name)); return f.open(QIODevice::WriteOnly); };
        QCOMPARE(AutoSave::nextNumber(dir.path(), "a"), 1);
        for (const char *other : {"a.csv", "a_.csv", "a_x.csv", "a_2.txt", "b_7.csv", "a_b_9.csv", "xa_8.csv", "a_3.csv.bak", "a_1234567890123.csv"})
            QVERIFY(touch(other));
        QCOMPARE(AutoSave::nextNumber(dir.path(), "a"), 1);
        QVERIFY(touch("a_1.csv") && touch("a_2.csv"));
        QCOMPARE(AutoSave::nextNumber(dir.path(), "a"), 3);
        QVERIFY(touch("a_10.csv")); // as a number, not as text
        QCOMPARE(AutoSave::nextNumber(dir.path(), "a"), 11);
        QVERIFY(QDir(dir.path()).mkdir("a_12.csv")); // even if it is a folder
        QCOMPARE(AutoSave::nextNumber(dir.path(), "a"), 13);
        QCOMPARE(AutoSave::nextNumber(dir.path(), "a_b"), 10);
        QVERIFY(touch("x.y*_4.csv"));
        QCOMPARE(AutoSave::nextNumber(dir.path(), "x.y*"), 5); // a name is not a pattern
        QCOMPARE(AutoSave::nextNumber(dir.path(), "xAy*"), 1);
    }

    void numbersGoOnForEveryName() {
        QTemporaryDir dir;
        const auto touch = [&](const QString &name) { QFile f(dir.filePath(name)); return f.open(QIODevice::WriteOnly); };
        for (const char *name : {"0_5GHz-0_75GHz_1.csv", "0_5GHz-0_75GHz_11.csv", "0_75GHz-1GHz_3.csv", "0_75GHz-1GHz.csv", "0_75-1GHz_9.csv",
                                 "0_5GHz-0_75GHz_x.csv", "1GHz-1_25GHz_2.CSV", "1GHz-1_25GHz_\u0661.csv", "1GHz-1_25GHz_2.csv.part", "_5.csv", "_.csv", ".csv"})
            QVERIFY(touch(QString::fromUtf8(name)));
        QCOMPARE(AutoSave::nextNumbers(dir.path(), {"0_5GHz-0_75GHz", "0_75GHz-1GHz", "1GHz-1_25GHz", "0_75-1GHz"}), (QVector<int>{12, 4, 1, 10}));
        QCOMPARE(AutoSave::nextNumbers(dir.path(), {}), QVector<int>());
        QCOMPARE(AutoSave::nextNumbers(dir.filePath("missing"), {"a"}), QVector<int>{1});
        AutoSavePlan plan;
        plan.startHz = 500000000;
        plan.stopHz = 1250000000;
        plan.folder = dir.path();
        plan.count = 2;
        plan.spanHz = 250000000;
        plan.startUnit = plan.stopUnit = plan.spanUnit = "GHz";
        const auto steps = AutoSave::stepsOf(plan);
        QCOMPARE(steps.size(), 3);
        QCOMPARE(steps[0].name, QString("0_5GHz-0_75GHz"));
        QCOMPARE(steps[0].next, 12);
        QCOMPARE(steps[1].next, 4);
        QCOMPARE(steps[2].startHz, 1000000000LL);
        QCOMPARE(steps[2].stopHz, 1250000000LL);
        QCOMPARE(steps[2].next, 1);
        plan.spanHz = 0; // without steps there is one, by the name that was typed
        plan.name = "0_75-1GHz";
        QCOMPARE(AutoSave::stepsOf(plan).size(), 1);
        QCOMPARE(AutoSave::stepsOf(plan).first().next, 10);
        QCOMPARE(AutoSave::stepsOf(plan).first().stopHz, 1250000000LL);
    }

    void savesAsManyFilesAsAsked() {
        App app;
        QTRY_VERIFY_WITH_TIMEOUT(app.backend->hasSweep(), 5000);
        Kept kept(app.backend.get());
        QVERIFY(app.autoSave("test", "5", false, "3", "GHz", "4.115", "GHz", 300e3));
        QVERIFY(app.backend->autoSave()->active());
        QTRY_VERIFY_WITH_TIMEOUT(!app.backend->autoSave()->active(), 20000);
        QCOMPARE(app.outFiles(), (QStringList{"test_1.csv", "test_2.csv", "test_3.csv", "test_4.csv", "test_5.csv"}));
        QCOMPARE(kept.sweeps.size(), 5);
        for (int i = 0; i < 5; ++i) {
            VERIFY_FILE(app.out(QString("test_%1.csv").arg(i + 1)), kept.sweeps[i]);
            QCOMPARE(kept.sweeps[i].range.startHz, 3000000000LL);
            QCOMPARE(kept.sweeps[i].range.stopHz, 4115000000LL);
            QCOMPARE(kept.sweeps[i].rbwHz, 300e3);
            QVERIFY(!torn(kept.sweeps[i]));
            for (int k = 0; k < i; ++k)
                QVERIFY(kept.sweeps[i].dbm != kept.sweeps[k].dbm); // five sweeps, not one five times
        }
        QCOMPARE(app.device.commands().filter(QRegularExpression("^sweep .")), (QStringList{"sweep stop 4115000000", "sweep start 3000000000"}));
        QVERIFY(app.device.commands().contains("rbw 300"));
        QCOMPARE(app.backend->messageKind(), QString("good"));
        QVERIFY2(app.backend->message().contains("finished") && app.backend->message().contains("5 files, test_1.csv to test_5.csv"),
                 qPrintable(app.backend->message()));
        QTest::qWait(1500); // and it really has ended
        QCOMPARE(app.outFiles().size(), 5);
        QVERIFY(app.backend->connected() && app.backend->sweeping());
        QVERIFY(app.backend->message().contains("finished")); // still there for whoever comes back later
    }

    void savesUntilStopped() {
        App app;
        QTRY_VERIFY_WITH_TIMEOUT(app.backend->hasSweep(), 5000);
        Kept kept(app.backend.get());
        QVERIFY(app.autoSave("log", "", true));
        QTRY_VERIFY_WITH_TIMEOUT(app.backend->autoSave()->saved() >= 6, 20000);
        QCOMPARE(app.backend->autoSave()->wanted(), 0);
        app.click("autoSaveButton"); // which says Stop now
        QVERIFY(!app.backend->autoSave()->active());
        const int n = app.backend->autoSave()->saved();
        QCOMPARE(kept.sweeps.size(), n);
        QTest::qWait(1500);
        QCOMPARE(app.outFiles().size(), n);
        for (int i = 0; i < n; ++i)
            VERIFY_FILE(app.out(QString("log_%1.csv").arg(i + 1)), kept.sweeps[i]);
        QVERIFY(app.backend->message().contains("stopped") && app.backend->message().contains(QString("%1 files").arg(n)));
        // A second run with the same name goes on from there.
        QVERIFY(app.autoSave("log", "2"));
        QTRY_VERIFY_WITH_TIMEOUT(!app.backend->autoSave()->active(), 15000);
        QCOMPARE(app.outFiles().size(), n + 2);
        QVERIFY(QFile::exists(app.out(QString("log_%1.csv").arg(n + 2))));
        for (int i = 0; i < n; ++i) // and leaves the first one's files as they were
            VERIFY_FILE(app.out(QString("log_%1.csv").arg(i + 1)), kept.sweeps[i]);
    }

    void stoppingAtOnceSavesNothing() {
        App app;
        QTRY_VERIFY_WITH_TIMEOUT(app.backend->hasSweep(), 5000);
        QVERIFY(app.autoSave("none", "", true));
        app.backend->stopAutoSave();
        QVERIFY(app.backend->message().contains("No file was saved"));
        QTest::qWait(1500);
        QVERIFY(app.outFiles().isEmpty());
        app.backend->stopAutoSave(); // again does nothing
        QVERIFY(!app.backend->autoSave()->active());
    }

    void neverSavesASweepFromBeforeTheRun() {
        for (int delay = 0; delay < 700; delay += 70) { // started at every moment of a sweep
            App app;
            app.device.sweepMs = 500;
            app.device.carrierDbm = -60;
            QTRY_VERIFY_WITH_TIMEOUT(app.backend->hasSweep(), 5000);
            QTest::qWait(delay);
            app.device.carrierDbm = -20; // only what is measured from now on looks like this
            QVERIFY(app.autoSave("new", "2")); // same range and RBW as before
            QTRY_VERIFY_WITH_TIMEOUT(!app.backend->autoSave()->active(), 10000);
            for (const char *name : {"new_1.csv", "new_2.csv"}) {
                const Saved file = readCsv(app.out(name));
                QVERIFY(file.ok);
                QVERIFY2(std::abs(*std::max_element(file.dbm.begin(), file.dbm.end()) + 20) < 1, qPrintable(QString::number(delay)));
            }
        }
    }

    void neverWritesOverAFile() {
        App app;
        QTRY_VERIFY_WITH_TIMEOUT(app.backend->hasSweep(), 5000);
        QDir().mkpath(app.home.filePath("out"));
        const auto put = [&](const QString &name) { QFile f(app.out(name)); return f.open(QIODevice::WriteOnly) && f.write("mine") == 4; };
        const auto get = [&](const QString &name) { QFile f(app.out(name)); return f.open(QIODevice::ReadOnly) ? f.readAll() : QByteArray(); };
        QVERIFY(put("a_1.csv") && put("a_4.csv"));
        const auto plan = app.backend->planAutoSave(form("88", "MHz", "108", "MHz", 100e3, "a", app.home.filePath("out"), "3"), true);
        QVERIFY2(plan["text"].toString().contains("a_5.csv to a_7.csv") && plan["text"].toString().contains("up to a_4.csv"),
                 qPrintable(plan["text"].toString()));
        QVERIFY(app.autoSave("a", "3"));
        QTRY_COMPARE_WITH_TIMEOUT(app.backend->autoSave()->saved(), 1, 8000);
        QVERIFY(put("a_6.csv")); // someone else's, made while it runs
        QTRY_VERIFY_WITH_TIMEOUT(!app.backend->autoSave()->active(), 10000);
        QCOMPARE(app.outFiles(), (QStringList{"a_1.csv", "a_4.csv", "a_5.csv", "a_6.csv", "a_7.csv", "a_8.csv"}));
        for (const char *name : {"a_1.csv", "a_4.csv", "a_6.csv"})
            QCOMPARE(get(name), QByteArray("mine"));
        for (const char *name : {"a_5.csv", "a_7.csv", "a_8.csv"})
            QCOMPARE(readCsv(app.out(name)).hz.size(), 450);
    }

    void savesOnlyWholeSweeps_data() {
        QTest::addColumn<double>("at");
        QTest::addColumn<int>("ms");
        for (const double at : {0.25, 0.6, 0.9, 0.98})
            for (const int ms : {500, 1200})
                QTest::addRow("%.0f%% of %d ms", at * 100, ms) << at << ms;
    }
    void savesOnlyWholeSweeps() {
        QFETCH(double, at);
        QFETCH(int, ms);
        App app;
        app.device.sweepMs = ms;
        QTRY_VERIFY_WITH_TIMEOUT(app.backend->hasSweep(), 8000);
        QTest::qWait(ms * 3);
        app.device.touchAt = at;
        app.device.touches = 5; // someone keeps touching its screen
        QVERIFY(app.autoSave("whole", "3"));
        QTRY_VERIFY_WITH_TIMEOUT(!app.backend->autoSave()->active(), 40000);
        // A touch so late does not always land before the sweep has ended.
        QVERIFY(at > 0.85 ? app.device.touches < 5 : app.device.touches == 0);
        for (int i = 1; i <= 3; ++i)
            QVERIFY(readCsv(app.out(QString("whole_%1.csv").arg(i))).dbm.first() < -12); // the mark of a torn sweep
    }

    // Someone taps the screen at the same point of every sweep, many more times
    // than could be chance.
    void savesOnlyWholeSweepsHoweverOftenTheyAreCutShort_data() {
        QTest::addColumn<double>("at");
        QTest::addColumn<QString>("before");
        for (const double at : {0.3, 0.66, 0.7, 0.9})
            for (const char *before : {"the same settings", "another range", "another RBW", "nothing measured yet"})
                QTest::addRow("at %.0f%%, %s", at * 100, before) << at << before;
    }
    void savesOnlyWholeSweepsHoweverOftenTheyAreCutShort() {
        QFETCH(double, at);
        QFETCH(QString, before);
        App app;
        app.device.sweepMs = 500;
        if (before == "nothing measured yet") {
            app.device.touchAt = at;
            app.device.touches = 14;
            QTRY_VERIFY_WITH_TIMEOUT(app.backend->connected(), 5000);
        } else {
            QTRY_VERIFY_WITH_TIMEOUT(app.backend->hasSweep(), 8000);
            QTest::qWait(1200);
            app.device.touchAt = at;
            app.device.touches = 14;
        }
        QVERIFY(app.autoSave("whole", "3", false, before == "another range" ? "200" : "88", "MHz", before == "another range" ? "300" : "108", "MHz",
                             before == "another RBW" ? 300e3 : 100e3));
        QTRY_VERIFY_WITH_TIMEOUT(!app.backend->autoSave()->active(), 60000);
        QVERIFY(app.device.touches < 3); // almost every one of them was used
        for (int i = 1; i <= 3; ++i)
            QVERIFY2(readCsv(app.out(QString("whole_%1.csv").arg(i))).dbm.first() < -12, qPrintable(QString::number(i)));
    }

    // Touches at any moment, some of them changing something the app does not
    // know of, in a run that keeps changing the range. The seed is fixed, so it
    // is the same every time as far as the clock allows.
    void nothingTornIsEverSavedWhateverIsTouched() {
        for (const unsigned start : {1u, 2u, 3u, 4u}) {
            App app;
            app.device.markRange = true;
            app.device.sweepMs = 420;
            QTRY_VERIFY_WITH_TIMEOUT(app.backend->hasSweep(), 8000);
            QVERIFY(app.autoSteps("1", "GHz", "3", "GHz", "0.25", "GHz", "2", 600e3));
            unsigned seed = start;
            QElapsedTimer timer;
            timer.start();
            while (app.backend->autoSave()->active() && timer.elapsed() < 25000) {
                QTest::qWait(60 + int(rand_r(&seed) % 900));
                switch (rand_r(&seed) % 6) {
                case 0: app.device.sweepMs = 330 + int(rand_r(&seed) % 300); app.device.touch(); break; // a hidden setting
                case 1: app.device.touchRbw(100e3); break;
                case 2: app.device.touchRange(1000000000, 1250000000); break; // one of its own steps
                default: app.device.touch();
                }
            }
            const int during = app.backend->autoSave()->saved();
            QTRY_VERIFY_WITH_TIMEOUT(!app.backend->autoSave()->active(), 60000); // left alone, it gets through
            QCOMPARE(app.outFiles().size(), 16);
            for (const QString &name : app.outFiles())
                QVERIFY2(notWhatItSays(app.out(name)).isEmpty(), qPrintable(QString("%1 (seed %2, %3 saved while touched)").arg(notWhatItSays(app.out(name))).arg(start).arg(during)));
        }
    }

    void aSteadySignalAtTheEndIsNotTakenForATornSweep() {
        for (const int points : {5, 60, 300}) {
            App app;
            app.device.steadyTail = points;
            app.device.sweepMs = 500;
            QTRY_VERIFY_WITH_TIMEOUT(app.backend->hasSweep(), 12000);
            QVERIFY(app.autoSave("steady", "4"));
            QTRY_VERIFY_WITH_TIMEOUT(!app.backend->autoSave()->active(), 20000);
            QCOMPARE(app.outFiles().size(), 4);
            // Nor after a change of the RBW, which leaves it as it was.
            QVERIFY(app.autoSave("steady", "2", false, "88", "MHz", "108", "MHz", 300e3));
            QTRY_VERIFY_WITH_TIMEOUT(!app.backend->autoSave()->active(), 20000);
            QCOMPARE(app.outFiles().size(), 6);
            // Nor when its speed is changed on the tinySA, which it does not report.
            app.device.sweepMs = 350;
            QVERIFY(app.autoSave("steady", "2", false, "88", "MHz", "108", "MHz", 300e3));
            QTRY_VERIFY_WITH_TIMEOUT(!app.backend->autoSave()->active(), 60000); // a slow machine needs longer to learn the new speed
            QCOMPARE(app.outFiles().size(), 8);
        }
    }

    void doesNotSaveAFrozenTraceOverAndOver() {
        App app;
        app.device.sweepMs = 300;
        QTRY_VERIFY_WITH_TIMEOUT(app.backend->hasSweep(), 5000);
        QVERIFY(app.autoSave("ice", "", true));
        QTRY_VERIFY_WITH_TIMEOUT(app.backend->autoSave()->saved() >= 1, 10000);
        app.device.frozen = true;
        QTRY_VERIFY_WITH_TIMEOUT(app.backend->autoSave()->progressText().contains("not changing"), 10000);
        const int n = app.backend->autoSave()->saved();
        QTest::qWait(2000);
        QCOMPARE(app.backend->autoSave()->saved(), n);
        app.device.frozen = false;
        QTRY_VERIFY_WITH_TIMEOUT(app.backend->autoSave()->saved() > n, 10000);
        QVERIFY(!app.backend->autoSave()->progressText().contains("not changing"));
    }

    void setsTheSettingsBackWhenTheyAreChangedOnTheTinySA() {
        App app;
        QTRY_VERIFY_WITH_TIMEOUT(app.backend->hasSweep(), 5000);
        Kept kept(app.backend.get());
        QVERIFY(app.autoSave("same", "7", false, "100", "MHz", "200", "MHz", 300e3));
        QTRY_COMPARE_WITH_TIMEOUT(app.backend->autoSave()->saved(), 2, 10000);
        app.device.touchRange(433000000, 434000000);
        QTRY_VERIFY_WITH_TIMEOUT(app.backend->message().contains("set them back"), 6000);
        QTRY_COMPARE_WITH_TIMEOUT(app.backend->autoSave()->saved(), 4, 10000);
        app.device.touchRbw(600e3);
        QTRY_COMPARE_WITH_TIMEOUT(app.backend->autoSave()->saved(), 5, 10000);
        app.device.swapAtResume = true; // in the gap just before a sweep starts
        QTRY_VERIFY_WITH_TIMEOUT(!app.backend->autoSave()->active(), 15000);
        QCOMPARE(app.outFiles().size(), 7);
        for (int i = 0; i < 7; ++i) {
            VERIFY_FILE(app.out(QString("same_%1.csv").arg(i + 1)), kept.sweeps[i]);
            QCOMPARE(kept.sweeps[i].hz.first(), 100e6);
            QCOMPARE(kept.sweeps[i].hz.last(), 200e6);
            QCOMPARE(kept.sweeps[i].rbwHz, 300e3);
            // The carrier at 100 MHz is in this range and not in the others.
            QVERIFY(kept.sweeps[i].dbm.first() > -45);
        }
    }

    // Changed on the tinySA between two sweeps, nothing is cut short. Only asking
    // can tell, and these sweeps are so quick that not everything is asked for
    // after each of them.
    void noFileIsOfAnotherRbwOrUnit() {
        App app;
        app.device.markRbw = true;
        app.device.sweepMs = 240;
        QTRY_VERIFY_WITH_TIMEOUT(app.backend->hasSweep(), 5000);
        QVERIFY(app.autoSave("true", "", true, "88", "MHz", "108", "MHz", 300e3));
        for (int round = 0; round < 8; ++round) { // at every turn of what is asked for
            const int before = app.backend->autoSave()->saved();
            QTRY_VERIFY_WITH_TIMEOUT(app.backend->autoSave()->saved() >= before + 2, 10000);
            app.device.swapRbwAtResume = 30e3;
            QTRY_COMPARE_WITH_TIMEOUT(app.device.swapRbwAtResume.load(), 0.0, 5000);
            QTRY_VERIFY_WITH_TIMEOUT(app.backend->autoSave()->saved() >= before + 4, 10000);
            app.device.swapUnitAtResume = true;
            QTRY_VERIFY_WITH_TIMEOUT(!app.device.swapUnitAtResume, 5000);
        }
        app.backend->stopAutoSave();
        const QStringList files = app.outFiles();
        QVERIFY(files.size() >= 32);
        QStringList wrong;
        for (const QString &name : files) {
            const Saved file = readCsv(app.out(name));
            const double peak = *std::max_element(file.dbm.begin(), file.dbm.end());
            if (!file.ok)
                wrong << name + " has points without a power";
            else if (std::abs(file.dbm[1] - FakeTinySA::markOf(300e3)) > 0.01)
                wrong << name + " has another RBW";
            else if (std::abs(peak + 40) > 1)
                wrong << QString("%1 has its peak at %2 dBm").arg(name).arg(peak);
        }
        QVERIFY2(wrong.isEmpty(), qPrintable(QString("%1 of %2 files: ").arg(wrong.size()).arg(files.size()) + wrong.join(", ")));
    }

    void autoRbwIsTheOneTheTinySAChose() {
        App app;
        QTRY_VERIFY_WITH_TIMEOUT(app.backend->hasSweep(), 5000);
        Kept kept(app.backend.get());
        QVERIFY(app.autoSave("auto", "3", false, "400", "MHz", "500", "MHz", 0));
        QTRY_COMPARE_WITH_TIMEOUT(app.backend->autoSave()->saved(), 1, 10000);
        app.device.touchRbw(30e3);
        QTRY_VERIFY_WITH_TIMEOUT(!app.backend->autoSave()->active(), 15000);
        for (const Sweep &sweep : kept.sweeps)
            QCOMPARE(sweep.rbwHz, autoRbwHz(100e6 / 449));
        QVERIFY(app.device.commands().contains("rbw auto"));
    }

    void waitsForATinySAThatWasUnplugged() {
        App app;
        QTRY_VERIFY_WITH_TIMEOUT(app.backend->hasSweep(), 5000);
        Kept kept(app.backend.get());
        QVERIFY(app.autoSave("gap", "6", false, "100", "MHz", "200", "MHz", 300e3));
        QTRY_COMPARE_WITH_TIMEOUT(app.backend->autoSave()->saved(), 2, 10000);
        app.path.clear();
        app.device.unplug();
        QTRY_VERIFY_WITH_TIMEOUT(!app.backend->connected(), 6000);
        QVERIFY(app.backend->autoSave()->active());
        QVERIFY(app.backend->autoSave()->progressText().contains("waiting"));
        QTest::qWait(1200);
        QCOMPARE(app.outFiles().size(), app.backend->autoSave()->saved());
        // It comes back from a power cut with its own start-up settings.
        FakeTinySA again;
        app.path = again.path();
        QTRY_VERIFY_WITH_TIMEOUT(!app.backend->autoSave()->active(), 20000);
        QCOMPARE(app.outFiles().size(), 6);
        for (int i = 0; i < 6; ++i) {
            VERIFY_FILE(app.out(QString("gap_%1.csv").arg(i + 1)), kept.sweeps[i]);
            QCOMPARE(kept.sweeps[i].hz.first(), 100e6);
            QCOMPARE(kept.sweeps[i].hz.last(), 200e6);
            QCOMPARE(kept.sweeps[i].rbwHz, 300e3);
        }
        QVERIFY(again.commands().contains("sweep 100000000 200000000"));
        app.engine.reset(); // all of it before the imitation it is talking to
        app.guide.reset();
        app.backend.reset();
    }

    void waitsForATinySAThatIsBusy() {
        App app;
        QTRY_VERIFY_WITH_TIMEOUT(app.backend->hasSweep(), 5000);
        QVERIFY(app.autoSave("busy", "4"));
        QTRY_VERIFY_WITH_TIMEOUT(app.backend->autoSave()->saved() >= 1, 10000);
        app.device.silent = true; // a number pad is open on its screen
        QTRY_VERIFY_WITH_TIMEOUT(!app.backend->connected(), 9000);
        app.device.silent = false;
        QTRY_VERIFY_WITH_TIMEOUT(!app.backend->autoSave()->active(), 20000);
        QCOMPARE(app.outFiles().size(), 4);
    }

    void startsEvenIfTheTinySAIsBusyAtThatMoment() {
        App app;
        QTRY_VERIFY_WITH_TIMEOUT(app.backend->hasSweep(), 5000);
        app.device.silent = true;
        QVERIFY(app.autoSave("late", "2", false, "1", "GHz", "2", "GHz", 600e3));
        QTest::qWait(4500);
        QVERIFY(app.backend->autoSave()->active());
        QVERIFY(app.outFiles().isEmpty());
        app.device.silent = false;
        QTRY_VERIFY_WITH_TIMEOUT(!app.backend->autoSave()->active(), 20000);
        QCOMPARE(readCsv(app.out("late_2.csv")).hz.first(), 1e9);
    }

    void refusesARangeTheTinySACannotUse() {
        App app;
        app.device.limitHz = 5400000000LL;
        QTRY_VERIFY_WITH_TIMEOUT(app.backend->hasSweep(), 5000);
        QVERIFY(app.autoSave("far", "3", false, "5", "GHz", "9", "GHz", 600e3));
        QTRY_VERIFY_WITH_TIMEOUT(!app.backend->autoSave()->active(), 6000);
        QCOMPARE(app.backend->messageKind(), QString("error"));
        QVERIFY(app.backend->message().contains("5.4") && app.backend->message().contains("No file was saved"));
        QTest::qWait(800);
        QCOMPARE(app.backend->messageKind(), QString("error")); // nothing that comes later covers it up
        QVERIFY(app.outFiles().isEmpty());
    }

    void endsWhenAFileCannotBeSaved() {
        App app;
        QTRY_VERIFY_WITH_TIMEOUT(app.backend->hasSweep(), 5000);
        QVERIFY(app.autoSave("full", "", true));
        QTRY_COMPARE_WITH_TIMEOUT(app.backend->autoSave()->saved(), 2, 10000);
        QVERIFY(QFile::setPermissions(app.home.filePath("out"), QFile::ReadOwner | QFile::ExeOwner));
        QTRY_VERIFY_WITH_TIMEOUT(!app.backend->autoSave()->active(), 6000);
        QVERIFY(QFile::setPermissions(app.home.filePath("out"), QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner));
        QCOMPARE(app.backend->messageKind(), QString("error"));
        QVERIFY2(app.backend->message().contains("full_3.csv was not saved") && app.backend->message().contains("2 files, full_1.csv to full_2.csv"),
                 qPrintable(app.backend->message()));
        QCOMPARE(app.outFiles(), (QStringList{"full_1.csv", "full_2.csv"})); // and nothing half written
        QVERIFY(app.autoSave("full", "", true)); // it can be started again
        QTRY_COMPARE_WITH_TIMEOUT(app.backend->autoSave()->saved(), 1, 10000);
        QVERIFY(QDir(app.home.filePath("out")).removeRecursively()); // the folder is gone
        QTRY_VERIFY_WITH_TIMEOUT(!app.backend->autoSave()->active(), 6000);
        QCOMPARE(app.backend->messageKind(), QString("error"));
    }

    void refusesToStartWithWhatMakesNoSense() {
        App app;
        QTRY_VERIFY_WITH_TIMEOUT(app.backend->hasSweep(), 5000);
        const QString good = app.home.path();
        struct Case { const char *start, *stop, *name; QString folder; const char *count; double rbw; const char *field; };
        for (const Case &c : {Case{"108", "88", "a", good, "1", 1e5, "range"}, {"x", "88", "a", good, "1", 1e5, "range"},
                              {"88", "88.0005", "a", good, "1", 1e5, "range"}, {"88", "108", "a", good, "1", -1, "rbw"},
                              {"88", "108", "", good, "1", 1e5, "name"}, {"88", "108", "a/b", good, "1", 1e5, "name"},
                              {"88", "108", "a", "", "1", 1e5, "folder"}, {"88", "108", "a", "relative", "1", 1e5, "folder"},
                              {"88", "108", "a", "/no/such", "1", 1e5, "folder"}, {"88", "108", "a", good, "0", 1e5, "count"},
                              {"88", "108", "a", good, "", 1e5, "count"}, {"88", "108", "a", good, "1.5", 1e5, "count"},
                              {"88", "108", "a", good, "1000001", 1e5, "count"}}) {
            const auto boxes = form(c.start, "MHz", c.stop, "MHz", c.rbw, c.name, c.folder, c.count);
            const auto plan = app.backend->planAutoSave(boxes, true);
            QCOMPARE(plan["field"].toString(), QString(c.field));
            QVERIFY(!plan["ok"].toBool() && !plan["problem"].toString().isEmpty());
            QVERIFY(!app.backend->startAutoSave(boxes));
            QCOMPARE(app.backend->messageKind(), QString("error"));
            QVERIFY(!app.backend->autoSave()->active());
        }
        const auto plan = [&](const char *count, bool noLimit, bool connected, const char *stop = "108") {
            return app.backend->planAutoSave(form("88", "MHz", stop, "MHz", 1e5, "a", good, count, noLimit), connected);
        };
        QVERIFY(plan("", true, true)["ok"].toBool()); // no number is needed without a limit
        QVERIFY(plan("", true, true)["text"].toString().contains("a_1.csv, a_2.csv and so on"));
        QVERIFY(plan("1", false, true)["text"].toString().contains("Saves a_1.csv."));
        QVERIFY(plan("10", false, true)["text"].toString().contains("a_1.csv to a_10.csv"));
        QVERIFY(!plan("10", false, false)["ok"].toBool());
        QCOMPARE(plan("10", false, false)["field"].toString(), QString("tinySA"));
        QVERIFY(plan("10", false, true, "6000")["caution"].toString().contains("5.3"));
        QVERIFY(plan("10", false, true)["caution"].toString().isEmpty());
        // Not while it is unplugged, either.
        app.path.clear();
        app.device.unplug();
        QTRY_VERIFY_WITH_TIMEOUT(!app.backend->connected(), 6000);
        QVERIFY(!app.autoSave("a", "1"));
    }

    void locksTheSettingsDuringARun() {
        App app;
        QTRY_VERIFY_WITH_TIMEOUT(app.backend->hasSweep(), 5000);
        QVERIFY(app.autoSave("lock", "", true));
        QTRY_VERIFY_WITH_TIMEOUT(app.backend->autoSave()->saved() >= 1, 10000);
        const auto before = app.device.commands().filter(QRegularExpression("^(sweep|rbw) .")).size();
        QVERIFY(!app.backend->applyRange("1", "GHz", "2", "GHz"));
        app.backend->setRbw(30e3);
        app.backend->toggleHold();
        QVERIFY(!app.backend->held());
        QVERIFY(app.backend->message().contains("Auto save is using the tinySA"));
        for (const char *name : {"startField", "stopField", "setButton", "rbwChoice", "pauseButton", "auto.nameField", "auto.folderField",
                                 "auto.countField", "auto.forever", "auto.browse", "auto.rbwChoice", "auto.startField"})
            QVERIFY2(!app.item(name)->isEnabled(), name);
        QTest::keyClick(app.window, Qt::Key_Space);
        QTest::keyClick(app.window, Qt::Key_R);
        QVERIFY(!app.item("rbwChoice")->property("popup").value<QObject *>()->property("opened").toBool());
        QVERIFY(!app.autoSave("second", "1"));
        QTest::qWait(700);
        QCOMPARE(app.device.commands().filter(QRegularExpression("^(sweep|rbw) .")).size(), before);
        QVERIFY(app.backend->describe("pause")["now"].toString().contains("Locked"));
        QVERIFY(app.item("saveButton")->isEnabled()); // a copy of what is on the screen does no harm
        app.backend->stopAutoSave();
        QVERIFY(app.item("startField")->isEnabled() && app.item("pauseButton")->isEnabled());
    }

    void startingARunEndsAPause() {
        App app;
        QTRY_VERIFY_WITH_TIMEOUT(app.backend->hasSweep(), 5000);
        app.backend->toggleHold();
        QTRY_COMPARE_WITH_TIMEOUT(app.backend->status(), QString("Paused"), 3000);
        QVERIFY(app.autoSave("p", "3"));
        QTRY_VERIFY_WITH_TIMEOUT(!app.backend->autoSave()->active(), 15000);
        QCOMPARE(app.outFiles().size(), 3);
        QVERIFY(!app.backend->held());
    }

    // Auto save in steps -----------------------------------------------------

    // Exactly what was asked for: spans of 0.25 GHz from 0.5 GHz to 5.0 GHz, and
    // 11 files of each.
    void theExampleThatWasAskedFor() {
        App app;
        app.device.markRange = true;
        app.device.sweepMs = 100;
        QTRY_VERIFY_WITH_TIMEOUT(app.backend->hasSweep(), 5000);
        QStringList order; // the files as they come
        connect(app.backend->autoSave(), &AutoSave::changed, app.backend.get(), [&] {
            const QStringList now = app.outFiles();
            for (const QString &name : now)
                if (now.size() > order.size() && !order.contains(name))
                    order << name;
        });
        QVERIFY(app.autoSteps("0.5", "GHz", "5.0", "GHz", "0.25", "GHz", "11", 850e3));
        QCOMPARE(app.backend->autoSave()->wanted(), 198);
        QTRY_VERIFY_WITH_TIMEOUT(!app.backend->autoSave()->active(), 240000);
        QCOMPARE(app.backend->autoSave()->saved(), 198);
        QStringList expected;
        const QStringList edges{"0_5GHz", "0_75GHz", "1GHz", "1_25GHz", "1_5GHz", "1_75GHz", "2GHz", "2_25GHz", "2_5GHz", "2_75GHz",
                                "3GHz", "3_25GHz", "3_5GHz", "3_75GHz", "4GHz", "4_25GHz", "4_5GHz", "4_75GHz", "5GHz"};
        for (int i = 0; i + 1 < edges.size(); ++i)
            for (int k = 1; k <= 11; ++k)
                expected << edges[i] + '-' + edges[i + 1] + '_' + QString::number(k) + ".csv";
        QCOMPARE(expected.size(), 198);
        QCOMPARE(order, expected); // all 11 of one range, then all 11 of the next
        QCOMPARE(app.outFiles().size(), 198); // and nothing else
        QSet<QByteArray> contents;
        for (const QString &name : expected) {
            const QString problem = notWhatItSays(app.out(name));
            QVERIFY2(problem.isEmpty(), qPrintable(problem));
            QFile file(app.out(name));
            QVERIFY(file.open(QIODevice::ReadOnly));
            contents.insert(file.readAll());
        }
        QCOMPARE(contents.size(), 198); // 198 sweeps, none of them saved twice
        QVERIFY2(app.backend->message().contains("finished. Saved 198 files, 0_5GHz-0_75GHz_1.csv to 4_75GHz-5GHz_11.csv"),
                 qPrintable(app.backend->message()));
        QCOMPARE(app.backend->messageKind(), QString("good"));
        QCOMPARE(app.device.collapses.load(), 0);
        QCOMPARE(app.device.spoiled.load(), 0);
        QTest::qWait(1500); // it really has ended
        QCOMPARE(app.outFiles().size(), 198);
    }

    void stepsThroughTheRangeOneAfterAnother() {
        App app;
        app.device.markRange = true;
        QTRY_VERIFY_WITH_TIMEOUT(app.backend->hasSweep(), 5000);
        Kept kept(app.backend.get());
        QStringList progress;
        connect(app.backend->autoSave(), &AutoSave::changed, app.backend.get(), [&] { progress << app.backend->autoSave()->progressText(); });
        QVERIFY(app.autoSteps("88", "MHz", "108", "MHz", "8", "MHz", "3", 100e3)); // the last step is only half as wide
        QCOMPARE(app.backend->autoSave()->wanted(), 9);
        QTRY_VERIFY_WITH_TIMEOUT(!app.backend->autoSave()->active(), 30000);
        QCOMPARE(app.outFiles(), (QStringList{"104MHz-108MHz_1.csv", "104MHz-108MHz_2.csv", "104MHz-108MHz_3.csv", "88MHz-96MHz_1.csv", "88MHz-96MHz_2.csv",
                                              "88MHz-96MHz_3.csv", "96MHz-104MHz_1.csv", "96MHz-104MHz_2.csv", "96MHz-104MHz_3.csv"}));
        const QStringList expected{"88MHz-96MHz", "96MHz-104MHz", "104MHz-108MHz"};
        QCOMPARE(kept.sweeps.size(), 9);
        for (int i = 0; i < 9; ++i) {
            const QString path = app.out(expected[i / 3] + QString("_%1.csv").arg(i % 3 + 1));
            VERIFY_FILE(path, kept.sweeps[i]);
            QVERIFY2(notWhatItSays(path).isEmpty(), qPrintable(notWhatItSays(path)));
            QCOMPARE(kept.sweeps[i].rbwHz, 100e3);
        }
        // It told the tinySA each range once, in order, and the RBW with each.
        QCOMPARE(app.device.commands().filter(QRegularExpression("^(sweep|rbw) .")),
                 (QStringList{"sweep 88000000 96000000", "rbw 100", "sweep stop 104000000", "sweep start 96000000", "rbw 100",
                              "sweep stop 108000000", "sweep start 104000000", "rbw 100"}));
        const QString all = progress.join('\n').replace(kNbsp, " ");
        for (const char *line : {"Auto save: setting step 1 of 3, 88 MHz to 96 MHz, 0 of 9 files saved", "Auto save: step 1 of 3, 88 MHz to 96 MHz, 2 of 9 files saved, the latest is 88MHz-96MHz_2.csv",
                                 "Auto save: setting step 2 of 3, 96 MHz to 104 MHz, 3 of 9 files saved, the latest is 88MHz-96MHz_3.csv",
                                 "Auto save: step 3 of 3, 104 MHz to 108 MHz, 8 of 9 files saved, the latest is 104MHz-108MHz_2.csv"})
            QVERIFY2(all.contains(line), qPrintable(QString(line) + " is not in\n" + all));
        QVERIFY(app.backend->message().contains("Saved 9 files, 88MHz-96MHz_1.csv to 104MHz-108MHz_3.csv"));
    }

    void stepsAreNamedInTheUnitsOfTheBoxes() {
        struct Case { const char *start, *startUnit, *stop, *stopUnit, *span, *spanUnit, *first, *last; };
        for (const Case &c : {Case{"0.5", "GHz", "1", "GHz", "0.25", "GHz", "0_5GHz-0_75GHz_1.csv", "0_75GHz-1GHz_1.csv"},
                              {"500", "MHz", "1000", "MHz", "250", "MHz", "500MHz-750MHz_1.csv", "750MHz-1000MHz_1.csv"},
                              {"0.5", "GHz", "1", "GHz", "250", "MHz", "0_5GHz-0_75GHz_1.csv", "0_75GHz-1GHz_1.csv"},
                              {"500", "MHz", "1", "GHz", "250000", "kHz", "500MHz-0_75GHz_1.csv", "750MHz-1GHz_1.csv"},
                              {"0.5G", "MHz", "1G", "kHz", "250M", "Hz", "0_5GHz-0_75GHz_1.csv", "0_75GHz-1GHz_1.csv"},
                              {"500000", "kHz", "1000000", "kHz", "0.25", "GHz", "500000kHz-750000kHz_1.csv", "750000kHz-1000000kHz_1.csv"}}) {
            App app;
            app.device.markRange = true;
            QTRY_VERIFY_WITH_TIMEOUT(app.backend->hasSweep(), 5000);
            const auto plan = app.backend->planAutoSave(stepForm(c.start, c.startUnit, c.stop, c.stopUnit, c.span, c.spanUnit, 850e3, app.home.path(), "1"), true);
            QCOMPARE(plan["first"].toString(), QString(c.first));
            QCOMPARE(plan["last"].toString(), QString(c.last));
            QVERIFY(app.autoSteps(c.start, c.startUnit, c.stop, c.stopUnit, c.span, c.spanUnit, "1", 850e3));
            QTRY_VERIFY_WITH_TIMEOUT(!app.backend->autoSave()->active(), 15000);
            QCOMPARE(app.outFiles(), (QStringList{c.first, c.last}));
            for (const char *name : {c.first, c.last})
                QVERIFY2(notWhatItSays(app.out(name)).isEmpty(), qPrintable(notWhatItSays(app.out(name))));
        }
    }

    void stepsGoOnWhereTheyWereAfterUnplugging() {
        App app;
        app.device.markRange = true;
        QTRY_VERIFY_WITH_TIMEOUT(app.backend->hasSweep(), 5000);
        QVERIFY(app.autoSteps("1", "GHz", "2", "GHz", "0.25", "GHz", "3", 600e3));
        QTRY_COMPARE_WITH_TIMEOUT(app.backend->autoSave()->saved(), 4, 20000); // one file into the second step
        app.path.clear();
        app.device.unplug();
        QTRY_VERIFY_WITH_TIMEOUT(!app.backend->connected(), 6000);
        QVERIFY(app.backend->autoSave()->active());
        const int before = app.backend->autoSave()->saved();
        QVERIFY(before >= 4 && before <= 5);
        QVERIFY2(QString(app.backend->autoSave()->progressText()).replace(kNbsp, " ").contains("waiting for the tinySA, step 2 of 4, 1.25 GHz to 1.5 GHz"),
                 qPrintable(app.backend->autoSave()->progressText()));
        QTest::qWait(1200);
        QCOMPARE(app.outFiles().size(), before);
        FakeTinySA again; // it comes back set to something else
        again.markRange = true;
        app.path = again.path();
        QTRY_VERIFY_WITH_TIMEOUT(!app.backend->autoSave()->active(), 40000);
        QCOMPARE(app.outFiles().size(), 12);
        for (const QString &name : app.outFiles())
            QVERIFY2(notWhatItSays(app.out(name)).isEmpty(), qPrintable(notWhatItSays(app.out(name))));
        for (const char *step : {"1GHz-1_25GHz", "1_25GHz-1_5GHz", "1_5GHz-1_75GHz", "1_75GHz-2GHz"})
            for (int k = 1; k <= 3; ++k)
                QVERIFY2(QFile::exists(app.out(QString("%1_%2.csv").arg(step).arg(k))), step);
        QVERIFY(!again.commands().contains("sweep stop 1250000000")); // the finished step is not measured again
        app.engine.reset(); // all of it before the imitation it is talking to
        app.guide.reset();
        app.backend.reset();
    }

    void stepsWaitForATinySAThatIsBusy() {
        App app;
        app.device.markRange = true;
        QTRY_VERIFY_WITH_TIMEOUT(app.backend->hasSweep(), 5000);
        QVERIFY(app.autoSteps("1", "GHz", "1.75", "GHz", "0.25", "GHz", "2", 600e3));
        // Busy at the very moment the next step is being set.
        QTRY_COMPARE_WITH_TIMEOUT(app.backend->autoSave()->saved(), 2, 15000);
        app.device.silent = true;
        QTRY_VERIFY_WITH_TIMEOUT(!app.backend->connected(), 9000);
        app.device.silent = false;
        QTRY_VERIFY_WITH_TIMEOUT(!app.backend->autoSave()->active(), 30000);
        QCOMPARE(app.outFiles().size(), 6);
        for (const QString &name : app.outFiles())
            QVERIFY2(notWhatItSays(app.out(name)).isEmpty(), qPrintable(notWhatItSays(app.out(name))));
    }

    void stepsAreSetBackWhenTheSettingsAreChangedOnTheTinySA() {
        App app;
        app.device.markRange = true;
        QTRY_VERIFY_WITH_TIMEOUT(app.backend->hasSweep(), 5000);
        Kept kept(app.backend.get());
        QVERIFY(app.autoSteps("1", "GHz", "2", "GHz", "0.25", "GHz", "4", 600e3));
        QTRY_COMPARE_WITH_TIMEOUT(app.backend->autoSave()->saved(), 5, 20000);
        app.device.touchRange(433000000, 434000000);
        QTRY_VERIFY_WITH_TIMEOUT(app.backend->message().contains("set them back"), 6000);
        QTRY_COMPARE_WITH_TIMEOUT(app.backend->autoSave()->saved(), 7, 20000);
        app.device.swapAtResume = true; // in the gap just before a sweep starts
        QTRY_COMPARE_WITH_TIMEOUT(app.backend->autoSave()->saved(), 10, 20000);
        app.device.touchRange(1000000000, 1250000000); // a step that is over already
        QTRY_COMPARE_WITH_TIMEOUT(app.backend->autoSave()->saved(), 11, 20000);
        app.device.touchRbw(100e3);
        QTRY_VERIFY_WITH_TIMEOUT(!app.backend->autoSave()->active(), 30000);
        QCOMPARE(app.outFiles().size(), 16);
        for (const QString &name : app.outFiles())
            QVERIFY2(notWhatItSays(app.out(name)).isEmpty(), qPrintable(notWhatItSays(app.out(name))));
        for (const Sweep &sweep : kept.sweeps)
            QCOMPARE(sweep.rbwHz, 600e3);
    }

    void stepsWithAutoRbw() {
        App app;
        app.device.markRange = true;
        QTRY_VERIFY_WITH_TIMEOUT(app.backend->hasSweep(), 5000);
        Kept kept(app.backend.get());
        QVERIFY(app.autoSteps("100", "MHz", "190", "MHz", "40", "MHz", "2", 0)); // the last step is 10 MHz wide
        QTRY_VERIFY_WITH_TIMEOUT(!app.backend->autoSave()->active(), 30000);
        QCOMPARE(kept.sweeps.size(), 6);
        for (int i = 0; i < 6; ++i) // each step with the filter the tinySA picks for it
            QCOMPARE(kept.sweeps[i].rbwHz, autoRbwHz((i < 4 ? 40e6 : 10e6) / 449));
        QVERIFY(kept.sweeps[0].rbwHz != kept.sweeps[5].rbwHz);
        QCOMPARE(app.device.commands().filter("rbw auto").size(), 3);
        QCOMPARE(app.backend->rbwSetting(), 0.0); // still on auto
    }

    void stepsSaveOnlyWholeSweeps() {
        for (const double at : {0.25, 0.7}) {
            App app;
            app.device.markRange = true;
            app.device.sweepMs = 500;
            QTRY_VERIFY_WITH_TIMEOUT(app.backend->hasSweep(), 8000);
            app.device.touchAt = at;
            app.device.touches = 12; // someone keeps touching its screen, all the way
            QVERIFY(app.autoSteps("1", "GHz", "2", "GHz", "0.25", "GHz", "2", 600e3));
            QTRY_VERIFY_WITH_TIMEOUT(!app.backend->autoSave()->active(), 90000);
            QCOMPARE(app.outFiles().size(), 8);
            for (const QString &name : app.outFiles())
                QVERIFY2(notWhatItSays(app.out(name)).isEmpty(), qPrintable(notWhatItSays(app.out(name))));
        }
    }

    void stoppingInTheMiddleOfTheSteps() {
        App app;
        app.device.markRange = true;
        QTRY_VERIFY_WITH_TIMEOUT(app.backend->hasSweep(), 5000);
        QVERIFY(app.autoSteps("1", "GHz", "2", "GHz", "0.25", "GHz", "2", 600e3));
        QTRY_COMPARE_WITH_TIMEOUT(app.backend->autoSave()->saved(), 3, 20000);
        app.click("autoSaveButton"); // which says Stop now
        QVERIFY(!app.backend->autoSave()->active());
        QVERIFY2(app.backend->message().contains("stopped. Saved 3 files, 1GHz-1_25GHz_1.csv to 1_25GHz-1_5GHz_1.csv"), qPrintable(app.backend->message()));
        QTest::qWait(1500);
        QCOMPARE(app.outFiles().size(), 3);
        // Started again, every step's numbers go on from its own highest.
        const QVariantMap boxes = stepForm("1", "GHz", "2", "GHz", "0.25", "GHz", 600e3, app.home.filePath("out"), "2");
        const auto plan = app.backend->planAutoSave(boxes, true);
        QVERIFY2(plan["text"].toString().contains("1GHz-1_25GHz_3.csv to 1_75GHz-2GHz_2.csv") && plan["text"].toString().contains("2 steps already have files"),
                 qPrintable(plan["text"].toString()));
        QVERIFY(app.backend->startAutoSave(boxes));
        QTRY_VERIFY_WITH_TIMEOUT(!app.backend->autoSave()->active(), 30000);
        QCOMPARE(app.outFiles(), (QStringList{"1_25GHz-1_5GHz_1.csv", "1_25GHz-1_5GHz_2.csv", "1_25GHz-1_5GHz_3.csv", "1_5GHz-1_75GHz_1.csv", "1_5GHz-1_75GHz_2.csv",
                                              "1_75GHz-2GHz_1.csv", "1_75GHz-2GHz_2.csv", "1GHz-1_25GHz_1.csv", "1GHz-1_25GHz_2.csv", "1GHz-1_25GHz_3.csv",
                                              "1GHz-1_25GHz_4.csv"}));
        for (const QString &name : app.outFiles())
            QVERIFY2(notWhatItSays(app.out(name)).isEmpty(), qPrintable(notWhatItSays(app.out(name))));
    }

    void stepsNeverWriteOverAFile() {
        App app;
        app.device.markRange = true;
        QTRY_VERIFY_WITH_TIMEOUT(app.backend->hasSweep(), 5000);
        QDir().mkpath(app.home.filePath("out"));
        const auto put = [&](const QString &name) { QFile f(app.out(name)); return f.open(QIODevice::WriteOnly) && f.write("mine") == 4; };
        const auto get = [&](const QString &name) { QFile f(app.out(name)); return f.open(QIODevice::ReadOnly) ? f.readAll() : QByteArray(); };
        QVERIFY(put("1_25GHz-1_5GHz_2.csv"));
        QVERIFY(app.autoSteps("1", "GHz", "1.75", "GHz", "0.25", "GHz", "2", 600e3));
        QTRY_COMPARE_WITH_TIMEOUT(app.backend->autoSave()->saved(), 1, 10000);
        QVERIFY(put("1_5GHz-1_75GHz_1.csv")); // someone else's, made while it runs, for a step still to come
        QTRY_VERIFY_WITH_TIMEOUT(!app.backend->autoSave()->active(), 30000);
        QCOMPARE(app.outFiles(), (QStringList{"1_25GHz-1_5GHz_2.csv", "1_25GHz-1_5GHz_3.csv", "1_25GHz-1_5GHz_4.csv", "1_5GHz-1_75GHz_1.csv", "1_5GHz-1_75GHz_2.csv",
                                              "1_5GHz-1_75GHz_3.csv", "1GHz-1_25GHz_1.csv", "1GHz-1_25GHz_2.csv"}));
        QCOMPARE(get("1_25GHz-1_5GHz_2.csv"), QByteArray("mine"));
        QCOMPARE(get("1_5GHz-1_75GHz_1.csv"), QByteArray("mine"));
    }

    void aStepTheTinySACannotUseEndsTheRun() {
        App app;
        app.device.markRange = true;
        app.device.limitHz = 5400000000LL;
        QTRY_VERIFY_WITH_TIMEOUT(app.backend->hasSweep(), 5000);
        QVERIFY(app.autoSteps("5", "GHz", "5.75", "GHz", "0.25", "GHz", "2", 600e3));
        QTRY_VERIFY_WITH_TIMEOUT(!app.backend->autoSave()->active(), 20000);
        QCOMPARE(app.backend->messageKind(), QString("error"));
        const QString message = QString(app.backend->message()).replace(kNbsp, " ");
        QVERIFY2(message.contains("could not use the range 5.25 GHz to 5.5 GHz. It set 5.25 GHz to 5.4 GHz.")
                 && message.contains("Saved 2 files, 5GHz-5_25GHz_1.csv to 5GHz-5_25GHz_2.csv"), qPrintable(message));
        QTest::qWait(800);
        QCOMPARE(app.outFiles(), (QStringList{"5GHz-5_25GHz_1.csv", "5GHz-5_25GHz_2.csv"}));
    }

    void refusesStepsThatMakeNoSense() {
        App app;
        QTRY_VERIFY_WITH_TIMEOUT(app.backend->hasSweep(), 5000);
        const QString good = app.home.path();
        struct Case { const char *start, *stop, *span, *unit, *count, *field, *words; };
        for (const Case &c : {Case{"0.5", "5", "x", "GHz", "1", "span", "not a frequency"}, {"0.5", "5", "", "GHz", "1", "span", "not a frequency"},
                              {"0.5", "5", "0", "GHz", "1", "span", "at least 1 kHz"}, {"0.5", "5", "999", "Hz", "1", "span", "at least 1 kHz"},
                              {"0.5", "5", "4.6", "GHz", "1", "span", "wider than the whole range"}, {"0.5", "5", "250", "GHz", "1", "span", "wider"},
                              {"0.5", "5", "0.44", "MHz", "1", "span", "10,228 steps"}, {"0.5", "5.0000005", "0.25", "GHz", "1", "span", "only 500"},
                              {"5", "0.5", "0.25", "GHz", "1", "range", "below the stop"}, {"0.5", "5", "0.25", "GHz", "0", "count", "each step"},
                              {"0.5", "5", "0.25", "GHz", "", "count", "each step"}, {"0.5", "5", "0.25", "GHz", "1.5", "count", "each step"},
                              {"0.5", "5", "0.25", "GHz", "1000001", "count", "each step"}, {"0.5", "5", "0.25", "GHz", "55556", "count", "1,000,008 files"}}) {
            const auto boxes = stepForm(c.start, "GHz", c.stop, "GHz", c.span, c.unit, 600e3, good, c.count);
            const auto plan = app.backend->planAutoSave(boxes, true);
            const QString why = QString("%1 to %2 by %3 %4, %5 files: ").arg(c.start, c.stop, c.span, c.unit, c.count) + plan["problem"].toString();
            QVERIFY2(plan["field"].toString() == c.field && plan["problem"].toString().replace(kNbsp, " ").contains(c.words), qPrintable(why));
            QVERIFY(!plan["ok"].toBool() && plan["names"].toString().isEmpty());
            QVERIFY(!app.backend->startAutoSave(boxes));
            QCOMPARE(app.backend->messageKind(), QString("error"));
            QVERIFY(!app.backend->autoSave()->active());
        }
        const auto ok = [&](const char *start, const char *stop, const char *span, const char *unit, const char *count) {
            return app.backend->planAutoSave(stepForm(start, "GHz", stop, "GHz", span, unit, 600e3, good, count), true)["ok"].toBool();
        };
        QVERIFY(ok("0.5", "5", "4.5", "GHz", "1"));        // one step, as wide as the range
        QVERIFY(ok("0.5", "5", "0.45", "MHz", "1"));       // exactly 10,000 steps
        QVERIFY(ok("0.5", "5", "0.25", "GHz", "55555"));   // 999,990 files
        QVERIFY(ok("0.5", "5.000001", "0.25", "GHz", "1")); // a last step of 1 kHz
        // Steps need no name, and never go on until stopped.
        QVariantMap boxes = stepForm("0.5", "GHz", "5", "GHz", "0.25", "GHz", 600e3, good, "11");
        boxes["name"] = "a/b";
        boxes["untilStopped"] = true;
        auto plan = app.backend->planAutoSave(boxes, true);
        QVERIFY(plan["ok"].toBool());
        QVERIFY2(plan["text"].toString().contains("Saves 11 files for each of 18 steps, 198 in all: 0_5GHz-0_75GHz_1.csv to 4_75GHz-5GHz_11.csv."),
                 qPrintable(plan["text"].toString()));
        QCOMPARE(plan["names"].toString(), QString("0_5GHz-0_75GHz_1.csv, …"));
        QCOMPARE(plan["steps"].toInt(), 18);
        QVERIFY(!plan["text"].toString().contains("narrower"));
        // Without the box ticked the span means nothing.
        boxes["stepping"] = false;
        boxes["span"] = "x";
        boxes["name"] = "a";
        boxes["untilStopped"] = false;
        plan = app.backend->planAutoSave(boxes, true);
        QVERIFY2(plan["ok"].toBool() && plan["text"].toString().contains("Saves a_1.csv to a_11.csv."), qPrintable(plan["text"].toString()));
        QCOMPARE(plan["steps"].toInt(), 0);
        plan = app.backend->planAutoSave(stepForm("0.5", "GHz", "5.1", "GHz", "0.25", "GHz", 600e3, good, "1"), true);
        QVERIFY2(QString(plan["text"].toString()).replace(kNbsp, " ").contains("Saves a file for each of 19 steps: 0_5GHz-0_75GHz_1.csv to 5GHz-5_1GHz_1.csv. They take about")
                 && QString(plan["text"].toString()).replace(kNbsp, " ").contains("The last step is narrower, 5 GHz to 5.1 GHz."), qPrintable(plan["text"].toString()));
        plan = app.backend->planAutoSave(stepForm("88", "MHz", "108", "MHz", "20", "MHz", 600e3, good, "1"), true);
        QVERIFY2(plan["text"].toString().startsWith("Saves 88MHz-108MHz_1.csv. It takes about"), qPrintable(plan["text"].toString()));
        QCOMPARE(plan["names"].toString(), QString("88MHz-108MHz_1.csv"));
        QVERIFY(app.backend->planAutoSave(stepForm("5", "GHz", "6", "GHz", "0.25", "GHz", 600e3, good, "1"), true)["caution"].toString().contains("5.3"));
        QCOMPARE(app.backend->planAutoSave(stepForm("5", "GHz", "6", "GHz", "0.25", "GHz", 600e3, good, "1"), false)["field"].toString(), QString("tinySA"));
    }

    // Measured on the real one, with spans of 0.25 GHz and an RBW of 600 kHz: a
    // file every 0.70 s below 800 MHz, and every 0.92 to 1.42 s above.
    void theTimeForTheStepsIsAboutRight() {
        App app;
        QTRY_VERIFY_WITH_TIMEOUT(app.backend->hasSweep(), 5000);
        const auto text = [&](const char *start, const char *stop, const char *count) {
            return QString(app.backend->planAutoSave(stepForm(start, "GHz", stop, "GHz", "0.25", "GHz", 600e3, app.home.path(), count), true)["text"].toString()).replace(kNbsp, " ");
        };
        static const QRegularExpression about("take about ([\\d.]+) (s|min)");
        const auto seconds = [&](const char *start, const char *stop, const char *count) {
            const auto match = about.match(text(start, stop, count));
            return match.captured(1).toDouble() * (match.captured(2) == "min" ? 60 : 1);
        };
        const double low = seconds("0.25", "0.75", "10"), high = seconds("2", "2.5", "10"), all = seconds("0.5", "5", "11");
        QVERIFY2(low > 12 && low < 20, qPrintable(QString::number(low)));
        QVERIFY2(high > 19 && high < 31, qPrintable(QString::number(high)));
        QVERIFY2(all > 190 && all < 320, qPrintable(QString::number(all)));
        // The list of RBWs is for one step, not for the whole range.
        const auto time = [&](bool stepping) {
            QVariantMap boxes = stepForm("0.5", "GHz", "5", "GHz", "0.25", "GHz", 600e3, app.home.path(), "1");
            boxes["stepping"] = stepping;
            for (const QVariant &option : app.backend->rbwOptionsFor(boxes))
                if (option.toMap()["hz"].toDouble() == 600e3)
                    return option.toMap()["time"].toString().replace(kNbsp, " ");
            return QString();
        };
        QCOMPARE(time(true), QString("0.7 s"));
        QCOMPARE(time(false), QString("13 s"));
    }

    // A run in steps tells the tinySA many ranges, one after another. A sweep of
    // an earlier one, or an answer about it, may still be on its way.
    void nothingOfAnEarlierStepIsTakenForTheNext() {
        QTemporaryDir dir;
        AutoSave run(dir.filePath("s.ini"), dir.path());
        QSignalSpy orders(&run, &AutoSave::configure), remembered(&run, &AutoSave::remembered);
        AutoSavePlan plan;
        plan.startHz = 100000000;
        plan.stopHz = 400000000;
        plan.rbwHz = 600e3;
        plan.folder = dir.path();
        plan.count = 2;
        plan.spanHz = 100000000;
        plan.startUnit = plan.stopUnit = plan.spanUnit = "MHz";
        run.takeConnection(true);
        run.begin(plan);
        QCOMPARE(remembered.size(), 1);
        QCOMPARE(run.wanted(), 6);
        const auto sweep = [](qint64 start, double level) {
            Sweep s;
            s.range = {start, start + 100000000, 450};
            s.rbwHz = 600e3;
            s.hz = {double(start), double(start + 100000000)};
            s.dbm = {level, level};
            return s;
        };
        const auto answer = [&](qint64 start) {
            run.takeRangeAnswer({start, start + 100000000, 0}, {start, start + 100000000, 450});
            run.takeRbwAnswer(600e3, 600e3);
        };
        const auto ordered = [&](int n, qint64 start) {
            return orders.size() == n && orders.last()[0].toLongLong() == start && orders.last()[1].toLongLong() == start + 100000000
                && orders.last()[2].toDouble() == 600e3;
        };
        QVERIFY(ordered(1, 100000000));
        answer(100000000);
        run.takeSweep(sweep(100000000, -90));
        run.takeSweep(sweep(100000000, -91));
        QCOMPARE(run.saved(), 2);
        QVERIFY(ordered(2, 200000000)); // on to the next step
        run.takeSweep(sweep(100000000, -92)); // still of the first one
        answer(100000000);                    // and a late answer about it
        run.takeSweep(sweep(100000000, -93));
        run.takeSweep(sweep(200000000, -94)); // not before this step is confirmed
        QCOMPARE(run.saved(), 2);
        run.takeRangeAnswer({200000000, 300000000, 0}, {200000000, 300000000, 450});
        run.takeSweep(sweep(200000000, -95)); // half of it is not enough
        QCOMPARE(run.saved(), 2);
        run.takeRbwAnswer(600e3, 600e3);
        run.takeSweep(sweep(200000000, -96));
        QCOMPARE(run.saved(), 3);
        Settings settings; // the range of this step is the right one now, the others are not
        settings.rbwHz = 600e3;
        settings.range = {200000000, 300000000, 450};
        run.takeSettings(settings);
        QCOMPARE(orders.size(), 2);
        settings.range = {100000000, 200000000, 450};
        run.takeSettings(settings);
        QVERIFY(ordered(3, 200000000));
        answer(200000000);
        run.takeSweep(sweep(100000000, -97)); // a sweep of the wrong step puts things right too
        QVERIFY(ordered(4, 200000000));
        answer(200000000);
        Sweep still = sweep(200000000, -98);
        still.frozen = true;
        run.takeSweep(still); // not a new one
        still = sweep(200000000, -98);
        still.sure = false;
        run.takeSweep(still); // not surely a whole one
        QCOMPARE(run.saved(), 3);
        run.takeSweep(sweep(200000000, -99));
        QCOMPARE(run.saved(), 4);
        QVERIFY(ordered(5, 300000000));
        run.takeConnection(false); // between two steps
        run.takeConnection(true);
        QVERIFY(ordered(6, 300000000));
        answer(300000000);
        run.takeSweep(sweep(300000000, -100));
        run.takeSweep(sweep(300000000, -101));
        QVERIFY(!run.active());
        QCOMPARE(orders.size(), 6);
        QCOMPARE(QDir(dir.path()).entryList({"*.csv"}), (QStringList{"100MHz-200MHz_1.csv", "100MHz-200MHz_2.csv", "200MHz-300MHz_1.csv",
                                                                     "200MHz-300MHz_2.csv", "300MHz-400MHz_1.csv", "300MHz-400MHz_2.csv"}));
        const QVector<double> levels{-90, -91, -96, -99, -100, -101};
        for (int i = 0; i < 6; ++i)
            QCOMPARE(readCsv(dir.filePath(QString("%1MHz-%2MHz_%3.csv").arg(i / 2 * 100 + 100).arg(i / 2 * 100 + 200).arg(i % 2 + 1))).dbm.first(), levels[i]);
    }

    // The last range set by hand may still be on its way when the run starts.
    void startsRightAfterTheRangeWasSet() {
        for (int delay = 0; delay <= 120; delay += 15) {
            App app;
            QTRY_VERIFY_WITH_TIMEOUT(app.backend->hasSweep(), 5000);
            QVERIFY(app.backend->applyRange("1", "GHz", "2", "GHz"));
            QTest::qWait(delay);
            QVERIFY(app.autoSave("soon", "1", false, "400", "MHz", "500", "MHz", 300e3));
            QTRY_VERIFY2_WITH_TIMEOUT(!app.backend->autoSave()->active(), qPrintable(QString("after %1 ms").arg(delay)), 5000);
            QCOMPARE(readCsv(app.out("soon_1.csv")).hz.first(), 400e6);
        }
    }

    void theRangeNeverBecomesASingleFrequency() {
        App app;
        QTRY_VERIFY_WITH_TIMEOUT(app.backend->hasSweep(), 5000);
        struct Range { const char *start, *stop; };
        for (const Range &r : {Range{"108", "128"}, {"3000", "4115"}, {"2000", "3000"}, {"88", "108"}, {"0", "88"}, {"88", "350"}, {"100", "200"}, {"0", "5000"}}) {
            QVERIFY(app.backend->applyRange(r.start, "MHz", r.stop, "MHz"));
            QTRY_VERIFY_WITH_TIMEOUT(app.backend->messageKind() == "good", 5000);
            QTRY_COMPARE_WITH_TIMEOUT(app.backend->sweep().range.startHz, qint64(QString(r.start).toLongLong() * 1000000), 5000);
            QCOMPARE(app.backend->sweep().range.stopHz, qint64(QString(r.stop).toLongLong() * 1000000));
            QCOMPARE(app.device.collapses.load(), 0);
        }
    }

    void remembersTheLastSteps() {
        QTemporaryDir dir;
        AutoSavePlan plan;
        plan.startHz = 500000000;
        plan.stopHz = 5000000000;
        plan.rbwHz = 600e3;
        plan.folder = dir.path();
        plan.count = 11;
        plan.spanHz = 250000000;
        plan.startUnit = "MHz";
        plan.stopUnit = plan.spanUnit = "GHz";
        {
            AutoSave first(dir.filePath("s.ini"), dir.path());
            QVERIFY(!first.lastStepping());
            QCOMPARE(first.stepsStopHz(), 0.0); // none yet
            QCOMPARE(first.spanHz(), 250e6);
            QCOMPARE(first.spanUnit(), QString("GHz"));
            first.begin({88000000, 108000000, 100e3, "survey", dir.path(), 0}); // without steps, until stopped
            first.stop();
            first.begin(plan);
            QCOMPARE(first.stepsStartHz(), 5e8); // at once, for the form that is open
            QCOMPARE(first.stepsStartUnit(), QString("MHz"));
            first.stop();
        }
        {
            AutoSave second(dir.filePath("s.ini"), dir.path());
            QVERIFY(second.lastStepping());
            QCOMPARE(second.stepsStartHz(), 5e8);
            QCOMPARE(second.stepsStopHz(), 5e9);
            QCOMPARE(second.stepsStartUnit(), QString("MHz"));
            QCOMPARE(second.stepsStopUnit(), QString("GHz"));
            QCOMPARE(second.spanHz(), 250e6);
            QCOMPARE(second.lastCount(), 11);
            QCOMPARE(second.lastName(), QString("survey")); // what the other kind of run used is kept apart
            QVERIFY(second.lastForever());
            QCOMPARE(second.lastStartHz(), 88e6);
            second.begin({1000000, 2000000, 0, "x", dir.path(), 5});
            second.stop();
        }
        AutoSave third(dir.filePath("s.ini"), dir.path());
        QVERIFY(!third.lastStepping());
        QCOMPARE(third.stepsStopHz(), 5e9); // and the other way round
        QCOMPARE(third.lastStartHz(), 1e6);
        // Nonsense in the file is not taken over.
        {
            QSettings settings(dir.filePath("s.ini"), QSettings::IniFormat);
            settings.setValue("autoSave/stepsStartUnit", "../../x");
            settings.setValue("autoSave/stepsStopUnit", "ghz");
            settings.setValue("autoSave/spanUnit", "");
            settings.setValue("autoSave/spanHz", -5);
            settings.setValue("autoSave/stepsStartHz", 7000000000LL);
        }
        AutoSave fourth(dir.filePath("s.ini"), dir.path());
        for (const QString &unit : {fourth.stepsStartUnit(), fourth.stepsStopUnit(), fourth.spanUnit()})
            QCOMPARE(unit, QString("GHz"));
        QCOMPARE(fourth.spanHz(), 250e6);
        QCOMPARE(fourth.stepsStopHz(), 0.0);
        QCOMPARE(fourth.stepsStartHz(), 0.0);
    }

    void theFormStepsThroughTheRange() {
        App app;
        app.device.markRange = true;
        app.window->resize(1256, 664);
        QTRY_VERIFY_WITH_TIMEOUT(app.backend->hasSweep(), 5000);
        QDir().mkpath(app.home.filePath("out"));
        QTest::keyClick(app.window, Qt::Key_F);
        QTRY_VERIFY(app.item("autoPanel")->isVisible());
        QTest::qWait(60);
        const auto shown = [&](const char *name) { return app.item(name)->isVisible(); };
        const auto words = [&](const char *name) { return app.text(name).replace(kNbsp, " "); };
        app.item("auto.folderField")->setProperty("text", app.home.filePath("out"));
        QVERIFY(!app.item("auto.spanField")->isEnabled() && shown("auto.nameField") && shown("auto.forever") && !shown("autoNames"));
        app.click("auto.step");
        QVERIFY(app.item("auto.spanField")->isEnabled() && !shown("auto.nameField") && !shown("auto.forever") && shown("autoNames"));
        QVERIFY(app.item("auto.spanField")->hasActiveFocus()); // ready to type the span
        QCOMPARE(app.text("auto.spanField"), QString("0.25"));
        QVERIFY(app.item("auto.spanField")->property("wrong").toBool()); // 88 to 108 MHz is not that wide
        QVERIFY2(words("autoWords").contains("The span is wider than the whole range, which is 20 MHz wide."), qPrintable(words("autoWords")));
        QVERIFY(!app.item("auto.runButton")->isEnabled());
        QTest::keyClick(app.window, Qt::Key_Return); // Enter does not start nonsense
        QVERIFY(!app.backend->autoSave()->active());
        app.type("250M"); // over what was there
        app.click("auto.startField");
        app.type("0.5G");
        app.click("auto.stopField");
        app.type("1.35 GHz");
        app.click("auto.countField");
        QCOMPARE(app.text("auto.countField"), QString("10"));
        app.type("2");
        QTRY_VERIFY(app.item("auto.runButton")->isEnabled());
        QCOMPARE(app.text("autoNames"), QString("0_5GHz-0_75GHz_1.csv, …"));
        QVERIFY2(words("autoWords").contains("Saves 2 files for each of 4 steps, 8 in all: 0_5GHz-0_75GHz_1.csv to 1_25GHz-1_35GHz_2.csv.")
                 && words("autoWords").contains("The last step is narrower, 1.25 GHz to 1.35 GHz."), qPrintable(words("autoWords")));
        app.click("auto.runButton");
        QVERIFY(app.backend->autoSave()->active());
        QCOMPARE(app.backend->autoSave()->wanted(), 8);
        // The boxes keep the whole range, whatever the step, in the units typed.
        const auto boxesAre = [&](const QStringList &values) {
            return QStringList{app.text("auto.startField"), app.item("auto.startUnit")->property("currentText").toString(), app.text("auto.stopField"),
                               app.item("auto.stopUnit")->property("currentText").toString(), app.text("auto.spanField"),
                               app.item("auto.spanUnit")->property("currentText").toString()} == values;
        };
        const QStringList typed{"0.5", "GHz", "1.35", "GHz", "250", "MHz"};
        QVERIFY(boxesAre(typed));
        QTRY_VERIFY_WITH_TIMEOUT(words("autoWords").contains("step 2 of 4, 0.75 GHz to 1 GHz"), 15000);
        QVERIFY(words("messageText").contains("step 2 of 4"));
        QCOMPARE(app.text("autoNames"), QString("0_5GHz-0_75GHz_1.csv, …"));
        QVERIFY(boxesAre(typed));
        for (const char *name : {"auto.step", "auto.spanField", "auto.spanUnit", "auto.startField", "auto.countField", "auto.browse"})
            QVERIFY2(!app.item(name)->isEnabled(), name);
        QCOMPARE(app.backend->describe("auto.span")["now"].toString(), QString("Locked while auto save is running."));
        QTRY_VERIFY_WITH_TIMEOUT(!app.backend->autoSave()->active(), 40000);
        QCOMPARE(app.outFiles().size(), 8);
        for (const QString &name : app.outFiles())
            QVERIFY2(notWhatItSays(app.out(name)).isEmpty(), qPrintable(notWhatItSays(app.out(name))));
        QVERIFY(boxesAre(typed));
        QVERIFY(app.item("auto.step")->property("checked").toBool());
        QCOMPARE(app.text("autoNames"), QString("0_5GHz-0_75GHz_3.csv, …")); // ready for the next
        QVERIFY2(words("autoWords").contains("4 steps already have files there."), qPrintable(words("autoWords")));
        // The main settings show the step the tinySA is set to.
        QCOMPARE(app.text("startField"), QString("1.25"));
        // Escape brings the steps back, not the last step.
        app.click("auto.startField");
        app.type("9");
        QTest::keyClick(app.window, Qt::Key_Escape);
        QVERIFY(boxesAre(typed));
        // Without steps the form goes by the range in use again, and back.
        app.click("auto.step");
        QVERIFY(shown("auto.nameField") && shown("auto.forever"));
        QCOMPARE(app.text("auto.startField"), QString("1.25"));
        QCOMPARE(app.text("auto.stopField"), QString("1.35"));
        app.click("auto.step");
        QVERIFY(boxesAre(typed));
        // Enter in the span box starts it too, and F and Enter stop it.
        QTest::keyClick(app.window, Qt::Key_Return);
        QVERIFY(app.backend->autoSave()->active());
        QTRY_VERIFY_WITH_TIMEOUT(app.backend->autoSave()->saved() >= 1, 15000);
        QTest::keyClick(app.window, Qt::Key_F);
        QTRY_VERIFY(!app.item("autoPanel")->isVisible());
        QTest::keyClick(app.window, Qt::Key_F);
        QTest::qWait(60);
        QTest::keyClick(app.window, Qt::Key_Return);
        QVERIFY(!app.backend->autoSave()->active());
        // Opened again, it starts at the first box.
        QTest::keyClick(app.window, Qt::Key_Escape);
        QTest::keyClick(app.window, Qt::Key_F);
        QTRY_VERIFY(!app.item("autoPanel")->isVisible());
        QTest::keyClick(app.window, Qt::Key_F);
        QTRY_VERIFY(app.item("auto.startField")->hasActiveFocus());
        QVERIFY2(app.warnings.isEmpty(), qPrintable(app.warnings.join('\n')));
    }

    // The next time Tinyview is opened, the form is as the last run left it.
    void theFormStartsWithTheLastSteps() {
        QTemporaryDir dir;
        {
            AutoSave run(dir.filePath("settings.ini"), dir.path());
            AutoSavePlan plan;
            plan.startHz = 500000000;
            plan.stopHz = 5000000000;
            plan.rbwHz = 600e3;
            plan.folder = dir.path();
            plan.count = 11;
            plan.spanHz = 250000000;
            plan.startUnit = plan.stopUnit = plan.spanUnit = "GHz";
            run.begin(plan);
            run.stop();
        }
        App app(true, dir.filePath("settings.ini"));
        app.window->resize(1256, 664);
        QTRY_VERIFY_WITH_TIMEOUT(app.backend->hasSweep(), 5000);
        app.window->setProperty("autoVisible", true);
        QTest::qWait(80);
        QVERIFY(app.item("auto.step")->property("checked").toBool());
        QCOMPARE(app.text("auto.startField"), QString("0.5")); // not "500" with "MHz", so the files are called the same again
        QCOMPARE(app.item("auto.startUnit")->property("currentText").toString(), QString("GHz"));
        QCOMPARE(app.text("auto.stopField"), QString("5"));
        QCOMPARE(app.text("auto.spanField"), QString("0.25"));
        QCOMPARE(app.text("auto.countField"), QString("11"));
        QCOMPARE(app.text("autoNames"), QString("0_5GHz-0_75GHz_1.csv, …"));
        QVERIFY2(app.text("autoWords").contains("198 in all: 0_5GHz-0_75GHz_1.csv to 4_75GHz-5GHz_11.csv"), qPrintable(app.text("autoWords")));
        // A range set elsewhere does not move it.
        QVERIFY(app.backend->applyRange("2", "GHz", "3", "GHz"));
        QTRY_COMPARE_WITH_TIMEOUT(app.backend->sweep().range.startHz, 2000000000LL, 5000);
        QCOMPARE(app.text("auto.startField"), QString("0.5"));
        app.click("auto.step");
        QCOMPARE(app.text("auto.startField"), QString("2"));
        QCOMPARE(app.text("auto.stopField"), QString("3"));
    }

    // Ticked for the first time, both ends are shown in the same unit, so that
    // the names do not mix two unless someone chooses so.
    void theFirstStepsUseOneUnit() {
        App app;
        app.window->resize(1256, 664);
        QTRY_VERIFY_WITH_TIMEOUT(app.backend->hasSweep(), 5000);
        QVERIFY(app.backend->applyRange("500", "MHz", "5", "GHz"));
        QTRY_COMPARE_WITH_TIMEOUT(app.backend->sweep().range.startHz, 500000000LL, 5000);
        app.window->setProperty("autoVisible", true);
        QTest::qWait(80);
        app.item("auto.folderField")->setProperty("text", app.home.path());
        QCOMPARE(app.text("auto.startField"), QString("500"));
        app.click("auto.step");
        QCOMPARE(app.text("auto.startField"), QString("0.5"));
        QCOMPARE(app.item("auto.startUnit")->property("currentText").toString(), QString("GHz"));
        QCOMPARE(app.text("auto.stopField"), QString("5"));
        QCOMPARE(app.text("autoNames"), QString("0_5GHz-0_75GHz_1.csv, …"));
        // The boxes' units are what the names go by.
        app.item("auto.startUnit")->setProperty("currentIndex", 1);
        QMetaObject::invokeMethod(app.item("auto.startUnit"), "activated", Q_ARG(int, 1));
        QTRY_COMPARE(app.text("autoNames"), QString("0_5MHz-0_2505GHz_1.csv, …")); // each end in its own
    }

    // A start of 0 Hz, which the tinySA has when it is switched on, is a range
    // like any other.
    void theFormKnowsARangeFromZero() {
        App app;
        app.window->resize(1256, 664);
        QTRY_VERIFY_WITH_TIMEOUT(app.backend->hasSweep(), 5000);
        QVERIFY(app.autoSave("x", "1")); // so that there is a last run to mistake for it
        QTRY_VERIFY_WITH_TIMEOUT(!app.backend->autoSave()->active(), 10000);
        QVERIFY(app.backend->applyRange("0", "MHz", "800", "MHz"));
        QTRY_COMPARE_WITH_TIMEOUT(app.backend->sweep().range.stopHz, 800000000LL, 5000);
        app.window->setProperty("autoVisible", true);
        QTest::qWait(80);
        QCOMPARE(app.text("auto.startField"), QString("0"));
        QCOMPARE(app.text("auto.stopField"), QString("800"));
    }

    void theFormRunsIt() {
        App app;
        app.window->resize(1256, 664);
        QTRY_VERIFY_WITH_TIMEOUT(app.backend->hasSweep(), 5000);
        QDir().mkpath(app.home.filePath("out"));
        QVERIFY(!app.item("autoPanel")->isVisible());
        QTest::keyClick(app.window, Qt::Key_F);
        QTRY_VERIFY(app.item("autoPanel")->isVisible());
        QTest::qWait(60);
        QCOMPARE(app.text("auto.startField"), QString("88")); // starts with what is in use
        QCOMPARE(app.text("auto.stopField"), QString("108"));
        app.click("auto.startField");
        app.type("3.0G");
        app.click("auto.stopField");
        app.type("4.115G");
        app.click("auto.nameField");
        app.type("survey.csv"); // the ending is understood
        app.click("auto.browse");
        QCOMPARE(app.picker->askedFolder.size(), 1);
        app.picker->pickFolder(app.home.filePath("out"));
        QCOMPARE(app.text("auto.folderField"), shortPath(app.home.filePath("out")));
        app.click("auto.countField");
        app.type("3");
        app.click("auto.rbwChoice");
        auto *popup = app.item("auto.rbwChoice")->property("popup").value<QObject *>();
        QTRY_VERIFY(popup->property("opened").toBool());
        QTest::qWait(250);
        QPointF row(-1, -1);
        for (int y = 0; y < app.window->height() && row.x() < 0; y += 4)
            for (int x = 0; x < app.window->width(); x += 8) {
                const auto hit = app.guide->hitAt({double(x), double(y)});
                if (hit.key == "auto.rbw.option" && hit.arg.toMap()["hz"].toDouble() == 600e3) { row = {double(x + 4), double(y + 4)}; break; }
            }
        QVERIFY(row.x() > 0);
        QTest::mouseClick(app.window, Qt::LeftButton, {}, row.toPoint());
        QTRY_VERIFY(!popup->property("visible").toBool()); // it fades out over the button that comes next
        QVERIFY2(app.text("autoWords").contains("survey_1.csv to survey_3.csv"), qPrintable(app.text("autoWords")));
        QVERIFY(app.item("auto.runButton")->isEnabled());
        Kept kept(app.backend.get());
        app.click("auto.runButton");
        QVERIFY(app.backend->autoSave()->active());
        QCOMPARE(app.text("auto.runButton"), QString("Stop saving"));
        QCOMPARE(app.text("autoSaveButton"), QString("Stop saving"));
        QTRY_VERIFY_WITH_TIMEOUT(app.text("autoWords").contains("1 of 3"), 8000);
        QVERIFY(app.text("messageText").contains("survey_1.csv"));
        QVERIFY(app.item("autoPanel")->property("plan").value<QJSValue>().toVariant().toMap()["text"].toString().isEmpty()
                && app.item("autoPanel")->property("plan").toMap()["text"].toString().isEmpty()); // the folder is left alone
        app.click("autoClose"); // hiding the form is not stopping the run
        QTRY_VERIFY(!app.item("autoPanel")->isVisible());
        QVERIFY(app.backend->autoSave()->active());
        QCOMPARE(app.text("autoSaveButton"), QString("Stop saving"));
        QTest::keyClick(app.window, Qt::Key_F);
        QTRY_VERIFY(app.item("autoPanel")->isVisible());
        QTest::qWait(60);
        QTRY_VERIFY_WITH_TIMEOUT(!app.backend->autoSave()->active(), 15000);
        QCOMPARE(app.outFiles(), (QStringList{"survey_1.csv", "survey_2.csv", "survey_3.csv"}));
        for (int i = 0; i < 3; ++i) {
            VERIFY_FILE(app.out(QString("survey_%1.csv").arg(i + 1)), kept.sweeps[i]);
            QCOMPARE(kept.sweeps[i].hz.first(), 3e9);
            QCOMPARE(kept.sweeps[i].rbwHz, 600e3);
        }
        QCOMPARE(app.text("autoSaveButton"), QString("Auto save"));
        QVERIFY2(app.text("autoWords").contains("survey_4.csv to survey_6.csv"), qPrintable(app.text("autoWords"))); // ready for the next
        QVERIFY(app.text("messageText").contains("finished"));
        // Without a limit, and stopped from the keyboard.
        app.click("auto.forever");
        QVERIFY(!app.item("auto.countField")->isEnabled());
        QVERIFY(app.text("autoWords").contains("until you press Stop"));
        app.click("auto.nameField");
        QTest::keyClick(app.window, Qt::Key_Return); // Enter starts it too
        QVERIFY(app.backend->autoSave()->active());
        QTRY_VERIFY_WITH_TIMEOUT(app.backend->autoSave()->saved() >= 2, 10000);
        QTest::keyClick(app.window, Qt::Key_F);
        QTRY_VERIFY(!app.item("autoPanel")->isVisible()); // closing the form does not end it
        QVERIFY(app.backend->autoSave()->active());
        QTest::keyClick(app.window, Qt::Key_F);
        QTest::qWait(60);
        QTest::keyClick(app.window, Qt::Key_Return);
        QVERIFY(!app.backend->autoSave()->active());
        QVERIFY2(app.warnings.isEmpty(), qPrintable(app.warnings.join('\n')));
    }

    void theFormShowsWhatIsWrong() {
        App app;
        app.window->resize(1256, 664);
        QTRY_VERIFY_WITH_TIMEOUT(app.backend->hasSweep(), 5000);
        QTest::keyClick(app.window, Qt::Key_F);
        QTest::qWait(80);
        const auto wrong = [&](const char *name) { return app.item(name)->property("wrong").toBool(); };
        QVERIFY(app.item("auto.runButton")->isEnabled());
        app.item("auto.folderField")->setProperty("text", "/no/such/place");
        QTRY_VERIFY(wrong("auto.folderField") && !wrong("auto.nameField"));
        QVERIFY(!app.item("auto.runButton")->isEnabled());
        QVERIFY(app.text("autoWords").contains("does not exist"));
        app.item("auto.folderField")->setProperty("text", app.home.path());
        QTRY_VERIFY(app.item("auto.runButton")->isEnabled());
        app.item("auto.countField")->setProperty("text", "0");
        QTRY_VERIFY(wrong("auto.countField"));
        app.item("auto.countField")->setProperty("text", "2");
        app.click("auto.stopField");
        app.type("1k");
        QTRY_VERIFY(wrong("auto.stopField") && wrong("auto.startField"));
        QTest::keyClick(app.window, Qt::Key_Return); // Enter does not start nonsense
        QVERIFY(!app.backend->autoSave()->active());
        QTest::keyClick(app.window, Qt::Key_Escape);
        QTRY_VERIFY(app.item("auto.runButton")->isEnabled());
        // A file that appears is counted at once when the form is opened again.
        QFile f(app.home.filePath("sweep_41.csv"));
        QVERIFY(f.open(QIODevice::WriteOnly));
        QTest::keyClick(app.window, Qt::Key_F);
        QTest::keyClick(app.window, Qt::Key_F);
        QTRY_VERIFY2(app.text("autoWords").contains("sweep_42.csv"), qPrintable(app.text("autoWords")));
    }

    void theFormWorksWithoutATinySA() {
        App app(false);
        app.window->resize(1256, 664);
        QTest::keyClick(app.window, Qt::Key_F);
        QTest::qWait(80);
        app.item("auto.folderField")->setProperty("text", app.home.path());
        QVERIFY(!app.item("auto.runButton")->isEnabled());
        app.click("auto.startField");
        app.type("2G");
        app.click("auto.stopField");
        app.type("4G");
        QTRY_VERIFY2(app.text("autoWords").contains("Connect the tinySA"), qPrintable(app.text("autoWords")));
        QVERIFY(app.text("autoWords").contains("sweep_1.csv to sweep_10.csv")); // it already says what it would do
        app.path = app.device.path();
        QTRY_VERIFY_WITH_TIMEOUT(app.backend->hasSweep(), 6000);
        QCOMPARE(app.text("auto.startField"), QString("2G")); // what was typed is kept
        QTRY_VERIFY(app.item("auto.runButton")->isEnabled());
    }

    void remembersTheLastRun() {
        QTemporaryDir dir;
        QVERIFY(QDir(dir.path()).mkdir("data"));
        {
            AutoSave first(dir.filePath("s.ini"), dir.path());
            QCOMPARE(first.lastName(), QString("sweep"));
            QCOMPARE(first.lastFolder(), shortPath(dir.path()));
            QCOMPARE(first.lastCount(), 10);
            QVERIFY(!first.lastForever());
            first.begin({2000000000, 4000000000, 300e3, "survey", dir.filePath("data"), 25});
            first.stop();
        }
        {
            AutoSave second(dir.filePath("s.ini"), dir.path());
            QCOMPARE(second.lastName(), QString("survey"));
            QCOMPARE(second.lastFolder(), shortPath(dir.filePath("data")));
            QCOMPARE(second.lastCount(), 25);
            QCOMPARE(second.lastStartHz(), 2e9);
            QCOMPARE(second.lastStopHz(), 4e9);
            QCOMPARE(second.lastRbwHz(), 300e3);
            second.begin({1, 2000, 0, "x", dir.filePath("data"), 0});
            second.stop();
        }
        QVERIFY(QDir(dir.filePath("data")).removeRecursively());
        AutoSave third(dir.filePath("s.ini"), dir.path());
        QVERIFY(third.lastForever());
        QCOMPARE(third.lastCount(), 25);
        QCOMPARE(third.lastFolder(), shortPath(dir.path())); // the old one is gone
    }

    void keepsGoingForThousandsOfFiles() {
        QTemporaryDir dir;
        AutoSave run(dir.filePath("s.ini"), dir.path());
        run.takeConnection(true);
        run.begin({88000000, 108000000, 100e3, "many", dir.path(), 3000});
        Sweep sweep;
        sweep.range = {88000000, 108000000, 450};
        sweep.rbwHz = 100e3;
        for (int i = 0; i < 450; ++i) {
            sweep.hz << 88e6 + i * 44543;
            sweep.dbm << -90.03125;
        }
        run.takeSweep(sweep); // before the tinySA has confirmed anything
        QCOMPARE(run.saved(), 0);
        run.takeRangeAnswer({88000000, 108000000, 0}, {88000000, 108000000, 450});
        run.takeSweep(sweep);
        QCOMPARE(run.saved(), 0);
        run.takeRbwAnswer(100e3, 100e3);
        for (int i = 0; i < 3100; ++i) {
            sweep.dbm[0] = -i / 32.0;
            run.takeSweep(sweep);
        }
        QVERIFY(!run.active());
        QCOMPARE(run.saved(), 3000);
        QCOMPARE(QDir(dir.path()).entryList({"many_*.csv"}).size(), 3000);
        for (const int n : {1, 9, 10, 999, 1000, 3000})
            QCOMPARE(readCsv(dir.filePath(QString("many_%1.csv").arg(n))).dbm.first(), -(n - 1) / 32.0);
        QVERIFY(!QFile::exists(dir.filePath("many_3001.csv")));
    }

    void asksAgainWhenAnAnswerIsLost() {
        QTemporaryDir dir;
        AutoSave run(dir.filePath("s.ini"), dir.path());
        QSignalSpy orders(&run, &AutoSave::configure);
        run.takeConnection(true);
        run.begin({88000000, 108000000, 100e3, "a", dir.path(), 2});
        QCOMPARE(orders.size(), 1);
        run.takeRangeAnswer({1, 2, 0}, {1, 2, 450}); // an answer to something else
        run.takeRbwAnswer(300e3, 300e3);
        run.takeRangeAnswer({88000000, 108000000, 0}, {88000000, 108000000, 450});
        QTRY_COMPARE_WITH_TIMEOUT(orders.size(), 2, 12000); // the RBW was never answered
        run.takeRangeAnswer({88000000, 108000000, 0}, {88000000, 108000000, 450});
        run.takeRbwAnswer(100e3, 100e3);
        QTest::qWait(100);
        QCOMPARE(orders.size(), 2);
        // Gone and back: both settings are sent again.
        run.takeConnection(false);
        run.takeConnection(true);
        QCOMPARE(orders.size(), 3);
        Sweep early; // with the right settings, but from before they were confirmed again
        early.range = {88000000, 108000000, 450};
        early.rbwHz = 100e3;
        early.hz = {88e6, 108e6};
        early.dbm = {-90, -91};
        run.takeSweep(early);
        QCOMPARE(run.saved(), 0);
        QCOMPARE(orders.size(), 3);
        run.takeRangeAnswer({88000000, 108000000, 0}, {88000000, 108000000, 450});
        run.takeRbwAnswer(100e3, 100e3);
        // A sweep of something else is not saved, and puts things right.
        Sweep other;
        other.range = {1000000, 2000000, 450};
        other.rbwHz = 100e3;
        run.takeSweep(other);
        QCOMPARE(run.saved(), 0);
        QCOMPARE(orders.size(), 4);
        run.takeRangeAnswer({88000000, 108000000, 0}, {88000000, 108000000, 450});
        run.takeRbwAnswer(100e3, 100e3);
        other = early; // the right range this time, with another filter
        other.rbwHz = 30e3;
        run.takeSweep(other);
        QCOMPARE(run.saved(), 0);
        QCOMPARE(orders.size(), 5);
        run.takeRangeAnswer({88000000, 108000000, 0}, {88000000, 108000000, 450});
        run.takeRbwAnswer(100e3, 30e3); // not the filter that was asked for
        QVERIFY(!run.active());
    }

    void asksBeforeARunIsEndedByQuitting() {
        App app;
        QTRY_VERIFY_WITH_TIMEOUT(app.backend->hasSweep(), 5000);
        QSignalSpy quit(app.engine.get(), &QQmlEngine::quit);
        QVERIFY(app.autoSave("q", "", true));
        QTRY_VERIFY_WITH_TIMEOUT(app.backend->autoSave()->saved() >= 1, 10000);
        QTest::keyClick(app.window, Qt::Key_Q);
        QTRY_VERIFY(app.item("quitDialog")->isVisible());
        QCOMPARE(quit.size(), 0);
        QTest::keyClick(app.window, Qt::Key_Escape);
        QTRY_VERIFY(!app.item("quitDialog")->isVisible());
        QVERIFY(app.backend->autoSave()->active());
        app.window->close(); // by the window manager
        QTRY_VERIFY(app.item("quitDialog")->isVisible());
        QVERIFY(app.window->isVisible());
        QTest::keyClick(app.window, Qt::Key_Return); // the safe answer is the one at hand
        QTRY_VERIFY(!app.item("quitDialog")->isVisible());
        QVERIFY(app.backend->autoSave()->active());
        const int before = app.backend->autoSave()->saved();
        QTRY_VERIFY_WITH_TIMEOUT(app.backend->autoSave()->saved() > before, 6000); // it went on
        QTest::keyClick(app.window, Qt::Key_Q);
        QTRY_VERIFY(app.item("quitDialog")->isVisible());
        app.click("quitButton");
        QCOMPARE(quit.size(), 1);
        QVERIFY(!app.backend->autoSave()->active());
    }

    void quitsAtOnceWithoutARun() {
        App app;
        QSignalSpy quit(app.engine.get(), &QQmlEngine::quit);
        QTRY_VERIFY_WITH_TIMEOUT(app.backend->hasSweep(), 5000);
        QTest::keyClick(app.window, Qt::Key_Q);
        QCOMPARE(quit.size(), 1);
        QVERIFY(!app.item("quitDialog")->isVisible());
    }

    void theQuestionGoesAwayWhenTheRunEnds() {
        App app;
        QTRY_VERIFY_WITH_TIMEOUT(app.backend->hasSweep(), 5000);
        QVERIFY(app.autoSave("q", "2"));
        QTest::keyClick(app.window, Qt::Key_Q);
        QTRY_VERIFY(app.item("quitDialog")->isVisible());
        QTRY_VERIFY_WITH_TIMEOUT(!app.backend->autoSave()->active(), 10000);
        QTRY_VERIFY(!app.item("quitDialog")->isVisible());
        QCOMPARE(app.outFiles().size(), 2);
    }

    void onePanelAtATime() {
        App app;
        app.window->resize(1256, 664);
        QTRY_VERIFY_WITH_TIMEOUT(app.backend->hasSweep(), 5000);
        app.click("tableButton");
        QTRY_VERIFY(app.item("table")->isVisible());
        app.click("autoSaveButton");
        QTRY_VERIFY(app.item("autoPanel")->isVisible() && !app.item("table")->isVisible());
        QVERIFY(app.item("plot")->isVisible()); // beside it there is still the plot
        const auto rect = [&](const char *n) { auto *i = app.item(n); return i->mapRectToScene(QRectF(0, 0, i->width(), i->height())); };
        for (const char *name : {"plot", "startField", "stopField", "setButton", "rbwChoice", "topField"})
            QVERIFY2(!rect(name).intersects(rect("autoPanel")), name);
        app.window->resize(600, 500); // no room for both
        QTest::qWait(100);
        QVERIFY(app.item("autoPanel")->isVisible() && !app.item("plot")->isVisible());
        QTest::keyClick(app.window, Qt::Key_Escape); // out of the name box
        QTest::keyClick(app.window, Qt::Key_T);
        QTRY_VERIFY(!app.item("autoPanel")->isVisible() && app.item("plot")->isVisible());
    }

    void theFormIsWholeAtEverySize() {
        for (const QSize size : {QSize(1256, 664), QSize(900, 664), QSize(899, 664), QSize(621, 328), QSize(306, 670), QSize(363, 670), QSize(560, 420), QSize(1900, 1040)}) {
            App app;
            app.window->resize(size);
            QTRY_VERIFY_WITH_TIMEOUT(app.backend->hasSweep(), 5000);
            app.window->setProperty("autoVisible", true);
            QTest::qWait(120);
            const QRectF frame(QPointF(0, 0), QSizeF(size));
            const auto rect = [&](const char *n) { auto *i = app.item(n); return i->mapRectToScene(QRectF(0, 0, i->width(), i->height())); };
            for (const char *name : {"autoPanel", "auto.runButton", "autoClose", "autoWords"})
                QVERIFY2(frame.contains(rect(name)), qPrintable(QString("%1 at %2x%3").arg(name).arg(size.width()).arg(size.height())));
            QList<QPair<QString, QRectF>> taken;
            for (const char *name : {"auto.startField", "auto.startUnit", "auto.stopField", "auto.stopUnit", "auto.rbwChoice", "auto.nameField",
                                     "auto.folderField", "auto.browse", "auto.countField", "auto.forever"}) {
                const QRectF at = rect(name);
                QVERIFY2(at.left() >= rect("autoPanel").left() && at.right() <= rect("autoPanel").right() + 0.5,
                         qPrintable(QString("%1 at %2x%3").arg(name).arg(size.width()).arg(size.height())));
                for (const auto &other : taken)
                    QVERIFY2(!at.intersects(other.second), qPrintable(QString("%1 on %2 at %3").arg(name, other.first).arg(size.width())));
                taken.append({name, at});
            }
            // Every box can be brought into view from the keyboard.
            for (const char *name : {"auto.nameField", "auto.folderField", "auto.countField"}) {
                QMetaObject::invokeMethod(app.item(name), "forceActiveFocus");
                QTest::qWait(30);
                const QRectF at = rect(name), form = rect("autoForm");
                QVERIFY2(at.top() >= form.top() - 1 && at.bottom() <= form.bottom() + 1,
                         qPrintable(QString("%1 at %2x%3").arg(name).arg(size.width()).arg(size.height())));
            }
            QVERIFY(undefinedPlace(app, 4).isEmpty());
        }
    }

    void everythingInTheFormCanBePointedAt() {
        App app;
        app.window->resize(1256, 800);
        QTRY_VERIFY_WITH_TIMEOUT(app.backend->hasSweep(), 5000);
        app.window->setProperty("autoVisible", true);
        QTest::qWait(120);
        const auto idle = keysOnScreen(app, 3);
        for (const char *key : {"auto.run", "auto.close", "auto.start", "auto.stop", "auto.rbw", "auto.name", "auto.folder", "auto.browse",
                                "auto.count", "auto.forever", "auto.plan", "auto.start.button", "unit.MHz"})
            QVERIFY2(idle.contains(key), key);
        app.item("auto.nameField")->setProperty("text", "");
        QTest::qWait(40);
        QVERIFY(keysOnScreen(app, 3).contains("auto.problem"));
        app.item("auto.nameField")->setProperty("text", "x");
        QVERIFY(app.autoSave("x", "500"));
        QTest::qWait(60);
        const auto running = keysOnScreen(app, 2);
        for (const char *key : {"auto.progress", "auto.stop.button", "auto.button"})
            QVERIFY2(running.contains(key), key);
        QTest::keyClick(app.window, Qt::Key_Q);
        QTest::qWait(60);
        const auto quit = keysOnScreen(app, 3);
        for (const char *key : {"quit", "quit.keep", "quit.quit"})
            QVERIFY2(quit.contains(key), key);
    }

#ifdef Q_OS_LINUX
    void asksTheDesktopForAFolder() {
        PrivateBus bus;
        QVERIFY(!bus.address.isEmpty());
        FakePortal portal(bus.connect("portal3"));
        QVERIFY(portal.ok());
        PortalFilePicker picker(bus.connect("app3"), nullptr);
        QSignalSpy chosen(&picker, &FilePicker::chosen), folder(&picker, &FilePicker::folderChosen), canceled(&picker, &FilePicker::canceled);
        picker.chooseFolder("/tmp/some folder");
        QTRY_COMPARE(portal.calls, 1);
        QCOMPARE(portal.method, QString("OpenFile"));
        QCOMPARE(portal.options.value("directory").toBool(), true);
        QCOMPARE(portal.options.value("directory").typeId(), QMetaType::Bool);
        QCOMPARE(portal.options.value("multiple").toBool(), false);
        QCOMPARE(portal.folder, QByteArray("/tmp/some folder", 17));
        portal.respond(0, {{"uris", QStringList{"file:///tmp/some%20folder/d%C3%A9"}}});
        QTRY_COMPARE(folder.size(), 1);
        QCOMPARE(folder[0][0].toString(), QString("/tmp/some folder/dé"));
        QCOMPARE(chosen.size(), 0); // a folder is not a file to write
        picker.chooseFolder("/tmp");
        QTRY_COMPARE(portal.calls, 2);
        portal.respond(1, {});
        QTRY_COMPARE(canceled.size(), 1);
        picker.saveCsv("/tmp/a.csv"); // and a file is not a folder
        QTRY_COMPARE(portal.calls, 3);
        QCOMPARE(portal.method, QString("SaveFile"));
        portal.respond(0, {{"uris", QStringList{"file:///tmp/a.csv"}}});
        QTRY_COMPARE(chosen.size(), 1);
        QCOMPARE(folder.size(), 1);
    }

#endif

    void browseStartsWhereTheFolderIs() {
        App app;
        QVERIFY(QDir(app.home.path()).mkdir("here"));
        app.backend->chooseFolder(app.home.filePath("here"));
        QCOMPARE(app.picker->askedFolder.last(), app.home.filePath("here"));
        app.backend->chooseFolder("/no/such/place");
        QVERIFY(QFileInfo(app.picker->askedFolder.last()).isDir());
    }

#ifdef Q_OS_LINUX
    void asksTheDesktopWhereToSave() {
        PrivateBus bus;
        QVERIFY(!bus.address.isEmpty());
        FakePortal portal(bus.connect("portal1"));
        QVERIFY(portal.ok());
        PortalFilePicker picker(bus.connect("app1"), nullptr);
        QSignalSpy chosen(&picker, &FilePicker::chosen), canceled(&picker, &FilePicker::canceled), failed(&picker, &FilePicker::failed);

        picker.saveCsv("/tmp/some folder/2026-11-30_é.csv");
        QTRY_COMPARE(portal.calls, 1);
        QCOMPARE(portal.options.value("current_name").toString(), QString("2026-11-30_é.csv"));
        QCOMPARE(portal.folder, QByteArray("/tmp/some folder", 17)); // ends with a zero byte, as the portal wants
        QCOMPARE(portal.filterSignature, QString("a(sa(us))"));
        QCOMPARE(portal.options.value("accept_label").toString(), QString("Save"));
        portal.respond(0, {{"uris", QStringList{"file:///tmp/some%20folder/x%20%C3%A9.csv"}}});
        QTRY_COMPARE(chosen.size(), 1);
        QCOMPARE(chosen[0][0].toString(), QString("/tmp/some folder/x é.csv"));

        picker.saveCsv("/tmp/b.csv");
        QTRY_COMPARE(portal.calls, 2);
        portal.respond(1, {});
        QTRY_COMPARE(canceled.size(), 1);

        portal.ownPath = true; // an old portal answers somewhere else
        picker.saveCsv("/tmp/c.csv");
        QTRY_COMPARE(portal.calls, 3);
        QTest::qWait(100);
        portal.respond(0, {{"uris", QStringList{"file:///tmp/c.csv"}}});
        QTRY_COMPARE(chosen.size(), 2);
        portal.ownPath = false;

        // A dialog that never answered does not block the next one, and its
        // late answer is not taken for the new one's.
        picker.saveCsv("/tmp/d.csv");
        QTRY_COMPARE(portal.calls, 4);
        const QString stale = portal.lastPath;
        picker.saveCsv("/tmp/e.csv");
        QTRY_COMPARE(portal.calls, 5);
        const QString current = portal.lastPath;
        QVERIFY(stale != current);
        portal.lastPath = stale;
        portal.respond(0, {{"uris", QStringList{"file:///tmp/d.csv"}}});
        QTest::qWait(150);
        QCOMPARE(chosen.size(), 2);
        portal.lastPath = current;
        portal.respond(0, {{"uris", QStringList{"file:///tmp/e.csv"}}});
        QTRY_COMPARE(chosen.size(), 3);
        QCOMPARE(chosen[2][0].toString(), QString("/tmp/e.csv"));

        picker.saveCsv("/tmp/f.csv");
        QTRY_COMPARE(portal.calls, 6);
        portal.respond(0, {{"uris", QStringList{"sftp://elsewhere/f.csv"}}});
        QTRY_COMPARE(failed.size(), 1);
        QCOMPARE(chosen.size(), 3);
    }

    void saysSoWhenThereIsNoDialog() {
        PrivateBus bus; // a desktop without that service
        QVERIFY(!bus.address.isEmpty());
        PortalFilePicker picker(bus.connect("app2"), nullptr);
        QSignalSpy failed(&picker, &FilePicker::failed);
        picker.saveCsv("/tmp/a.csv");
        QTRY_COMPARE_WITH_TIMEOUT(failed.size(), 1, 30000);
        QVERIFY(failed[0][0].toString().startsWith("The file dialog"));
        // Nothing was started to answer the call.
        const QDBusConnection look = bus.connect("look2");
        const QStringList names = QDBusReply<QStringList>(look.interface()->registeredServiceNames()).value();
        for (const auto &name : names)
            QVERIFY2(name.startsWith(':') || name == "org.freedesktop.DBus", qPrintable(name));
        QVERIFY(QDBusReply<QStringList>(look.interface()->call("ListActivatableNames")).value().filter("portal").isEmpty());
        PortalFilePicker none(QDBusConnection("not a bus"), nullptr);
        QSignalSpy failedToo(&none, &FilePicker::failed);
        none.saveCsv("/tmp/a.csv");
        QTRY_COMPARE(failedToo.size(), 1);
    }

#endif

    // Windows and macOS list serial ports rather than naming the tinySA.
    void findsTheTinySAAmongSerialPorts() {
        const Port windows{"COM5", 0x0483, 0x5740, "Microsoft", "USB Serial Device"};
        const Port macCu{"/dev/cu.usbmodem4001", 0x0483, 0x5740, "tinysa.org", "tinySA4"};
        const Port macTty{"/dev/tty.usbmodem4001", 0x0483, 0x5740, "tinysa.org", "tinySA4"};
        const Port nanovna{"/dev/cu.usbmodem301", 0x0483, 0x5740, "nanovna.com", "NanoVNA-H"};
        const Port cube{"/dev/cu.usbmodem101", 0x2dae, 0x1016, "CubePilot", "CubeOrange+"};
        const Port bluetooth{"/dev/cu.Bluetooth-Incoming-Port", 0, 0, "", ""};
        QCOMPARE(pickPort({}), QString());
        QCOMPARE(pickPort({bluetooth, cube}), QString()); // nothing else is spoken to
        QCOMPARE(pickPort({windows}), QString("COM5"));
        QCOMPARE(pickPort({macTty, macCu}), QString("/dev/cu.usbmodem4001")); // not the one that waits for a carrier
        QCOMPARE(pickPort({macTty}), QString());
        QCOMPARE(pickPort({nanovna, macCu}), QString("/dev/cu.usbmodem4001")); // by its name, where the system shows it
        QCOMPARE(pickPort({nanovna}), QString());
        const Port other{"COM3", 0x0483, 0x5740, "Microsoft", "USB Serial Device"};
        QCOMPARE(pickPort({other, windows}), QString("COM3")); // Windows cannot tell them apart
        QCOMPARE(pickPort({other, Port{"COM9", 0x0483, 0x5740, "tinysa.org", "tinySA4"}}), QString("COM9"));
    }

    void theTableListsEveryPoint() {
        App app;
        QTRY_VERIFY_WITH_TIMEOUT(app.backend->hasSweep(), 5000);
        auto *model = app.backend->points();
        QCOMPARE(model->rowCount(), 450);
        QCOMPARE(model->data(model->index(0), PointModel::Number).toInt(), 1);
        QCOMPARE(model->data(model->index(0), PointModel::Frequency).toString(), "88.000" + kNbsp + "MHz");
        QCOMPARE(model->data(model->index(449), PointModel::Frequency).toString(), "108.000" + kNbsp + "MHz");
        int peaks = 0;
        for (int i = 0; i < 450; ++i) peaks += model->data(model->index(i), PointModel::IsPeak).toBool();
        QCOMPARE(peaks, 1);
    }

    void nothingIsClippedOrOverlapsInTheSettings() {
        for (const QSize size : {QSize(560, 664), QSize(620, 664), QSize(800, 664), QSize(1000, 664), QSize(1256, 664), QSize(1900, 664),
                                 QSize(621, 328), QSize(1256, 328), QSize(800, 459), QSize(800, 460), QSize(306, 670), QSize(539, 670)}) {
            const int width = size.width();
            App app;
            app.window->resize(size);
            QTRY_VERIFY_WITH_TIMEOUT(app.backend->hasSweep(), 5000);
            QTest::qWait(80);
            QList<QRectF> taken;
            for (const char *name : {"startField", "startUnit", "stopField", "stopUnit", "setButton", "rbwChoice", "autoButton", "bottomField", "topField"}) {
                auto *i = app.item(name);
                if (!i->isVisible())
                    continue;
                const QRectF at = i->mapRectToScene(QRectF(0, 0, i->width(), i->height()));
                QVERIFY2(at.left() >= 0 && at.right() <= width, qPrintable(QString("%1 at %2").arg(name).arg(width)));
                for (const auto &other : taken)
                    QVERIFY2(!at.intersects(other), qPrintable(QString("%1 at %2").arg(name).arg(width)));
                taken << at;
            }
            auto *plot = app.item("plot");
            QVERIFY2(plot->height() > 150, qPrintable(QString("plot %1 high at %2").arg(plot->height()).arg(width)));
        }
    }

    // Theme --------------------------------------------------------------------

    void themeFallsBack() {
        QTemporaryDir dir;
        Theme theme(dir.path());
        QCOMPARE(theme.accent(), QString("#FFD60A"));
        QCOMPARE(theme.accentForeground(), QString("black"));
    }
    void themeReadsAccent() {
        QTemporaryDir dir;
        QDir(dir.path()).mkpath("theme");
        QFile colors(dir.path() + "/theme/colors.toml");
        QVERIFY(colors.open(QIODevice::WriteOnly));
        colors.write("accent = \"#112233\"\n");
        colors.close();
        Theme theme(dir.path());
        QCOMPARE(theme.accent(), QString("#112233"));
        QCOMPARE(theme.accentForeground(), QString("white"));
        QVERIFY(Theme::contrast(theme.trace(), theme.surface()) >= 4.5);
    }
    void textIsReadable() {
        Theme theme{QDir::tempPath() + "/tinyview-no-theme"};
        for (const QColor &background : {theme.window(), theme.surface(), theme.control(), theme.card()}) {
            QVERIFY(Theme::contrast(theme.ink(), background) >= 7);
            QVERIFY(Theme::contrast(theme.muted(), background) >= 4.5);
            QVERIFY(Theme::contrast(theme.error(), background) >= 3);
        }
        for (const char *accent : {"#ff9f0a", "#7aa2f7", "#000080", "#330000", "#FFD60A"})
            QVERIFY(Theme::contrast(Theme::readable(QColor(accent), theme.card(), 4.5), theme.card()) >= 4.5);
    }
    void themeFollowsHyprlandRounding() {
        QTemporaryDir dir;
        const QString response = dir.filePath("response.json"), command = dir.filePath("hyprctl");
        auto write = [](const QString &path, const QByteArray &data) {
            QFile file(path);
            return file.open(QIODevice::WriteOnly) && file.write(data) == data.size();
        };
        QVERIFY(write(command, "#!/bin/sh\ncat '" + response.toUtf8() + "'\n"));
        QVERIFY(QFile::setPermissions(command, QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner));
        QVERIFY(write(response, "{\"int\":0}"));
        Theme theme(dir.path(), nullptr, command);
        QCOMPARE(theme.radius(), 0);
        QVERIFY(write(response, "{\"int\":6}"));
        QTRY_COMPARE(theme.radius(), 6);
    }
};

int main(int argc, char *argv[]) {
    // No test may reach the desktop of whoever runs it: no message bus, and no
    // screen, however the tests are started.
    qputenv("DBUS_SESSION_BUS_ADDRESS", "unix:path=/nonexistent");
    qputenv("QT_QPA_PLATFORM", "offscreen");
    for (const char *name : {"WAYLAND_DISPLAY", "DISPLAY", "QT_QPA_PLATFORMTHEME", "XDG_CURRENT_DESKTOP"})
        qunsetenv(name);
    QGuiApplication app(argc, argv);
    Theme::installFont(); // as the app does, so the layout is measured in its own font
    TinyviewTests tests;
    return QTest::qExec(&tests, argc, argv);
}

#include "tinyview_tests.moc"
