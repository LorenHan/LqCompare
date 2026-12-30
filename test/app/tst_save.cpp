#include "MainWindow.h"
#include "clioptions.h"
#include "commandregistry.h"
#include "sessionarea.h"
#include "textmergesession.h"
#include <QFileDialog>
#include <QStatusBar>
#include <QTemporaryDir>
#include <QtTest>

using namespace LqCompare;

class SaveTests : public QObject {
    Q_OBJECT
private slots:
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
