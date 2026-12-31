#ifndef LQCOMPARE_FOLDERPREVIEW_H
#define LQCOMPARE_FOLDERPREVIEW_H

#include "foldercompare.h"
#include <QWidget>

class QLabel;
class QTableWidget;
class QThread;
class QTimer;

namespace LqCompare {

class FolderPreview : public QWidget {
public:
    explicit FolderPreview(QWidget *parent);
    ~FolderPreview() override;
    void select(const Folder::Entry *entry, const QString &leftRoot, const QString &rightRoot);

private:
    void start();
    QLabel *m_summary;
    QTableWidget *m_rows;
    QTimer *m_timer;
    QThread *m_worker = nullptr;
    Folder::Entry m_entry;
    QString m_leftRoot;
    QString m_rightRoot;
    quint64 m_revision = 0;
    bool m_pending = false;
};

}
#endif
