#include "MainWindow.h"
#include "clioptions.h"
#include "sessionarea.h"
#include "textcomparesession.h"
#include "textmergesession.h"
#include <QtTest>

using namespace LqCompare;

class ExternalTools : public QObject {
    Q_OBJECT
    QTemporaryDir dir;
    QString left = dir.filePath("old file.txt");
    QString right = dir.filePath("new=file.txt");
    QString base = dir.filePath("ancestor.txt");

private slots:
    void initTestCase()
    {
        for (const auto &path : {left, right, base}) {
            QFile file(path);
            QVERIFY(file.open(QIODevice::WriteOnly));
            QVERIFY(file.write("start\n" + path.toUtf8() + "\nend\n") > 0);
        }
    }

    void openAtRightSourceLine()
    {
        const auto result = Cli::parse({"/BaSe:" + left, "/mine:" + right, "/Line:2",
            "/basename:before", "/minename:after"}, Cli::Platform::Windows);
        QVERIFY2(result.ok(), qPrintable(result.error));
        MainWindow window;
        QVERIFY(window.openRequest(result.request));
        auto *session = qobject_cast<TextCompareSession *>(window.findChild<SessionArea *>()->currentSession());
        QVERIFY(session);
        QCOMPARE(session->leftPath(), left);
        QCOMPARE(session->rightPath(), right);
        QVERIFY(session->title().contains("before"));
        QVERIFY(session->title().contains("after"));
        QCOMPARE(session->statusText(), QString("Right file, line 2"));
    }

    void threeWayMapping()
    {
        auto output = dir.filePath("merged.txt");
        const auto result = Cli::parse({"/base:" + base, "/theirs:" + left, "/mine:" + right,
            "/merged:" + output, "/theirsname:incoming", "/minename:working",
            "/basename:common", "/mergedname:final", "--encoding=ISO-8859-1", "--left-encoding=UTF-8"},
            Cli::Platform::Windows);
        QVERIFY2(result.ok(), qPrintable(result.error));
        MainWindow window;
        QVERIFY(window.openRequest(result.request));
        auto *session = qobject_cast<TextMergeSession *>(window.findChild<SessionArea *>()->currentSession());
        QVERIFY(session);
        QCOMPARE(session->leftPath(), left);
        QCOMPARE(session->rightPath(), right);
        QCOMPARE(session->basePath(), base);
        QCOMPARE(session->outputPath(), output);
        QCOMPARE(session->baseDocument().codecName(), QByteArray("ISO-8859-1"));
        QCOMPARE(session->leftDocument().codecName(), QByteArray("UTF-8"));
        QCOMPARE(session->rightDocument().codecName(), QByteArray("ISO-8859-1"));
        QVERIFY(!QFileInfo::exists(output));
        for (const auto &label : {"incoming", "working", "common", "final"})
            QVERIFY(session->title().contains(label));
    }

    void positionalAndNative()
    {
        const auto swapped = Cli::parse({"/base:first", "/mine:second", "/reversedpatch"}, Cli::Platform::Windows);
        QVERIFY(swapped.ok());
        QCOMPARE(swapped.request.left, QString("second"));
        QCOMPARE(swapped.request.right, QString("first"));
        QVERIFY(Cli::parse({"/help"}, Cli::Platform::Windows).request.help);
        QVERIFY(!Cli::parse({"--unknown", "--", "--json"}).request.json);
        const QStringList special{"/base:a", "/mine:b"};
        for (const auto &result : {Cli::parse(special, Cli::Platform::Posix),
             Cli::parse(QStringList{"--"} + special, Cli::Platform::Windows)}) {
            QVERIFY(result.ok());
            QCOMPARE(result.request.left, special[0]);
            QCOMPARE(result.request.right, special[1]);
            QVERIFY(result.request.sessionType.isEmpty());
        }
        const auto reversed = Cli::parse({"--swap", "--left-read-only", "--left-label=original",
            "--left-encoding=ISO-8859-1", "--left-line=3", left, right});
        QVERIFY2(reversed.ok(), qPrintable(reversed.error));
        QCOMPARE(reversed.request.right, left);
        QCOMPARE(reversed.request.rightLabel, QString("original"));
        QCOMPARE(reversed.request.rightEncoding, QByteArray("ISO-8859-1"));
        QVERIFY(reversed.request.rightReadOnly);
        MainWindow window;
        QVERIFY(window.openRequest(reversed.request));
        auto *session = window.findChild<SessionArea *>()->currentSession();
        QCOMPARE(session->statusText(), QString("Left file, line 3"));
    }
};

QTEST_MAIN(ExternalTools)
#include "tst_external.moc"
