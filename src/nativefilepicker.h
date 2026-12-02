#pragma once

#include <QPointer>

#include "filepicker.h"

class QFileDialog;

// The system's own save and folder dialogs on Windows and macOS. (Linux asks
// the desktop portal instead, in portalfilepicker.cpp.)
class NativeFilePicker : public FilePicker {
    Q_OBJECT

public:
    using FilePicker::FilePicker;
    ~NativeFilePicker() override;

    void saveCsv(const QString &suggestedPath) override;
    void chooseFolder(const QString &current) override;

private:
    void show(QFileDialog *dialog, bool folder);
    void dismiss();

    QPointer<QFileDialog> m_dialog;
};
