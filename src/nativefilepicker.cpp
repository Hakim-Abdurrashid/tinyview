#include "nativefilepicker.h"

#include <QFileDialog>

NativeFilePicker::~NativeFilePicker() { dismiss(); }

void NativeFilePicker::saveCsv(const QString &suggestedPath) {
    auto *dialog = new QFileDialog(nullptr, tr("Save the sweep as CSV"), suggestedPath,
                                   tr("CSV files (*.csv);;All files (*)"));
    dialog->setAcceptMode(QFileDialog::AcceptSave);
    dialog->setDefaultSuffix("csv");
    dialog->setLabelText(QFileDialog::Accept, tr("Save"));
    show(dialog, false);
}

void NativeFilePicker::chooseFolder(const QString &current) {
    auto *dialog = new QFileDialog(nullptr, tr("Choose a folder for the CSV files"), current);
    dialog->setFileMode(QFileDialog::Directory);
    dialog->setOption(QFileDialog::ShowDirsOnly);
    dialog->setLabelText(QFileDialog::Accept, tr("Choose"));
    show(dialog, true);
}

// Opened without waiting for it, so sweeps keep coming in behind it. A new
// request replaces a dialog that is still open, as it does with the portal.
void NativeFilePicker::show(QFileDialog *dialog, bool folder) {
    dismiss();
    m_dialog = dialog;
    dialog->setAttribute(Qt::WA_DeleteOnClose);
    connect(dialog, &QFileDialog::fileSelected, this, [this, folder](const QString &path) {
        if (path.isEmpty())
            emit canceled();
        else if (folder)
            emit folderChosen(path);
        else
            emit chosen(path);
    });
    connect(dialog, &QDialog::rejected, this, &FilePicker::canceled);
    dialog->open();
}

void NativeFilePicker::dismiss() {
    if (m_dialog) {
        m_dialog->disconnect(this);
        m_dialog->close();
    }
}
