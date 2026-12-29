#ifndef LQCOMPARE_TABLECOMPAREVIEW_H
#define LQCOMPARE_TABLECOMPAREVIEW_H

#include <QAbstractTableModel>
#include <QWidget>
#include <QVector>

class QAction;
class QCheckBox;
class QComboBox;
class QLabel;
class QLineEdit;
class QPushButton;
class QShortcut;
class QTableView;

namespace LqCompare {
class TableCompareSession;

class TableGridModel : public QAbstractTableModel {
    Q_OBJECT
public:
    enum { CellMetadataRole = Qt::UserRole };
    TableGridModel(TableCompareSession *session, bool left, QObject *parent = nullptr);
    int rowCount(const QModelIndex &parent = {}) const override;
    int columnCount(const QModelIndex &parent = {}) const override;
    QVariant data(const QModelIndex &index, int role = Qt::DisplayRole) const override;
    QVariant headerData(int section, Qt::Orientation orientation, int role) const override;
    void refresh(bool differencesOnly);
    int visibleRow(int resultRow) const;
    int resultRow(int visibleRow) const;

private:
    TableCompareSession *m_session;
    bool m_left;
    QVector<int> m_rows;
};

class TableCompareView : public QWidget {
    Q_OBJECT
public:
    explicit TableCompareView(TableCompareSession *session, QWidget *parent = nullptr);
    bool hasSearchText() const { return !m_searchText.isEmpty(); }
    void promptFind();
    void promptGoToRecord();
    void repeatFind(bool backward);

signals:
    void searchAvailabilityChanged();

protected:
    bool eventFilter(QObject *watched, QEvent *event) override;

private:
    void refresh();
    void refreshGrid();
    void refreshColumns();
    void choosePath(bool left);
    void loadPaths();
    void syncAppliedPaths(bool explicitSubmit = false);
    void applyFormats();
    void editColumns();
    void showCell(bool left, const QModelIndex &index);
    void selectFromGrid(int side, const QModelIndex &index);
    void selectDifference(int index);
    void updateCopyActions(int side);
    void copyCell(int side);
    void copyRows(int side);
    void refreshFindShortcuts();
    void findVisibleCell(int side, bool backward, bool repeat);
    void setFindStatus(const QString &message);
    void showError(const QString &error);
    TableCompareSession *m_session;
    QLineEdit *m_paths[2];
    QString m_appliedPaths[2];
    QComboBox *m_delimiters[2];
    QComboBox *m_encodings[2];
    QCheckBox *m_headers[2];
    QTableView *m_tables[2];
    TableGridModel *m_models[2];
    QAction *m_copyCell[2];
    QAction *m_copyRows[2];
    QShortcut *m_findShortcut;
    QShortcut *m_findNextShortcut;
    QShortcut *m_findPreviousShortcut;
    QShortcut *m_goToRecordShortcut;
    QPushButton *m_goToRecord;
    QString m_searchText;
    bool m_searchCaseSensitive = false;
    int m_activeSide = 0;
    int m_selectionOrigin = -1;
    bool m_linkingHorizontalScroll = false;
    QCheckBox *m_differencesOnly;
    QCheckBox *m_differenceColumns;
    QComboBox *m_alignment;
    QComboBox *m_mapping;
    QLabel *m_summary;
    QLabel *m_findStatus;
    QLabel *m_warnings;
    QLabel *m_error;
};
}
#endif
