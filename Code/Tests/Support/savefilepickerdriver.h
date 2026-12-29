#ifndef LQCOMPARE_TEST_SAVEFILEPICKERDRIVER_H
#define LQCOMPARE_TEST_SAVEFILEPICKERDRIVER_H

#include <QApplication>
#include <QDialogButtonBox>
#include <QDir>
#include <QFileDialog>
#include <QFileInfo>
#include <QMessageBox>
#include <QPointer>
#include <QPushButton>
#include <QTimer>

namespace TestSupport {

struct SavePickerResult {
    bool observed = false;
    bool clicked = false;
    bool finished = false;
    bool accepted = false;
    bool timedOut = false;
    QString diagnostic;

    bool ok() const
    {
        return observed && clicked && finished && accepted && !timedOut && diagnostic.isEmpty();
    }
};

// Drive the actual Qt widget picker for an ordinary new-file save. Selecting
// a filename does not mean QFileDialog has accepted it: directory/navigation
// updates can still be pending on Qt 5.15. Wait for the visible Save button
// and the exact selected path, then click once and observe the result.
template<typename Trigger>
SavePickerResult saveNewFileThroughPicker(const QString &target, Trigger trigger)
{
    SavePickerResult result;
    const QFileInfo destination(target);
    const QString absoluteTarget = destination.absoluteFilePath();
    const QString targetDirectory = destination.absolutePath();
    QPointer<QFileDialog> picker;
    QString lastSelection;
    bool lastSaveEnabled = false;
    QTimer poll;
    poll.setInterval(10);
    QTimer watchdog;
    watchdog.setSingleShot(true);

    const auto state = [&] {
        return QStringLiteral("observed=%1 clicked=%2 finished=%3 accepted=%4 saveEnabled=%5 selection=%6 expected=%7")
            .arg(result.observed).arg(result.clicked).arg(result.finished).arg(result.accepted)
            .arg(lastSaveEnabled).arg(lastSelection, absoluteTarget);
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
            dialog->setDirectory(targetDirectory);
            dialog->selectFile(destination.fileName());
            // Let the dialog process navigation and recompute its button state.
            return;
        }
        if (result.clicked) return; // no retries or repeated confirmation clicks
        const QStringList selection = dialog->selectedFiles();
        lastSelection = selection.join(QStringLiteral(", "));
        auto *box = dialog->findChild<QDialogButtonBox *>();
        auto *save = box ? box->button(QDialogButtonBox::Save) : nullptr;
        lastSaveEnabled = save && save->isVisible() && save->isEnabled();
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
