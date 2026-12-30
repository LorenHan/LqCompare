#include "MainWindow.h"
#include "clioptions.h"
#include "commandregistry.h"
#include "sessionarea.h"
#include "textmergesession.h"
#include "textcomparesession.h"
#include "foldercomparesession.h"
#include <QCheckBox>
#include <QMenu>
#include <QPushButton>
#include <QFileDialog>
#include <QStatusBar>
#include <QTemporaryDir>
#include <QtTest>

using namespace LqCompare;

class SaveTests : public QObject {
    Q_OBJECT
private slots:
    void rulePersistence()
    {
        QTemporaryDir dir;
        const auto left = dir.filePath("left.txt");
        const auto right = dir.filePath("right.txt");
        for (const auto &path : {left, right}) {
            QFile f(path);
            QVERIFY(f.open(QIODevice::WriteOnly));
            QVERIFY(f.write(path == left ? "1. item 0xABC" : "2. ITEM 0xDEF") > 0);
        }
        const auto request = Cli::parse({"--type=text", "--ignore-leading-numbers", "--alignment=patience", left, right});
        QVERIFY(request.ok());
        MainWindow window;
        QVERIFY(window.openRequest(request.request));
        auto *session = qobject_cast<TextCompareSession *>(window.findChild<SessionArea *>()->currentSession());
        QVERIFY(session);
        auto *advanced = session->widget()->findChild<QPushButton *>("textAdvancedRules");
        QVERIFY(advanced);
        auto *menu = advanced->menu();
        menu->aboutToShow();
        QVERIFY(menu->findChild<QAction *>("leading-number")->isChecked());
        auto *addresses = menu->findChild<QAction *>("hex-address");
        QVERIFY(addresses);
        addresses->trigger();
        QVERIFY(session->differenceCount());
        session->widget()->findChild<QCheckBox *>("ignoreCase")->click();
        QCOMPARE(session->differenceCount(), 0);
        QCOMPARE(session->comparisonOptions().alignment, Text::Alignment::Patience);
        QVERIFY(session->sessionSettings()->value("text.ignore.hex-address").toBool());
        QVERIFY(!session->isDirty());
        menu->actions().last()->trigger();
        QCOMPARE(session->differenceCount(), 1);
        QVERIFY(session->comparisonOptions().replacements.isEmpty());
        QCOMPARE(session->comparisonOptions().alignment, Text::Alignment::Myers);
        QVERIFY(!session->isDirty());
    }

    void folderLaunchOptions()
    {
        QTemporaryDir dir;
        QVERIFY(QDir(dir.path()).mkdir("left"));
        QVERIFY(QDir(dir.path()).mkdir("right"));
        const auto request = Cli::parse({"--type=folder", "--no-recursive", "--ignore-name-case",
                                         "--mask=*.txt", "--time-tolerance=30", "left", "right"});
        QVERIFY(request.ok());
        MainWindow window;
        QVERIFY(window.openRequest(request.request, dir.path()));
        auto *session = qobject_cast<FolderCompareSession *>(window.findChild<SessionArea *>()->currentSession());
        QVERIFY(session);
        const auto options = session->comparisonOptions();
        QVERIFY(!options.recursive);
        QCOMPARE(options.scanMaskDeclaration, QString("*.txt"));
        QCOMPARE(options.nameCaseSensitivity, Qt::CaseInsensitive);
        QCOMPARE(options.timeToleranceMs, 30);
    }

    void unresolved_data()
    {
        QTest::addColumn<bool>("saveAs");
        QTest::newRow("no-output") << false;
        QTest::newRow("existing-path") << true;
    }

    void unresolved()
    {
        QFETCH(bool, saveAs);
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        Cli::Request request;
        request.sessionType = "text-merge";
        request.left = dir.filePath("left");
        request.right = dir.filePath("right");
        request.base = dir.filePath("base");
        if (saveAs) request.output = dir.filePath("original");
        for (const auto &path : Cli::inputPaths(request)) {
            QFile file(path);
            QVERIFY(file.open(QIODevice::WriteOnly));
            QVERIFY(file.write(QFileInfo(path).fileName().toUtf8() + '\n') > 0);
        }
        MainWindow window;
        window.show();
        QVERIFY(window.openRequest(request));
        auto *session = qobject_cast<TextMergeSession *>(window.findChild<SessionArea *>()->currentSession());
        QVERIFY(session);
        QCOMPARE(session->unresolvedCount(), 1);
        const auto revision = session->dirtyRevision();
        bool prompted = false;
        QTimer dismiss;
        connect(&dismiss, &QTimer::timeout, this, [&] {
            if (auto *dialog = qobject_cast<QFileDialog *>(QApplication::activeModalWidget())) {
                prompted = true;
                dialog->reject();
            }
        });
        dismiss.start(10);
        QVERIFY(CommandRegistry::instance().trigger(saveAs ? "file.saveas" : "file.save"));
        QVERIFY(!prompted);
        QVERIFY(window.statusBar()->currentMessage().contains("1 unresolved"));
        QCOMPARE(session->outputPath(), request.output);
        QCOMPARE(session->dirtyRevision(), revision);
        if (saveAs) {
            QVERIFY(!QFileInfo::exists(request.output));
            QVERIFY(session->resolveCurrent(Merge::Resolution::Left));
            QVERIFY(CommandRegistry::instance().trigger("file.save"));
            QFile saved(request.output);
            QVERIFY(saved.open(QIODevice::ReadOnly));
            QCOMPARE(saved.readAll(), QByteArray("left\n"));
        }
    }
};

QTEST_MAIN(SaveTests)
#include "tst_save.moc"
