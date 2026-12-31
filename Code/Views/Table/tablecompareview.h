#ifndef LQCOMPARE_TABLECOMPAREVIEW_H
#define LQCOMPARE_TABLECOMPAREVIEW_H

#include <QAbstractTableModel>
#include <QSet>
#include <QWidget>
#include <QVector>

class QAction;
class QActionGroup;
class QSplitter;
class QToolButton;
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
    void setRows(const QVector<int> &rows);
    void setMarkedRows(const QSet<int> &rows);
    int visibleRow(int resultRow) const;
    int resultRow(int visibleRow) const;

private:
    TableCompareSession *m_session;
    bool m_left;
    QVector<int> m_rows;
    QSet<int> m_marks;
};

class TableCompareView : public QWidget {
    Q_OBJECT
public:
    explicit TableCompareView(TableCompareSession *session, QWidget *parent = nullptr);
    bool hasSearchText() const { return !m_searchText.isEmpty(); }
    void promptFind();
    void promptGoToRecord();
    void repeatFind(bool backward);
    int differenceTarget(int step, bool edge = false) const;

signals:
    void searchAvailabilityChanged();
    void visibleRowsChanged();

protected:
    bool eventFilter(QObject *watched, QEvent *event) override;

private:
    enum class RowFilter { All, Same, Changed, Orphan, Duplicate, Ragged, Equivalent,
                           Excluded, Exact, Selection, Marked };
    enum class RowOrder { Source, Ascending, Descending, Severity };
    QToolButton *reviewButton(QSplitter *splitter);
    void resetReview();
    QVector<int> reviewRows() const;
    void setRowFilter(RowFilter filter);
    void moveToCell(int row, int column);
    QModelIndex changedCellTarget(int side, const QModelIndex &current, int step, bool wrap) const;
    void moveToChangedCell(int step);
    void moveToMark(int step);
    void toggleMarks();
    void inspectColumn();
    void inspectRow();
    void orderColumns(bool byRight);
    void swapSides();
    bool hideColumn(int column, bool differs) const;
    RowFilter m_rowFilter = RowFilter::All;
    RowOrder m_rowOrder = RowOrder::Source;
    QActionGroup *m_filterActions;
    QActionGroup *m_sortActions;
    QAction *m_hideSkipped;
    QAction *m_keepKeys;
    QAction *m_unmappedOnly;
    QAction *m_linkWidths;
    QAction *m_linkScroll;
    bool m_linkingHeaders = false;
    QSet<int> m_hiddenColumns, m_marks, m_selectedRows;
    int m_sortSide = 0, m_sortColumn = -1;
    int m_valueSide = 0, m_valueColumn = -1;
    QVariant m_value;
    QVector<int> m_visibleDifferences;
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
