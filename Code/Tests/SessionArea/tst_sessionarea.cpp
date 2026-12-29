#include <QtTest>
#include <QLabel>
#include <QApplication>
#include <QMenu>
#include <QMessageBox>
#include <QElapsedTimer>
#include <new>
#include <QPointer>
#include <QTimer>
#include <QTabBar>
#include "sessionarea.h"
#include "comparesession.h"
#include "homepage.h"
using namespace LqCompare;
namespace {
// Force legitimate QObject address reuse instead of depending on the platform
// allocator. The previous page is destroyed before the next page is constructed.
class ReusablePage final : public QLabel {
public:
    explicit ReusablePage(QWidget *parent) : QLabel(QStringLiteral("Content"), parent) {}
    static void *operator new(std::size_t size)
    {
        if (storage && !occupied) { occupied = true; return storage; }
        return ::operator new(size);
    }
    static void operator delete(void *pointer) noexcept
    {
        if (pointer == storage) { occupied = false; return; }
        ::operator delete(pointer);
    }
    static inline void *storage = nullptr;
    static inline bool occupied = false;
};
struct PageStorage {
    PageStorage() { ReusablePage::storage = ::operator new(sizeof(ReusablePage)); }
    ~PageStorage()
    {
        Q_ASSERT(!ReusablePage::occupied);
        ::operator delete(ReusablePage::storage);
        ReusablePage::storage = nullptr;
    }
};
// Keep the logically closed old session alive only in this test. A baseline
// must fail with a wrong decision rather than dereferencing freed memory.
class RetainClosedSession final : public QObject {
    bool eventFilter(QObject *, QEvent *event) override
    {
        return event->type() == QEvent::DeferredDelete;
    }
};
}
class TestSession : public CompareSession {
public:
    TestSession() : CompareSession(QStringLiteral("text")) { setTitle(QStringLiteral("Example")); }
    bool failSave = false;
    bool reusablePage = false;
    std::function<void()> afterSave;
    int saves = 0;
    bool closed = false;
protected:
    QWidget *createView(QWidget *parent) override
    {
        if (reusablePage) return new ReusablePage(parent);
        return new QLabel(QStringLiteral("Content"), parent);
    }
    bool doSave(QString *error) override
    {
        ++saves;
        if (failSave && error) *error = QStringLiteral("disk full");
        if (!failSave && afterSave) afterSave();
        return !failSave;
    }
    void doClose() override { closed = true; }
};
namespace {
TestSession *addOpened(SessionArea &area, const QString &title, bool dirty = false, bool reuse = false)
{
    auto *session = new TestSession;
    session->setTitle(title);
    session->reusablePage = reuse;
    if (!session->open() || area.addSession(session) < 0) qFatal("Cannot add tab fixture");
    session->setDirty(dirty);
    return session;
}

bool duringTabMenu(SessionArea &area, int tabIndex, const std::function<void(QMenu *)> &operation)
{
    auto *bar = area.findChild<QTabBar *>();
    if (!bar || tabIndex <= 0 || tabIndex >= bar->count()) return false;
    area.resize(900, 360);
    area.show();
    QCoreApplication::processEvents();
    bool sawMenu = false;
    QTimer::singleShot(0, &area, [&] {
        auto *menu = qobject_cast<QMenu *>(QApplication::activePopupWidget());
        if (!menu) menu = area.findChild<QMenu *>();
        if (!menu || menu->actions().size() != 4) return;
        sawMenu = true;
        operation(menu);
        // A disabled action cannot select another menu item accidentally.
        if (menu->isVisible()) menu->close();
    });
    QTimer watchdog;
    watchdog.setSingleShot(true);
    QObject::connect(&watchdog, &QTimer::timeout, &area, [&] {
        if (auto *menu = area.findChild<QMenu *>()) menu->close();
    });
    watchdog.start(5000);
    const bool invoked = QMetaObject::invokeMethod(bar, "customContextMenuRequested",
        Qt::DirectConnection, Q_ARG(QPoint, bar->tabRect(tabIndex).center()));
    watchdog.stop();
    return invoked && sawMenu;
}

void activateMenuAction(QMenu *menu, int actionIndex)
{
    auto *action = menu->actions().value(actionIndex);
    if (!action || !action->isEnabled()) return;
    menu->setActiveAction(action);
    QTest::keyClick(menu, Qt::Key_Return);
}
// Let the real QMessageBox::exec event loop run. Answer by its standard
// result (rather than platform-dependent native button geometry).
struct ClosePromptRun {
    bool result = false;
    bool timedOut = false;
    QStringList questions;
};
ClosePromptRun runClosePrompts(SessionArea &area, const std::function<bool()> &close,
                              const std::function<int(int)> &answer)
{
    area.resize(900, 500);
    area.show();
    QCoreApplication::processEvents();
    ClosePromptRun run;
    QPointer<QMessageBox> previous;
    QElapsedTimer elapsed;
    elapsed.start();
    QTimer poll;
    poll.setInterval(5);
    QObject::connect(&poll, &QTimer::timeout, &area, [&] {
        auto *box = qobject_cast<QMessageBox *>(QApplication::activeModalWidget());
        if (!box) box = area.findChild<QMessageBox *>();
        if (!box || !box->isVisible()) return;
        if (elapsed.elapsed() >= 5000) {
            run.timedOut = true;
            box->done(QMessageBox::Cancel);
            return;
        }
        if (box == previous.data()) return;
        previous = box;
        run.questions.append(box->text());
        const int decision = answer(run.questions.size());
        if (previous) previous->done(decision);
    });
    poll.start();
    run.result = close();
    poll.stop();
    return run;
}
}
class SessionAreaTests : public QObject {
    Q_OBJECT
private slots:
    void dirtyCloseCancelAndDiscard() {
        SessionArea area;
        auto *session = new TestSession;
        QVERIFY(session->open());
        QCOMPARE(area.addSession(session), 1);
        session->setDirty(true);
        QVERIFY(area.tabText(1).endsWith(QStringLiteral(" *")));
        area.setClosePrompt([](CompareSession *) { return SessionArea::CloseChoice::Cancel; });
        QVERIFY(!area.closeSession(1));
        QCOMPARE(area.sessionCount(), 1);
        QVERIFY(session->isDirty());
        area.setClosePrompt([](CompareSession *) { return SessionArea::CloseChoice::Discard; });
        QVERIFY(area.closeSession(1));
        QVERIFY(session->closed);
        QCOMPARE(area.sessionCount(), 0);
        QVERIFY(area.isHomeCurrent());
    }
    void failedSaveKeepsTab() {
        SessionArea area;
        auto *session = new TestSession;
        QVERIFY(session->open());
        area.addSession(session);
        session->setDirty(true);
        session->failSave = true;
        area.setClosePrompt([](CompareSession *) { return SessionArea::CloseChoice::Save; });
        QVERIFY(!area.closeSession(1));
        QCOMPARE(session->saves, 1);
        QVERIFY(session->isDirty());
        QCOMPARE(area.sessionCount(), 1);
        session->failSave = false;
        QVERIFY(area.closeSession(1));
        QCOMPARE(session->saves, 2);
    }
    void closeAllCancelKeepsEveryTab() {
        SessionArea area;
        for (int i = 0; i < 3; ++i) {
            auto *session = new TestSession;
            QVERIFY(session->open());
            area.addSession(session);
            session->setDirty(true);
        }
        int questions = 0;
        area.setClosePrompt([&questions](CompareSession *) {
            return ++questions == 2 ? SessionArea::CloseChoice::Cancel : SessionArea::CloseChoice::Discard;
        });
        QVERIFY(!area.closeAllSessions());
        QCOMPARE(questions, 2);
        QCOMPARE(area.sessionCount(), 3);
        for (int i = 1; i <= 3; ++i) QVERIFY(area.sessionAt(i)->isDirty());
    }
    void staleClosePromptDoesNotAffectReplacement_data()
    {
        QTest::addColumn<int>("answer");
        QTest::newRow("discard") << int(QMessageBox::Discard);
        QTest::newRow("save") << int(QMessageBox::Save);
        QTest::newRow("cancel") << int(QMessageBox::Cancel);
    }
    void staleClosePromptDoesNotAffectReplacement()
    {
        QFETCH(int, answer);
        PageStorage storage;
        RetainClosedSession retain;
        SessionArea area;
        QPointer<TestSession> original = addOpened(area, QStringLiteral("same title"), true, true);
        original->installEventFilter(&retain);
        QPointer<QWidget> oldPage = original->widget();
        const quintptr oldAddress = reinterpret_cast<quintptr>(oldPage.data());
        QSignalSpy errors(&area, &SessionArea::errorReported);
        QPointer<TestSession> replacement;
        bool innerClosed = false, reused = false;
        const auto run = runClosePrompts(area, [&] { return area.closeSession(1); }, [&](int question) {
            if (question == 1) {
                original->setDirty(false); // completion of the old session is independent of this prompt
                innerClosed = area.closeSession(area.indexOf(oldPage.data()));
                if (oldPage) QCoreApplication::sendPostedEvents(oldPage.data(), QEvent::DeferredDelete);
                replacement = addOpened(area, QStringLiteral("same title"), true, true);
                reused = !oldPage && reinterpret_cast<quintptr>(replacement->widget()) == oldAddress;
            }
            return answer;
        });
        QVERIFY(!run.timedOut);
        QCOMPARE(run.questions.size(), 1);
        QVERIFY(innerClosed && reused);
        QVERIFY(original && original->closed);
        QCOMPARE(original->saves, 0);
        QCOMPARE(errors.count(), 0);
        QCOMPARE(run.result, answer != int(QMessageBox::Cancel));
        QCOMPARE(area.sessionCount(), 1);
        QVERIFY(replacement && replacement->isDirty() && !replacement->closed);
        QCOMPARE(replacement->saves, 0);
        QCOMPARE(area.sessionAt(1), replacement.data());
    }

