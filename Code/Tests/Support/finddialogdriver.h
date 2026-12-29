#ifndef LQCOMPARE_TEST_FINDDIALOGDRIVER_H
#define LQCOMPARE_TEST_FINDDIALOGDRIVER_H

#include <QApplication>
#include <QCheckBox>
#include <QDialogButtonBox>
#include <QInputDialog>
#include <QLineEdit>
#include <QPointer>
#include <QPushButton>
#include <QTimer>
#include <optional>

namespace TestSupport {

struct FindDialogResult {
    bool clicked = false;
    bool finished = false;
    bool accepted = false;
    bool matchCaseAvailable = false;
    bool initialMatchCase = false;
    bool inputFocused = false;
    QString initialText;
    QString diagnostic;
    bool ok(bool expectAccepted) const
    {
        return clicked && finished && accepted == expectAccepted && diagnostic.isEmpty();
    }
};

// Answer the actual text-input dialog opened by the Find command/shortcut.
// Observe its result, rather than assuming that attempting a click accepted it.
template<typename Trigger>
FindDialogResult answerFindDialog(const QString &text, bool accept, Trigger trigger, bool keepInitialText = false,
                                  std::optional<bool> caseSensitive = std::nullopt)
{
    FindDialogResult result;
    QPointer<QDialog> input;
    QTimer poll;
    poll.setInterval(10);
    QTimer watchdog;
    watchdog.setSingleShot(true);
    QObject::connect(&poll, &QTimer::timeout, &poll, [&] {
        auto *modal = qobject_cast<QDialog *>(QApplication::activeModalWidget());
        if (!modal || !modal->isVisible()) return;
        auto *legacy = qobject_cast<QInputDialog *>(modal);
        auto *editor = modal->findChild<QLineEdit *>(QStringLiteral("findTextInput"));
        const bool findDialog = modal->objectName() == QStringLiteral("textFindDialog") && editor;
        // The old QInputDialog is accepted by the test driver too, so the
        // missing Match case control can be reproduced on the baseline.
        if ((!findDialog && (!legacy || legacy->inputMode() != QInputDialog::TextInput))
            || (input && input != modal)) {
            result.diagnostic = QStringLiteral("Unexpected Find dialog: ") + modal->windowTitle();
            modal->reject();
            return;
        }
        if (result.clicked) return;
        auto *matchCase = modal->findChild<QCheckBox *>(QStringLiteral("findMatchCase"));
        const auto textValue = [&] { return legacy ? legacy->textValue() : editor->text(); };
        if (!input) {
            input = modal;
            QObject::connect(modal, &QDialog::finished, &poll, [&](int code) {
                result.finished = true;
                result.accepted = code == QDialog::Accepted;
            });
            result.initialText = textValue();
            result.inputFocused = editor && editor->hasFocus();
            result.matchCaseAvailable = matchCase && matchCase->isVisible() && matchCase->isEnabled();
            result.initialMatchCase = matchCase && matchCase->isChecked();
            if (!keepInitialText) {
                if (legacy) legacy->setTextValue(text);
                else editor->setText(text);
            }
            if (caseSensitive && result.matchCaseAvailable && matchCase->isChecked() != *caseSensitive)
                matchCase->click();
        }
        auto *box = modal->findChild<QDialogButtonBox *>();
        auto *button = box ? box->button(accept ? QDialogButtonBox::Ok : QDialogButtonBox::Cancel) : nullptr;
        if (!button || !button->isVisible() || !button->isEnabled()
            || textValue() != (keepInitialText ? result.initialText : text)
            || (caseSensitive && result.matchCaseAvailable && matchCase->isChecked() != *caseSensitive))
            return;
        result.clicked = true;
        button->click();
    });
    QObject::connect(&watchdog, &QTimer::timeout, &poll, [&] {
        result.diagnostic = QStringLiteral("Find dialog did not finish before its watchdog.");
        if (auto *dialog = qobject_cast<QDialog *>(QApplication::activeModalWidget())) dialog->reject();
    });
    poll.start();
    watchdog.start(5000);
    trigger();
    poll.stop();
    watchdog.stop();
    if (!result.ok(accept) && result.diagnostic.isEmpty())
        result.diagnostic = QStringLiteral("Find did not show and complete the expected text-input dialog.");
    return result;
}

// The offscreen platform has no window manager to reactivate the owner of a
// closed modal dialog. In that test environment only, restore the top-level
// activation without moving either pane's caret or selecting another widget.
// Native-platform tests still require the dialog/window system to restore it.
inline void settleFindDialogOwner(QWidget *owner)
{
    QCoreApplication::processEvents();
    if (QGuiApplication::platformName() == QStringLiteral("offscreen") && !owner->isActiveWindow())
        owner->activateWindow();
}

} // namespace TestSupport
#endif
