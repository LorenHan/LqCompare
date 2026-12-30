#ifndef LQCOMPARE_SESSIONAREA_H
#define LQCOMPARE_SESSIONAREA_H

#include <QHash>
#include <QPointer>
#include <QTabWidget>
#include <functional>

// 信号里用了 `CompareSession::StatusSeverity` 这个嵌套枚举，只有前置声明是不够的
// ——moc 需要看到完整定义才能把参数类型写进元对象。（同层 Views -> Views，合规。）
#include "comparesession.h"

class QMenu;
namespace LqCompare {
class HomePage;
class CompareSession;

class SessionArea : public QTabWidget
{
    Q_OBJECT
public:
    enum class CloseChoice { Save, Discard, Cancel };
    using ClosePrompt = std::function<CloseChoice(CompareSession *)>;

    explicit SessionArea(QWidget *parent = nullptr);
    HomePage *homePage() const { return m_home; }
    // Takes ownership only when the session can build a view.
    int addSession(CompareSession *session);
    CompareSession *sessionAt(int index) const;
    CompareSession *currentSession() const;
    bool isHomeCurrent() const;
    int sessionCount() const;
    bool closeSession(int index);
    bool closeAllSessions();
    void setClosePrompt(ClosePrompt prompt);
    void installTabTools();

public slots:
    void closeCurrentSession();

signals:
    void populateTabTools(QMenu *menu);
    void sessionCountChanged(int count);
    void sessionClosing(LqCompare::CompareSession *session);
    void activeSessionChanged(LqCompare::CompareSession *session);
    void activeSessionStateChanged();
    void statusTextChanged(const QString &text);
    void statusSeverityChanged(LqCompare::CompareSession::StatusSeverity severity);
    void errorReported(const QString &message, const QString &detail);

private:
    bool eventFilter(QObject *object, QEvent *event) override;
    void buildTabTools(QMenu *menu);
    void switchSession();
    void sortSessions(bool byType);
    QPointer<QWidget> m_previousPage;
    QPointer<QWidget> m_activePage;
    QPointer<QWidget> m_middlePress;
    struct CloseTarget {
        QPointer<QWidget> page;
        QPointer<CompareSession> session;
        quint64 approvedRevision = 0;
    };
    bool hasCloseTarget(const CloseTarget &target) const;
    bool approvalStillCurrent(const CloseTarget &target);
    bool mayClose(CloseTarget &target);
    bool closePages(const QList<QWidget *> &pages);
    void updateLabel(CompareSession *session);
    HomePage *m_home = nullptr;
    QHash<QWidget *, CompareSession *> m_sessions;
    ClosePrompt m_closePrompt;
};
}
#endif
