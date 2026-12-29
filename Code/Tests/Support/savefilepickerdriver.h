#ifndef LQCOMPARE_TEST_SAVEFILEPICKERDRIVER_H
#define LQCOMPARE_TEST_SAVEFILEPICKERDRIVER_H

#include <QApplication>
#include <QDialogButtonBox>
#include <QDir>
#include <QFileDialog>
#include <QFileInfo>
#include <QLineEdit>
#include <QMessageBox>
#include <QPointer>
#include <QPushButton>
#include <QTimer>

namespace TestSupport {

struct SavePickerResult {
    bool observed = false;
    bool enteredFileName = false;
    bool clicked = false;
    bool finished = false;
    bool accepted = false;
    bool timedOut = false;
    QString diagnostic;

    bool ok() const
    {
        return observed && enteredFileName && clicked && finished && accepted
            && !timedOut && diagnostic.isEmpty();
    }
};

// Drive the actual Qt widget picker for an ordinary new-file save. Qt 5.15
// QFileDialog::selectFile() does not populate its filename edit when the
// dialog is visible and that edit has focus. Enter the absolute file path
// in the visible filename field once, without changing directories or
// relying on selectFile(). Wait for the exact selected path and enabled
// Save button, then click once and observe the result.
template<typename Trigger>
SavePickerResult saveNewFileThroughPicker(const QString &target, Trigger trigger)
{
    SavePickerResult result;
    const QFileInfo destination(target);
    const QString absoluteTarget = destination.absoluteFilePath();
    QPointer<QFileDialog> picker;
    QString lastFileName;
    QString lastSelection;
    bool lastFileNameReady = false;
    bool lastFileNameFocused = false;
    bool lastSaveEnabled = false;
    QTimer poll;
    poll.setInterval(10);
    QTimer watchdog;
    watchdog.setSingleShot(true);

    const auto state = [&] {
        return QStringLiteral("observed=%1 entered=%2 clicked=%3 finished=%4 accepted=%5 "
                              "filenameReady=%6 filenameFocused=%7 saveEnabled=%8 "
                              "filename=%9 selection=%10 expected=%11")
            .arg(result.observed).arg(result.enteredFileName).arg(result.clicked)
            .arg(result.finished).arg(result.accepted).arg(lastFileNameReady)
            .arg(lastFileNameFocused).arg(lastSaveEnabled)
            .arg(lastFileName, lastSelection, absoluteTarget);
    };
    QObject::connect(&poll, &QTimer::timeout, &poll, [&] {
        auto *modal = qobject_cast<QDialog *>(QApplication::activeModalWidget());
        if (!modal || !modal->isVisible()) return;
        auto *dialog = qobject_cast<QFileDialog *>(modal);
        if (!dialog || (result.observed && picker.data() != dialog)) {
            result.diagnostic = QStringLiteral("Unexpected save dialog: %1 — %2")
                .arg(QString::fromLatin1(modal->metaObject()->className()), modal->windowTitle());
            if (auto *message = qobject_cast<QMessageBox *>(modal))
                result.diagnostic += QStringLiteral(": ") + message->text();
            modal->reject();
            return;
        }
        if (!result.observed) {
            result.observed = true;
            picker = dialog;
            QObject::connect(dialog, &QDialog::finished, &poll, [&](int code) {
                result.finished = true;
                result.accepted = code == QDialog::Accepted;
            });
            if (dialog->acceptMode() != QFileDialog::AcceptSave) {
                result.diagnostic = QStringLiteral("Expected a Save dialog.");
                dialog->reject();
                return;
            }
            return;
        }
        if (result.clicked) return; // no retries or repeated confirmation clicks
        const QStringList selection = dialog->selectedFiles();
        lastSelection = selection.join(QStringLiteral(", "));
        auto *box = dialog->findChild<QDialogButtonBox *>();
        auto *save = box ? box->button(QDialogButtonBox::Save) : nullptr;
        lastSaveEnabled = save && save->isVisible() && save->isEnabled();
        auto *fileName = dialog->findChild<QLineEdit *>(QStringLiteral("fileNameEdit"));
        lastFileNameReady = fileName && fileName->isVisible() && fileName->isEnabled()
            && !fileName->isReadOnly();
        lastFileNameFocused = fileName && fileName->hasFocus();
        lastFileName = fileName ? fileName->text() : QString();
        if (!result.enteredFileName) {
            if (!lastFileNameReady) return;
            fileName->setFocus(Qt::OtherFocusReason);
            lastFileNameFocused = fileName->hasFocus();
            if (!lastFileNameFocused) return;
            fileName->setText(QDir::toNativeSeparators(absoluteTarget));
            result.enteredFileName = true;
            lastFileName = fileName->text();
            // Let Qt process the filename edit and recompute its selection.
            return;
        }
        if (selection.size() != 1 || QDir::fromNativeSeparators(selection.first()) != absoluteTarget
            || !lastSaveEnabled)
            return;
        result.clicked = true;
        save->click();
    });
    QObject::connect(&watchdog, &QTimer::timeout, &poll, [&] {
        result.timedOut = true;
        if (result.diagnostic.isEmpty())
            result.diagnostic = QStringLiteral("Save picker watchdog expired: ") + state();
        if (auto *dialog = qobject_cast<QDialog *>(QApplication::activeModalWidget()))
            dialog->reject();
    });
    poll.start();
    watchdog.start(10000);
    trigger();
    poll.stop();
    watchdog.stop();
    if (!result.ok() && result.diagnostic.isEmpty())
        result.diagnostic = QStringLiteral("Save picker did not complete: ") + state();
    return result;
}

} // namespace TestSupport
#endif