    void closeAllDoesNotExpandOriginalBatch_data()
    {
        QTest::addColumn<int>("replaceDuring");
        QTest::addColumn<bool>("cancelLater");
        QTest::newRow("later-target-replaced") << 1 << false;
        QTest::newRow("current-target-replaced") << 2 << false;
        QTest::newRow("later-target-replaced-then-cancel") << 1 << true;
        QTest::newRow("current-target-replaced-then-cancel") << 2 << true;
    }
    void closeAllDoesNotExpandOriginalBatch()
    {
        QFETCH(int, replaceDuring);
        QFETCH(bool, cancelLater);
        PageStorage storage;
        RetainClosedSession retain;
        SessionArea area;
        QPointer<TestSession> first = addOpened(area, QStringLiteral("A original"), true);
        QPointer<TestSession> old = addOpened(area, QStringLiteral("B original"), true, true);
        QPointer<TestSession> last = addOpened(area, QStringLiteral("C original"), true);
        old->installEventFilter(&retain);
        QPointer<QWidget> oldPage = old->widget();
        const quintptr oldAddress = reinterpret_cast<quintptr>(oldPage.data());
        QSignalSpy errors(&area, &SessionArea::errorReported);
        bool innerClosed = false, reused = false;
        QPointer<TestSession> replacement;
        const auto run = runClosePrompts(area, [&] { return area.closeAllSessions(); }, [&](int question) {
            if (question == replaceDuring) {
                old->setDirty(false);
                innerClosed = area.closeSession(area.indexOf(oldPage.data()));
                if (oldPage) QCoreApplication::sendPostedEvents(oldPage.data(), QEvent::DeferredDelete);
                replacement = addOpened(area, QStringLiteral("D new and unsaved"), true, true);
                reused = !oldPage && reinterpret_cast<quintptr>(replacement->widget()) == oldAddress;
            }
            const int expectedLastQuestion = replaceDuring == 1 ? 2 : 3;
            return cancelLater && question == expectedLastQuestion
                   ? int(QMessageBox::Cancel) : int(QMessageBox::Discard);
        });
        QVERIFY(!run.timedOut);
        QVERIFY(innerClosed && reused);
        QCOMPARE(run.questions.size(), replaceDuring == 1 ? 2 : 3);
        QVERIFY(run.questions.first().contains(QStringLiteral("A original")));
        QVERIFY(run.questions.last().contains(QStringLiteral("C original")));
        if (replaceDuring == 2) QVERIFY(run.questions.at(1).contains(QStringLiteral("B original")));
        // MainWindow uses this return value to decide whether to exit. New
        // unapproved tabs remaining open must prevent application shutdown.
        QVERIFY(!run.result);
        QCOMPARE(errors.count(), 0);
        QVERIFY(old && old->closed);
        QCOMPARE(old->saves, 0);
        QVERIFY(replacement && replacement->isDirty() && !replacement->closed);
        QCOMPARE(replacement->saves, 0);
        QCOMPARE(area.sessionCount(), cancelLater ? 3 : 1);
        if (cancelLater) {
            QVERIFY(first && last && first->isDirty() && last->isDirty());
            QVERIFY(!first->closed && !last->closed);
            QCOMPARE(first->saves, 0);
            QCOMPARE(last->saves, 0);
        } else {
            QCOMPARE(area.sessionAt(1), replacement.data());
        }
    }

