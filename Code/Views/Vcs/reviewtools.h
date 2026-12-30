#ifndef LQCOMPARE_REVIEWTOOLS_H
#define LQCOMPARE_REVIEWTOOLS_H

#include "vcsbackend.h"
#include <QApplication>
#include <QClipboard>
#include <QDir>
#include <QFileInfo>
#include <QJsonDocument>
#include <QMenu>
#include <QPointer>
#include <QSaveFile>
#include <QToolButton>

namespace LqCompare { namespace ReviewTools {

inline QToolButton *menuButton(QWidget *parent, const QString &name, const QString &label)
{
    auto *button = new QToolButton(parent);
    button->setObjectName(name);
    button->setText(label);
    button->setPopupMode(QToolButton::InstantPopup);
    button->setMenu(new QMenu(button));
    return button;
}

template <typename Handler>
QAction *action(QMenu *menu, const QString &name, const QString &label, Handler handler)
{
    auto *item = menu->addAction(label);
    item->setObjectName(name);
    QObject::connect(item, &QAction::triggered, menu, handler);
    return item;
}

inline void copyText(const QString &text)
{
    QApplication::clipboard()->setText(text);
}

// 仅保存用户确认的导出目标。写入失败时让 QSaveFile 丢弃临时文件。
inline QString saveReport(const QString &path, const QJsonDocument &report,
                          const Vcs::Repository &repo, const QStringList &inputs)
{
    const QFileInfo target(path);
    if (target.isSymLink() || target.canonicalPath().isEmpty())
        return QStringLiteral("Choose a regular file in an existing directory.");
    const QString destination = QDir(target.canonicalPath()).filePath(target.fileName());
    const QDir root(QFileInfo(repo.root).canonicalFilePath());
    const QString relative = root.relativeFilePath(destination);
#ifdef Q_OS_WIN
    const auto sensitivity = Qt::CaseInsensitive;
#else
    const auto sensitivity = Qt::CaseSensitive;
#endif
    if (inputs.contains(relative, sensitivity) || relative.compare(".git", sensitivity) == 0)
        return QStringLiteral("A report cannot overwrite a reviewed file or repository metadata.");
    for (const auto &directory : {repo.gitDirectory, repo.commonDirectory}) {
        if (directory.isEmpty()) continue;
        const auto canonical = QFileInfo(directory).canonicalFilePath();
        if (!canonical.isEmpty() && destination.startsWith(canonical + '/', sensitivity))
            return QStringLiteral("Choose a destination outside the Git metadata directory.");
    }
    QSaveFile file(path);
    const QByteArray bytes = report.toJson(QJsonDocument::Indented);
    if (!file.open(QIODevice::WriteOnly) || file.write(bytes) != bytes.size() || !file.commit())
        return file.errorString();
    return {};
}

} }
#endif
