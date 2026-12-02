// Follows Omacut's file picker (MIT, David Heinemeier Hansson).
#include "portalfilepicker.h"

#include <QDBusArgument>
#include <QDBusMessage>
#include <QDBusMetaType>
#include <QDBusObjectPath>
#include <QDBusPendingCallWatcher>
#include <QDBusPendingReply>
#include <QFileInfo>
#include <QRandomGenerator>
#include <QUrl>

namespace {
const QString kService = QStringLiteral("org.freedesktop.portal.Desktop");
const QString kRequest = QStringLiteral("org.freedesktop.portal.Request");

struct FilterRule {
    uint type; // 0 is a name pattern
    QString pattern;
};

struct Filter {
    QString name;
    QList<FilterRule> rules;
};

QDBusArgument &operator<<(QDBusArgument &argument, const FilterRule &rule) {
    argument.beginStructure();
    argument << rule.type << rule.pattern;
    argument.endStructure();
    return argument;
}

const QDBusArgument &operator>>(const QDBusArgument &argument, FilterRule &rule) {
    argument.beginStructure();
    argument >> rule.type >> rule.pattern;
    argument.endStructure();
    return argument;
}

QDBusArgument &operator<<(QDBusArgument &argument, const Filter &filter) {
    argument.beginStructure();
    argument << filter.name << filter.rules;
    argument.endStructure();
    return argument;
}

const QDBusArgument &operator>>(const QDBusArgument &argument, Filter &filter) {
    argument.beginStructure();
    argument >> filter.name >> filter.rules;
    argument.endStructure();
    return argument;
}
}

Q_DECLARE_METATYPE(FilterRule)
Q_DECLARE_METATYPE(Filter)

PortalFilePicker::PortalFilePicker(QObject *parent) : PortalFilePicker(QDBusConnection::sessionBus(), parent) {}

PortalFilePicker::PortalFilePicker(const QDBusConnection &bus, QObject *parent) : FilePicker(parent), m_bus(bus) {
    qDBusRegisterMetaType<FilterRule>();
    qDBusRegisterMetaType<QList<FilterRule>>();
    qDBusRegisterMetaType<Filter>();
    qDBusRegisterMetaType<QList<Filter>>();
}

PortalFilePicker::~PortalFilePicker() { closePending(); }

void PortalFilePicker::saveCsv(const QString &suggestedPath) {
    const QFileInfo target(suggestedPath);
    const Filter csv{tr("CSV files"), {{0, QStringLiteral("*.csv")}}};
    const Filter all{tr("All files"), {{0, QStringLiteral("*")}}};
    ask("SaveFile", tr("Save the sweep as CSV"), {
        {"accept_label", tr("Save")},
        {"current_name", target.fileName()},
        {"current_folder", target.absolutePath().toUtf8() + '\0'},
        {"filters", QVariant::fromValue(QList<Filter>{csv, all})},
        {"current_filter", QVariant::fromValue(csv)},
    }, false);
}

void PortalFilePicker::chooseFolder(const QString &current) {
    ask("OpenFile", tr("Choose a folder for the CSV files"), {
        {"accept_label", tr("Choose")},
        {"directory", true},
        {"multiple", false},
        {"current_folder", current.toUtf8() + '\0'},
    }, true);
}

void PortalFilePicker::ask(const QString &method, const QString &title, QVariantMap options, bool folder) {
    // A dialog whose answer never comes (its program crashed) must not block
    // every later one, so a new request replaces the old.
    if (!m_pendingPath.isEmpty()) {
        closePending();
        clearPending();
    }

    const QString token = QStringLiteral("tinyview_%1").arg(QRandomGenerator::global()->generate());
    options.insert("handle_token", token);
    options.insert("modal", true);
    m_folder = folder;

    // Listen before asking, at the place the portal derives from the token, so
    // a quick answer cannot slip past.
    QString sender = m_bus.baseService().mid(1);
    sender.replace('.', '_');
    if (!listenAt(QStringLiteral("/org/freedesktop/portal/desktop/request/%1/%2").arg(sender, token))) {
        clearPending();
        emit failed(tr("The file dialog is not available on this desktop."));
        return;
    }

    // A plain message rather than QDBusInterface, whose constructor waits for
    // the portal and would freeze the window if the portal hung.
    QDBusMessage call = QDBusMessage::createMethodCall(kService, "/org/freedesktop/portal/desktop",
                                                       "org.freedesktop.portal.FileChooser", method);
    call << QString() << title << options;
    m_watcher = new QDBusPendingCallWatcher(m_bus.asyncCall(call), this);
    connect(m_watcher, &QDBusPendingCallWatcher::finished, this, [this](QDBusPendingCallWatcher *watcher) {
        watcher->deleteLater();
        if (watcher != m_watcher)
            return; // replaced, or already answered
        m_watcher = nullptr;
        const QDBusPendingReply<QDBusObjectPath> reply = *watcher;
        if (reply.isError()) {
            clearPending();
            emit failed(tr("The file dialog did not open: %1").arg(reply.error().message()));
            return;
        }
        // Old portals choose a different place than the token predicts.
        const QString actual = reply.value().path();
        if (actual != m_pendingPath) {
            clearPending();
            if (!listenAt(actual)) {
                clearPending();
                emit failed(tr("The file dialog is not available on this desktop."));
            }
        }
    });
}

bool PortalFilePicker::listenAt(const QString &path) {
    m_pendingPath = path;
    return m_bus.connect(kService, path, kRequest, "Response", this, SLOT(handleResponse(uint,QVariantMap)));
}

void PortalFilePicker::closePending() {
    if (!m_pendingPath.isEmpty())
        m_bus.send(QDBusMessage::createMethodCall(kService, m_pendingPath, kRequest, "Close"));
}

void PortalFilePicker::clearPending() {
    if (m_watcher) {
        m_watcher->deleteLater();
        m_watcher = nullptr;
    }
    if (!m_pendingPath.isEmpty())
        m_bus.disconnect(kService, m_pendingPath, kRequest, "Response", this, SLOT(handleResponse(uint,QVariantMap)));
    m_pendingPath.clear();
}

void PortalFilePicker::handleResponse(uint response, const QVariantMap &results) {
    clearPending();
    const QStringList uris = results.value("uris").toStringList();
    if (response != 0 || uris.isEmpty()) {
        emit canceled();
        return;
    }
    const QString path = QUrl(uris.first()).toLocalFile();
    if (path.isEmpty())
        emit failed(tr("That place is not a folder on this computer."));
    else if (m_folder)
        emit folderChosen(path);
    else
        emit chosen(path);
}