    void staleSaveCompletionDoesNotCloseReplacement()
    {
        PageStorage storage;
        RetainClosedSession retain;
        SessionArea area;
        QPointer<TestSession> old = addOpened(area, QStringLiteral("same title"), true, true);
        old->installEventFilter(&retain);
        QPointer<QWidget> oldPage = old->widget();
        const quintptr oldAddress = reinterpret_cast<quintptr>(oldPage.data());
        QPointer<TestSession> replacement;
        bool innerClosed = false, reused = false;
        old->afterSave = [&] {
            // A save can emit callbacks or enter its own modal event loop.
            // The original approved save has completed; the new tab has not
            // been approved for closing and cannot inherit that decision.
            old->setDirty(false);
            innerClosed = area.closeSession(area.indexOf(oldPage.data()));
            if (oldPage) QCoreApplication::sendPostedEvents(oldPage.data(), QEvent::DeferredDelete);
            replacement = addOpened(area, QStringLiteral("same title"), true, true);
            reused = !oldPage && reinterpret_cast<quintptr>(replacement->widget()) == oldAddress;
        };
        const auto run = runClosePrompts(area, [&] { return area.closeAllSessions(); },
                                         [](int) { return int(QMessageBox::Save); });
        QVERIFY(!run.timedOut);
        QCOMPARE(run.questions.size(), 1);
        QVERIFY(innerClosed && reused);
        QVERIFY(old && old->closed);
        QCOMPARE(old->saves, 1);
        QVERIFY(!run.result);
        QCOMPARE(area.sessionCount(), 1);
        QVERIFY(replacement && replacement->isDirty() && !replacement->closed);
        QCOMPARE(replacement->saves, 0);
    }

