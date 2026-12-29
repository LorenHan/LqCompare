#ifndef LQCOMPARE_TEST_TABLEFINDDIALOGDRIVER_H
#define LQCOMPARE_TEST_TABLEFINDDIALOGDRIVER_H

#include "finddialogdriver.h"

namespace TestSupport {

struct TableFindDialogResult {
    bool clicked = false;
    bool finished = false;
    bool accepted = false;
    bool initialMatchCase = false;
    QString initialText;
    QString diagnostic;
    bool ok(bool expectAccepted) const
    {
        return clicked && finished && accepted == expectAccepted && diagnostic.isEmpty();
    }
};

// Drive the actual native dialog. Do not manufacture focus or call accept()
// directly: the user-facing input and checkbox must be reachable.
template<typename Trigger>
TableFindDialogResult answerTableFindDialog(const QString &text, bool matchCase, bool accept, Trigger trigger)
{
    TableFindDialogResult result;
    QPointer<QDialog> observed;
    QTimer poll;
    poll.setInterval(10);
    QTimer watchdog;
    watchdog.setSingleShot(true);
    QString focusState;
    QObject::connect(&poll, &QTimer::timeout, &poll, [&] {
        auto *dialog = qobject_cast<QDialog *>(QApplication::activeModalWidget());
        if (!dialog || !dialog->isVisible() || result.clicked) return;
        auto *input = dialog->findChild<QLineEdit *>(QStringLiteral("tableFindInput"));
        auto *match = dialog->findChild<QCheckBox *>(QStringLiteral("tableFindMatchCase"));
        if (dialog->objectName() != QStringLiteral("tableFindDialog") || !input || !match
            || (observed && observed != dialog)) {
            result.diagnostic = QStringLiteral("Unexpected table Find dialog: ") + dialog->windowTitle();
            dialog->reject();
            return;
        }
        if (!observed) {
            observed = dialog;
            QObject::connect(dialog, &QDialog::finished, &poll, [&](int outcome) {
                result.finished = true;
                result.accepted = outcome == QDialog::Accepted;
            });
        }
        const auto *focus = QApplication::focusWidget();
        focusState = QStringLiteral("active=%1 logical=%2 actual=%3 global=%4")
            .arg(dialog->isActiveWindow()).arg(dialog->focusWidget() == input)
            .arg(input->hasFocus()).arg(focus ? focus->objectName() : QStringLiteral("<none>"));
        if (dialog->isActiveWindow() && focus && focus->window() == dialog && focus != input) {
            result.diagnostic = QStringLiteral("Table Find focused the wrong child: ") + focusState;
            dialog->reject();
            return;
        }
        if (!dialog->isActiveWindow() || dialog->focusWidget() != input || !input->hasFocus())
            return;
        if (!match->isVisible() || !match->isEnabled()) {
            result.diagnostic = QStringLiteral("Table Find Match case control is not usable.");
            dialog->reject();
            return;
        }
        result.initialText = input->text();
        result.initialMatchCase = match->isChecked();
        input->setText(text);
        if (match->isChecked() != matchCase) match->click();
        auto *box = dialog->findChild<QDialogButtonBox *>();
        auto *button = box ? box->button(accept ? QDialogButtonBox::Ok : QDialogButtonBox::Cancel) : nullptr;
        if (!button || !button->isVisible() || !button->isEnabled()
            || input->text() != text || match->isChecked() != matchCase) {
            result.diagnostic = QStringLiteral("Table Find controls did not accept the intended query.");
            dialog->reject();
            return;
        }
        result.clicked = true;
        button->click();
    });
    QObject::connect(&watchdog, &QTimer::timeout, &poll, [&] {
        result.diagnostic = QStringLiteral("Table Find dialog did not finish: ") + focusState;
        if (auto *dialog = qobject_cast<QDialog *>(QApplication::activeModalWidget())) dialog->reject();
    });
    poll.start();
    watchdog.start(5000);
    trigger();
    poll.stop();
    watchdog.stop();
    if (!result.ok(accept) && result.diagnostic.isEmpty())
        result.diagnostic = QStringLiteral("The table Find shortcut/command did not open and finish its dialog.");
    return result;
}

} // namespace TestSupport
#endif
