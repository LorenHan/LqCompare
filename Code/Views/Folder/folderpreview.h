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
    Q_OBJECT
public:
    explicit FolderPreview(QWidget *parent);
    ~FolderPreview() override;
    void select(const Folder::Entry *entry, const QString &leftRoot, const QString &rightRoot);

signals:
    void inspectDifference(const QString &left, const QString &right, int leftLine, int rightLine,
                           qint64 byteOffset);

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
    bool m_bytePreview = false;
};

}
#endif
