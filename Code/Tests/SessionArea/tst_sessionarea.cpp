#include <QtTest>
#include <QLabel>
#include <QApplication>
#include <QMenu>
#include <QPointer>
#include <QTimer>
#include <QTabBar>
#include "sessionarea.h"
#include "comparesession.h"
#include "homepage.h"
using namespace LqCompare;
class TestSession : public CompareSession {
public:
    TestSession() : CompareSession(QStringLiteral("text")) { setTitle(QStringLiteral("Example")); }
    bool failSave = false;
    int saves = 0;
    bool closed = false;
protected:
    QWidget *createView(QWidget *parent) override { return new QLabel(QStringLiteral("Content"), parent); }
    bool doSave(QString *error) override { ++saves; if (failSave && error) *error = QStringLiteral("disk full"); return !failSave; }
    void doClose() override { closed = true; }
};
namespace {
TestSession *addOpened(SessionArea &area, const QString &title, bool dirty = false)
{
    auto *session = new TestSession;
    session->setTitle(title);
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