    void detachedPageCannotBeSavedByOldPrompt()
    {
        SessionArea area;
        auto *session = addOpened(area, QStringLiteral("detached"), true);
        const auto run = runClosePrompts(area, [&] { return area.closeSession(1); }, [&](int) {
            area.removeTab(area.indexOf(session->widget()));
            return int(QMessageBox::Save);
        });
        QVERIFY(!run.timedOut);
        QCOMPARE(run.questions.size(), 1);
        QCOMPARE(area.indexOf(session->widget()), -1);
        QCOMPARE(session->saves, 0);
        QVERIFY(!session->closed && session->isDirty());
    }

    void subsequentDirtyReportInvalidatesEarlierDecision_data()
    {
        QTest::addColumn<int>("firstChoice"); // 0 clean, 1 Save, 2 Discard
        QTest::newRow("clean-then-dirty") << 0;
        QTest::newRow("saved-then-dirty") << 1;
        QTest::newRow("discard-approved-then-dirty-again") << 2;
    }
    void subsequentDirtyReportInvalidatesEarlierDecision()
    {
        QFETCH(int, firstChoice);
        SessionArea area;
        auto *first = addOpened(area, QStringLiteral("A"), firstChoice != 0);
        auto *second = addOpened(area, QStringLiteral("B"), true);
        QSignalSpy errors(&area, &SessionArea::errorReported);
        QStringList prompts;
        area.setClosePrompt([&](CompareSession *session) {
            prompts.append(session->title());
            if (session == second) {
                // Real mutable sessions report a dirty edit even if the dirty
                // marker was already true (no dirtyChanged signal).
                first->setDirty(true);
                return SessionArea::CloseChoice::Discard;
            }
            return firstChoice == 1 ? SessionArea::CloseChoice::Save : SessionArea::CloseChoice::Discard;
        });
        QVERIFY(!area.closeAllSessions());
        QCOMPARE(prompts, firstChoice == 0 ? QStringList{QStringLiteral("B")}
                                           : (QStringList{QStringLiteral("A"), QStringLiteral("B")}));
        QCOMPARE(area.sessionCount(), 2);
        QVERIFY(!first->closed && !second->closed);
        QVERIFY(first->isDirty() && second->isDirty());
        QCOMPARE(first->saves, firstChoice == 1 ? 1 : 0);
        QCOMPARE(second->saves, 0);
        QCOMPARE(errors.count(), 1);
        // The next explicit attempt can approve the current content normally.
        area.setClosePrompt([](CompareSession *) { return SessionArea::CloseChoice::Discard; });
        QVERIFY(area.closeAllSessions());
        QCOMPARE(area.sessionCount(), 0);
    }

