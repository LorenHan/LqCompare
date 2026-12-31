#ifndef LQCOMPARE_RELOCATIONDIALOG_H
#define LQCOMPARE_RELOCATIONDIALOG_H

#include "relocations.h"
#include <QDialog>
#include <memory>

class QComboBox;
class QLabel;
class QLineEdit;
class QPushButton;
class QTableView;

namespace LqCompare {

class RelocationDialog : public QDialog {
    Q_OBJECT
public:
    explicit RelocationDialog(const Folder::Result &scan, Qt::CaseSensitivity names, QWidget *parent);
    ~RelocationDialog() override;

signals:
    void comparePair(const QString &left, const QString &right);

private:
    void done(int result) override;
    void showResults();
    void compareCurrent();
    Folder::Result m_scan;
    Folder::Relocations m_review;
    std::shared_ptr<std::atomic_bool> m_cancelled = std::make_shared<std::atomic_bool>(false);
    bool m_verifying = false;
    int m_exact = 0;
    QComboBox *m_mode;
    QLineEdit *m_search;
    QLabel *m_summary;
    QLabel *m_note;
    QTableView *m_table;
    QPushButton *m_open;
    QPushButton *m_copy;
    QPushButton *m_close;
};

}
#endif
