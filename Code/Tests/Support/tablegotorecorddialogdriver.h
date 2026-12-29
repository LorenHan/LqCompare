#ifndef LQCOMPARE_TEST_TABLEGOTORECORDDIALOGDRIVER_H
#define LQCOMPARE_TEST_TABLEGOTORECORDDIALOGDRIVER_H

#include "finddialogdriver.h"
#include <QSpinBox>
#include <QtTest>

namespace TestSupport {

struct RecordDialogResult {
    bool clicked = false;
    bool finished = false;
    bool accepted = false;
    int minimum = 0;
    int maximum = 0;
    int initial = 0;
    int chosen = 0;
    QString label;
    QString diagnostic;
    bool ok(bool expectAccepted) const
    {
        return clicked && finished && accepted == expectAccepted && diagnostic.isEmpty();
    }
};

// Actual native integer dialog, not a fabricated direct navigation call.
// The Text control still uses its existing QInputDialog::getInt entry point.
template<typename Trigger>
RecordDialogResult answerGoToRecordDialog(int record, bool accept, bool tableRecord, Trigger trigger)
{
    RecordDialogResult result;
    QPointer<QInputDialog> observed;
    QTimer poll;
    poll.setInterval(10);
    QTimer watchdog;
    watchdog.setSingleShot(true);
    QString focusState;
    QObject::connect(&poll, &QTimer::timeout, &poll, [&] {
        auto *modal = qobject_cast<QDialog *>(QApplication::activeModalWidget());
        if (!modal || !modal->isVisible() || result.clicked) return;
        auto *dialog = qobject_cast<QInputDialog *>(modal);
        if (!dialog || dialog->inputMode() != QInputDialog::IntInput
            || (tableRecord && dialog->objectName() != QStringLiteral("tableGoToRecordDialog"))
            || (observed && observed != dialog)) {
            result.diagnostic = QStringLiteral("Unexpected source-record/line dialog: ") + modal->windowTitle();
            modal->reject();
            return;
        }
        if (!observed) {
            observed = dialog;
            QObject::connect(dialog, &QDialog::finished, &poll, [&, dialog](int outcome) {
                result.finished = true;
                result.accepted = outcome == QDialog::Accepted;
                result.chosen = dialog->intValue();
            });
            result.minimum = dialog->intMinimum();
            result.maximum = dialog->intMaximum();
            result.initial = dialog->intValue();
            result.label = dialog->labelText();
        }
        auto *spin = dialog->findChild<QSpinBox *>();
        auto *editor = spin ? spin->findChild<QLineEdit *>() : nullptr;
        const auto *focus = QApplication::focusWidget();
        focusState = QStringLiteral("active=%1 spin=%2 editor=%3 focus=%4")
            .arg(dialog->isActiveWindow()).arg(bool(spin)).arg(bool(editor))
            .arg(focus ? focus->objectName() : QStringLiteral("<none>"));
        if (!spin || !editor || !spin->isVisible() || !spin->isEnabled()
            || !editor->isVisible() || editor->isReadOnly())
            return;
        if (!dialog->isActiveWindow() || !focus
            || (focus != spin && focus != editor && !spin->isAncestorOf(focus)))
            return;
        if (record < result.minimum || record > result.maximum) {
            result.diagnostic = QStringLiteral("Record outside actual input bounds.");
            dialog->reject();
            return;
        }
        editor->selectAll();
        QTest::keyClicks(editor, QString::number(record));
        bool numeric = false;
        const int typed = editor->text().toInt(&numeric);
        auto *box = dialog->findChild<QDialogButtonBox *>();
        auto *button = box ? box->button(accept ? QDialogButtonBox::Ok : QDialogButtonBox::Cancel) : nullptr;
        if (!button || !button->isVisible() || !button->isEnabled() || !numeric || typed != record) {
            result.diagnostic = QStringLiteral("The integer input/confirmation did not accept the intended record.");
            dialog->reject();
            return;
        }
        result.clicked = true;
        button->click();
    });
    QObject::connect(&watchdog, &QTimer::timeout, &poll, [&] {
        result.diagnostic = QStringLiteral("Go to record/line dialog did not finish: ") + focusState;
        if (auto *dialog = qobject_cast<QDialog *>(QApplication::activeModalWidget())) dialog->reject();
    });
    poll.start();
    watchdog.start(5000);
    trigger();
    poll.stop();
    watchdog.stop();
    if (!result.ok(accept) && result.diagnostic.isEmpty())
        result.diagnostic = QStringLiteral("The actual Go To shortcut/command did not open and finish its integer dialog.");
    return result;
}

} // namespace TestSupport
#endif