    void dirtyReportDuringOwnPromptDoesNotUseStaleSave()
    {
        SessionArea area;
        auto *session = addOpened(area, QStringLiteral("current"), true);
        QSignalSpy errors(&area, &SessionArea::errorReported);
        area.setClosePrompt([](CompareSession *session) {
            session->setDirty(true);
            return SessionArea::CloseChoice::Save;
        });
        QVERIFY(!area.closeSession(1));
        QCOMPARE(session->saves, 0);
        QVERIFY(session->isDirty() && !session->closed);
        QCOMPARE(errors.count(), 1);
    }

    void closingCallbackCannotDiscardNewEditInLaterTarget()
    {
        SessionArea area;
        auto *first = addOpened(area, QStringLiteral("first"), true);
        auto *second = addOpened(area, QStringLiteral("second"), true);
        QSignalSpy errors(&area, &SessionArea::errorReported);
        area.setClosePrompt([](CompareSession *) { return SessionArea::CloseChoice::Discard; });
        QObject::connect(&area, &SessionArea::sessionClosing, &area, [&](CompareSession *closing) {
            if (closing == first) second->setDirty(true);
        });
        // The callback is in the commit phase: already closed first cannot
        // be rolled back, but the newly modified later page must remain.
        QVERIFY(!area.closeAllSessions());
        QVERIFY(first->closed);
        QCOMPARE(area.sessionCount(), 1);
        QCOMPARE(area.sessionAt(1), second);
        QVERIFY(second->isDirty() && !second->closed);
        QCOMPARE(second->saves, 0);
        QCOMPARE(errors.count(), 1);
    }

    void benignStatusAndIndependentCleanDoNotInvalidateDecision_data()
    {
        QTest::addColumn<bool>("savedIndependently");
        QTest::newRow("status-progress") << false;
        QTest::newRow("independent-save-now-clean") << true;
    }
    void benignStatusAndIndependentCleanDoNotInvalidateDecision()
    {
        QFETCH(bool, savedIndependently);
        SessionArea area;
        auto *first = addOpened(area, QStringLiteral("first"), true);
        auto *second = addOpened(area, QStringLiteral("second"), true);
        bool saved = false;
        QSignalSpy errors(&area, &SessionArea::errorReported);
        area.setClosePrompt([&](CompareSession *session) {
            if (session == second) {
                first->setStatusText(QStringLiteral("updated status"));
                first->reportProgress(1, 2);
                if (savedIndependently) saved = first->save();
            }
            return SessionArea::CloseChoice::Discard;
        });
        QVERIFY(area.closeAllSessions());
        QCOMPARE(area.sessionCount(), 0);
        QCOMPARE(saved, savedIndependently);
        QCOMPARE(errors.count(), 0);
    }

