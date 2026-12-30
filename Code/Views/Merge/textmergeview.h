#ifndef LQCOMPARE_TEXTMERGEVIEW_H
#define LQCOMPARE_TEXTMERGEVIEW_H
#include <QPointer>
#include <QWidget>
class QAction;
class QToolBar;
class QLabel;
class QListWidget;
class QPlainTextEdit;
namespace LqCompare {
class TextMergeSession;
class TextMergeView : public QWidget {
    Q_OBJECT
public:
    explicit TextMergeView(TextMergeSession *session, QWidget *parent = nullptr);
    bool hasSearchText() const { return !m_searchText.isEmpty(); }
    void promptFind();
    void repeatFind(bool backward);
signals:
    void searchAvailabilityChanged();
protected:
    bool eventFilter(QObject *watched, QEvent *event) override;
private:
    void updateFindActions();
    void addTools(QToolBar *bar);
    void goToLine();
    void goToConflict();
    QPlainTextEdit *activeFindPane() const;
    QString findPaneName(QPlainTextEdit *pane) const;
    bool findInPane(QPlainTextEdit *pane, const QString &text, bool backward, bool caseSensitive);
    void setUseLocalShortcuts(bool enabled);
    void refresh();
    void highlight(bool navigate, QPlainTextEdit *origin = nullptr);
    void selectSourcePosition(QPlainTextEdit *source);
    void saveOutput(bool choosePath);
    void showError(const QString &error);
    QPointer<TextMergeSession> m_session;
    QPlainTextEdit *m_left = nullptr, *m_base = nullptr, *m_right = nullptr, *m_output = nullptr;
    QWidget *m_baseContainer = nullptr;
    QLabel *m_status = nullptr, *m_outputLabel = nullptr;
    QListWidget *m_conflicts = nullptr;
    QAction *m_acceptLeft = nullptr, *m_acceptRight = nullptr, *m_acceptBase = nullptr;
    QAction *m_leftRight = nullptr, *m_rightLeft = nullptr, *m_resolve = nullptr, *m_reopen = nullptr;
    QAction *m_undo = nullptr, *m_redo = nullptr, *m_save = nullptr;
    QAction *m_find = nullptr, *m_findNext = nullptr, *m_findPrevious = nullptr;
    QPlainTextEdit *m_findPane = nullptr;
    QString m_searchText;
    bool m_searchCaseSensitive = false;
    bool m_searchWholeWords = false;
    bool m_unresolvedOnly = false;
    int m_outputRevision = -1;
    bool m_refreshing = false;
};
}
#endif
