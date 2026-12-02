// Follows Omacut's file picker (MIT, David Heinemeier Hansson).
#pragma once

#include <QObject>
#include <QString>

// Asks where to save, or for a folder. The app uses the desktop's own dialog; tests answer for it.
class FilePicker : public QObject {
    Q_OBJECT

public:
    using QObject::QObject;

    virtual void saveCsv(const QString &suggestedPath) = 0;
    virtual void chooseFolder(const QString &current) = 0;

signals:
    void chosen(const QString &path);
    void folderChosen(const QString &folder);
    void canceled();
    void failed(const QString &message);
};