    void homeStaysProtectedWhenReordered() {
        SessionArea area;
        auto *first = new TestSession;
        auto *second = new TestSession;
        first->open(); second->open();
        area.addSession(first); area.addSession(second);
        auto *bar = area.findChild<QTabBar *>();
        QVERIFY(bar);
        bar->moveTab(2, 0);
        QCOMPARE(area.indexOf(area.homePage()), 0);
        QVERIFY(!area.closeSession(0));
        QCOMPARE(area.sessionCount(), 2);
        QCOMPARE(area.sessionAt(area.indexOf(first->widget())), first);
    }
    void staleRelativeTabMenuNeverClosesUnrelatedSessions_data()
    {
        QTest::addColumn<int>("action");
        QTest::addColumn<int>("timing");
        for (int action : {1, 2}) { // Close Others / Close to the Right
            for (int timing = 0; timing < 3; ++timing) {
                const QByteArray row = QByteArray(action == 1 ? "others-" : "right-")
                    + (timing == 0 ? "target-closed" : timing == 1 ? "same-title-replacement" : "closed-during-activation");
                QTest::newRow(row.constData()) << action << timing;
            }
        }
        QTest::newRow("close-target-closed") << 0 << 0;
    }

    void staleRelativeTabMenuNeverClosesUnrelatedSessions()
    {
        QFETCH(int, action);
        QFETCH(int, timing);
        SessionArea area;
        QPointer<TestSession> left = addOpened(area, QStringLiteral("left pending"), true);
        QPointer<TestSession> anchor = addOpened(area, QStringLiteral("anchor"));
        QPointer<TestSession> right = addOpened(area, QStringLiteral("right pending"), true);
        QPointer<TestSession> trailing = addOpened(area, QStringLiteral("trailing"));
        const int anchorIndex = area.indexOf(anchor->widget());
        QPointer<TestSession> replacement;
        QStringList prompts;
        area.setClosePrompt([&](CompareSession *session) {
            prompts.append(session->title());
            return SessionArea::CloseChoice::Discard;
        });
        bool anchorClosed = false, enabledAfterClose = true;
        QVERIFY(duringTabMenu(area, anchorIndex, [&](QMenu *menu) {
            auto *relativeAction = menu->actions().at(action);
            const auto closeAnchor = [&] {
                if (!anchor) return;
                anchorClosed = area.closeSession(area.indexOf(anchor->widget()));
                if (timing == 1 && anchorClosed) {
                    // Even an identical title and original index are not the
                    // menu's original session. Process deferred deletion too.
                    QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
                    replacement = addOpened(area, QStringLiteral("anchor"), true);
                    area.findChild<QTabBar *>()->moveTab(area.indexOf(replacement->widget()), anchorIndex);
                }
                enabledAfterClose = relativeAction->isEnabled();
            };
            if (timing == 2) {
                // Cover a command already being activated when the anchor closes.
                const auto connection = QObject::connect(relativeAction, &QAction::triggered, menu, closeAnchor);
                activateMenuAction(menu, action);
                QObject::disconnect(connection);
            } else {
                closeAnchor();
                activateMenuAction(menu, action);
            }
        }));
        QVERIFY(anchorClosed);
        QCOMPARE(prompts, QStringList());
        QCOMPARE(area.sessionCount(), timing == 1 ? 4 : 3);
        QVERIFY(!enabledAfterClose);
        QVERIFY(left && right && trailing);
        QVERIFY(left->isDirty() && right->isDirty());
        QCOMPARE(left->saves, 0);
        QCOMPARE(right->saves, 0);
        QVERIFY(!left->closed && !right->closed && !trailing->closed);
        QVERIFY(area.indexOf(left->widget()) > 0);
        QVERIFY(area.indexOf(right->widget()) > 0);
        QVERIFY(area.indexOf(trailing->widget()) > 0);
        if (timing == 1) {
            QVERIFY(replacement && replacement->isDirty());
            QVERIFY(!replacement->closed);
            QCOMPARE(area.indexOf(replacement->widget()), anchorIndex);
        }
    }

