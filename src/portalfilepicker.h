// Follows Omacut's file picker (MIT, David Heinemeier Hansson).
#pragma once

#include <QDBusConnection>
#include <QVariantMap>

#include "filepicker.h"

class QDBusPendingCallWatcher;

// The desktop's save and folder dialogs, asked for through xdg-desktop-portal.
class PortalFilePicker : public FilePicker {
    Q_OBJECT

public:
    explicit PortalFilePicker(QObject *parent = nullptr);
    PortalFilePicker(const QDBusConnection &bus, QObject *parent);
    ~PortalFilePicker() override;

    void saveCsv(const QString &suggestedPath) override;
    void chooseFolder(const QString &current) override;

private slots:
    void handleResponse(uint response, const QVariantMap &results);

private:
    void ask(const QString &method, const QString &title, QVariantMap options, bool folder);
    bool listenAt(const QString &path);
    void closePending();
    void clearPending();

    QDBusConnection m_bus;
    QString m_pendingPath;
    bool m_folder = false; // what the pending dialog is for
    QDBusPendingCallWatcher *m_watcher = nullptr;
};
