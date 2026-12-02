// tinyview — plots and controls a tinySA Ultra spectrum analyzer, and explains every part.

#include <QIcon>
#include <QQmlApplicationEngine>
#include <QQmlContext>
#include <QQuickStyle>
#include <QQuickWindow>
#include <QTimer>
#include <QUrl>
#include <cstdio>

#include "backend.h"
#include "guide.h"
#include "plot.h"
#include "theme.h"

#ifdef Q_OS_LINUX
#include <QGuiApplication>
#include "portalfilepicker.h"
using Application = QGuiApplication;
using SystemFilePicker = PortalFilePicker;
#else
#include <QApplication> // the system's file dialogs are widgets
#include "nativefilepicker.h"
using Application = QApplication;
using SystemFilePicker = NativeFilePicker;
#endif

#ifdef Q_OS_UNIX
#include <QSocketNotifier>
#include <csignal>
#include <sys/socket.h>
#include <unistd.h>

static int s_signal[2] = {-1, -1};

static void onSignal(int) {
    const char byte = 1;
    [[maybe_unused]] const auto n = ::write(s_signal[0], &byte, 1);
}
#endif

#define TINYVIEW_TEXT(x) TINYVIEW_TEXT2(x)
#define TINYVIEW_TEXT2(x) #x

// With --self-check, which the release builds run, the app draws its window
// once and quits, and fails if any part of the window did not load.
static QStringList s_problems;

static void noteProblem(QtMsgType type, const QMessageLogContext &context, const QString &message) {
    fprintf(stderr, "%s\n", qPrintable(message));
    const bool fromQml = message.contains("qrc:/") || QByteArray(context.category ? context.category : "").startsWith("qt.qml");
    if (type != QtDebugMsg && type != QtInfoMsg && fromQml)
        s_problems << message;
}

int main(int argc, char *argv[]) {
    Application app(argc, argv);
    app.setApplicationName("tinyview");
    app.setApplicationVersion(TINYVIEW_TEXT(TINYVIEW_VERSION));

#ifdef Q_OS_LINUX
    // Matches the window to tinyview.desktop, so the compositor (Wayland app_id)
    // and the launcher pick up the installed icon.
    app.setDesktopFileName("tinyview");
    app.setWindowIcon(QIcon::fromTheme("tinyview"));
#endif

    if (app.arguments().contains("--version")) {
        printf("tinyview %s\n", qPrintable(app.applicationVersion()));
        return 0;
    }
    const bool selfCheck = app.arguments().contains("--self-check");
    if (selfCheck)
        qInstallMessageHandler(noteProblem);

#ifdef Q_OS_UNIX
    // Logging out or a kill must still leave the tinySA sweeping on its own,
    // so turn those signals into an ordinary quit.
    if (::socketpair(AF_UNIX, SOCK_STREAM, 0, s_signal) == 0) {
        auto *notifier = new QSocketNotifier(s_signal[1], QSocketNotifier::Read, &app);
        QObject::connect(notifier, &QSocketNotifier::activated, &app, &QCoreApplication::quit);
        for (const int number : {SIGINT, SIGTERM, SIGHUP})
            ::signal(number, onSignal);
    }
#endif

    Theme::installFont();
    QQuickStyle::setStyle("Material");
    qmlRegisterType<SpectrumPlot>("Tinyview", 1, 0, "SpectrumPlot");
    qmlRegisterUncreatableType<Backend>("Tinyview", 1, 0, "Backend", "provided by the app");
    qmlRegisterUncreatableType<PointModel>("Tinyview", 1, 0, "PointModel", "provided by the app");

    Theme theme;
    Backend backend;
    backend.setPicker(std::make_unique<SystemFilePicker>());
    Guide guide(&backend);

    QQmlApplicationEngine engine;
    engine.rootContext()->setContextProperty("theme", &theme);
    engine.rootContext()->setContextProperty("backend", &backend);
    engine.rootContext()->setContextProperty("guide", &guide);
    engine.load(QUrl("qrc:/Main.qml"));
    if (engine.rootObjects().isEmpty())
        return 1;
    auto *window = qobject_cast<QQuickWindow *>(engine.rootObjects().first());
    guide.attach(window);
    backend.start();

    if (selfCheck) {
        QObject::connect(window, &QQuickWindow::frameSwapped, &app, [&app] {
            QTimer::singleShot(1000, &app, [] {
                fprintf(stderr, "Self-check: %s\n", s_problems.isEmpty() ? "the window loaded and was drawn" : "problems above");
                QCoreApplication::exit(s_problems.isEmpty() ? 0 : 1);
            });
        }, Qt::SingleShotConnection);
        QTimer::singleShot(30000, &app, [] {
            fprintf(stderr, "Self-check: no frame was drawn in 30 s\n");
            QCoreApplication::exit(2);
        });
    }

    return app.exec();
}
