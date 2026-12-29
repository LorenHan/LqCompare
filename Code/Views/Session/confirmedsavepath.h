#ifndef LQCOMPARE_CONFIRMEDSAVEPATH_H
#define LQCOMPARE_CONFIRMEDSAVEPATH_H

#include "mergeoutput.h"
#include <QCoreApplication>
#include <QDir>
#include <QFileDialog>
#include <QMessageBox>
#include <QPointer>

namespace LqCompare {

// A Save As decision authorizes the destination revision that existed before
// the confirmation. The caller must carry this guard into the actual writer.
// A cancelled dialog leaves error empty; a changed/replaced path must be
// chosen and confirmed again, never silently overwritten or recreated.
inline bool chooseConfirmedSavePath(QWidget *parent, const QString &title,
                                    const QString &initialPath,
                                    Merge::OutputFile *approval, QString *error,
                                    const QString &filter = {}, const QStringList &inputPaths = {})
{
    if (error) error->clear();
    const QPointer<QWidget> owner(parent);
    QFileDialog::Options options = QFileDialog::DontConfirmOverwrite | QFileDialog::DontResolveSymlinks;
#ifdef Q_OS_MACOS
    // The native macOS dialog ignores DontConfirmOverwrite. Use Qt's picker
    // here to avoid showing an unguarded overwrite prompt first.
    options |= QFileDialog::DontUseNativeDialog;
#endif
    const QString path = QFileDialog::getSaveFileName(parent, title, initialPath, filter, nullptr, options);
    if (path.isEmpty() || (parent && !owner)) return false;
    Merge::OutputFile selected;
    if (!selected.setPath(path, inputPaths, error)) return false;
    if (selected.existsAtSnapshot()) {
        const QPointer<QMessageBox> question = new QMessageBox(
            QMessageBox::Question,
            QCoreApplication::translate("ConfirmedSavePath", "Confirm overwrite"), {},
            QMessageBox::Yes | QMessageBox::No, owner.data());
        question->setTextFormat(Qt::PlainText);
        question->setText(QCoreApplication::translate("ConfirmedSavePath",
            "The file already exists:\n%1\nReplace this file?").arg(QDir::toNativeSeparators(selected.path())));
        question->setDefaultButton(QMessageBox::No);
        question->setEscapeButton(QMessageBox::No);
        const int answer = question->exec();
        if (question) delete question.data();
        if (answer != QMessageBox::Yes || (parent && !owner)) return false;
    }
    if (!selected.checkUnchanged(error)) return false;
    *approval = selected;
    return true;
}

} // namespace LqCompare
#endif