    void globalCloseAllRetainsUnsavedConfirmationAfterAnchorCloses_data()
    {
        QTest::addColumn<bool>("discard");
        QTest::newRow("cancel") << false;
        QTest::newRow("discard") << true;
    }

    void globalCloseAllRetainsUnsavedConfirmationAfterAnchorCloses()
    {
        QFETCH(bool, discard);
        SessionArea area;
        QPointer<TestSession> left = addOpened(area, QStringLiteral("left pending"), true);
        QPointer<TestSession> anchor = addOpened(area, QStringLiteral("anchor"));
        QPointer<TestSession> right = addOpened(area, QStringLiteral("right pending"), true);
        const int index = area.indexOf(anchor->widget());
        int prompts = 0;
        area.setClosePrompt([&](CompareSession *) {
            ++prompts;
            return discard ? SessionArea::CloseChoice::Discard : SessionArea::CloseChoice::Cancel;
        });
        bool anchorClosed = false, globalEnabled = false;
        QVERIFY(duringTabMenu(area, index, [&](QMenu *menu) {
            anchorClosed = area.closeSession(area.indexOf(anchor->widget()));
            globalEnabled = menu->actions().at(3)->isEnabled();
            activateMenuAction(menu, 3); // Close All is explicitly global.
        }));
        QVERIFY(anchorClosed);
        QVERIFY(globalEnabled);
        QCOMPARE(prompts, discard ? 2 : 1);
        QCOMPARE(area.sessionCount(), discard ? 0 : 2);
        if (!discard) {
            QVERIFY(left && right && left->isDirty() && right->isDirty());
            QVERIFY(!left->closed && !right->closed);
        }
    }

    void closeRightUsesCurrentOrderForLiveAnchor()
    {
        SessionArea area;
        QPointer<TestSession> left = addOpened(area, QStringLiteral("left"));
        QPointer<TestSession> anchor = addOpened(area, QStringLiteral("anchor"));
        QPointer<TestSession> right = addOpened(area, QStringLiteral("right"));
        const int index = area.indexOf(anchor->widget());
        QVERIFY(duringTabMenu(area, index, [&](QMenu *menu) {
            area.findChild<QTabBar *>()->moveTab(index, 1);
            activateMenuAction(menu, 2);
        }));
        QCOMPARE(area.sessionCount(), 1);
        QVERIFY(anchor && !anchor->closed);
        QCOMPARE(area.sessionAt(1), anchor.data());
        QCOMPARE(area.indexOf(area.homePage()), 0);
    }

    void liveCloseOthersHonoursUnsavedVeto()
    {
        SessionArea area;
        auto *left = addOpened(area, QStringLiteral("left"));
        auto *anchor = addOpened(area, QStringLiteral("anchor"));
        auto *right = addOpened(area, QStringLiteral("right pending"), true);
        int prompts = 0;
        area.setClosePrompt([&](CompareSession *) {
            ++prompts;
            return SessionArea::CloseChoice::Cancel;
        });
        QVERIFY(duringTabMenu(area, area.indexOf(anchor->widget()), [&](QMenu *menu) {
            activateMenuAction(menu, 1);
        }));
        QCOMPARE(prompts, 1);
        QCOMPARE(area.sessionCount(), 3);
        QVERIFY(!left->closed && !anchor->closed && !right->closed);
        QVERIFY(right->isDirty());
    }

    void onlyActiveStatusIsForwarded() {
        SessionArea area;
        auto *first = new TestSession;
        auto *second = new TestSession;
        first->open(); second->open();
        area.addSession(first); area.addSession(second);
        QSignalSpy spy(&area, &SessionArea::statusTextChanged);
        first->setStatusText(QStringLiteral("Background"));
        QCOMPARE(spy.count(), 0);
        second->setStatusText(QStringLiteral("Foreground"));
        QCOMPARE(spy.count(), 1);
        area.setCurrentWidget(first->widget());
        QCOMPARE(spy.last().first().toString(), QStringLiteral("Background"));
    }
};
QTEST_MAIN(SessionAreaTests)
#include "tst_sessionarea.moc"
