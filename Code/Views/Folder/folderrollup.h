#ifndef LQCOMPARE_FOLDERROLLUP_H
#define LQCOMPARE_FOLDERROLLUP_H

#include "foldercompare.h"

#include <QDialog>
#include <QSet>

class QComboBox;
class QLabel;
class QLineEdit;
class QPushButton;
class QSortFilterProxyModel;
class QTableView;

namespace LqCompare {

class FolderRollupModel;

class FolderRollupDialog final : public QDialog
{
    Q_OBJECT
public:
    explicit FolderRollupDialog(const Folder::Result &result, QWidget *parent = nullptr);

    QSet<QString> selectedPaths() const;
    QString selectionLabel() const;
    QByteArray json() const;
    QByteArray csv() const;
    bool saveReport(const QString &path, bool asCsv, QString *error = nullptr) const;

private:
    void selectFirstGroup();
    void updateSelection();
    void exportReport();

    FolderRollupModel *m_model;
    QSortFilterProxyModel *m_proxy;
    QTableView *m_table;
    QComboBox *m_grouping;
    QComboBox *m_scope;
    QLineEdit *m_search;
    QLabel *m_empty;
    QLabel *m_selection;
    QPushButton *m_showFiles;
    QPushButton *m_copy;
    QPushButton *m_save;
};

}

#endif
