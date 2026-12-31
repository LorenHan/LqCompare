#ifndef LQCOMPARE_RELOCATIONDIALOG_H
#define LQCOMPARE_RELOCATIONDIALOG_H

#include "relocations.h"
#include <QDialog>

class QLabel;
class QPushButton;
class QTableView;
class QThread;

namespace LqCompare {

class RelocationDialog : public QDialog {
    Q_OBJECT
public:
    explicit RelocationDialog(const Folder::Result &scan, Qt::CaseSensitivity names, QWidget *parent);
    ~RelocationDialog() override;

signals:
    void comparePair(const QString &left, const QString &right);

private:
    void showResults();
    void compareCurrent();
    Folder::Result m_scan;
    Folder::Relocations m_review;
    std::atomic_bool m_cancelled{false};
    QThread *m_worker;
    QLabel *m_summary;
    QLabel *m_note;
    QTableView *m_table;
    QPushButton *m_open;
    QPushButton *m_copy;
    QPushButton *m_close;
};

}
#endif
