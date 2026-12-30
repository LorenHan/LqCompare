#include "MainWindow.h"
#include "commandregistry.h"
#include <QClipboard>
#include <QSemaphore>
#include <QStatusBar>
#include <QThread>
#include <QtTest>
#ifdef Q_OS_WIN
#include <qt_windows.h>
#endif

using namespace LqCompare;

class ReportClipboard : public QObject {
    Q_OBJECT

private slots:
    void lockedClipboardDoesNotReportSuccess()
    {
#ifdef Q_OS_WIN
        if (QGuiApplication::platformName() != "windows") QSKIP("Requires the native Windows clipboard.");
        QTemporaryDir dir;
        const auto a = dir.filePath("original.csv");
        const auto b = dir.filePath("modified.csv");
        for (const auto &path : {a, b}) {
            QFile file(path);
            QVERIFY(file.open(QIODevice::WriteOnly));
            QVERIFY(file.write(path == a ? "id,name\n1,abc\n" : "id,name\n1,xyz\n") > 0);
        }

        MainWindow window;
        QVERIFY(window.openComparison("table", a, b));
        auto &commands = CommandRegistry::instance();
        const auto *command = commands.find("report.clipboard");
        QVERIFY(command && command->enabled);
        // 在另一线程短暂占用剪贴板，不读取或修改原有内容。
        QSemaphore ready, release;
        bool held = false;
        QScopedPointer<QThread> owner(QThread::create([&] {
            HWND window = CreateWindowExW(0, L"STATIC", L"Clipboard lock", 0, 0, 0, 0, 0,
                                          HWND_MESSAGE, nullptr, nullptr, nullptr);
            held = window && OpenClipboard(window);
            ready.release();
            if (held) {
                release.acquire();
                CloseClipboard();
            }
            if (window) DestroyWindow(window);
        }));
        owner->start();
        ready.acquire();
        const bool triggered = held && commands.trigger("report.clipboard");
        release.release();
        owner->wait();
        QVERIFY2(held, "The test could not obtain the clipboard.");
        QVERIFY(triggered);
        const auto status = window.statusBar()->currentMessage();
        QVERIFY2(status.contains("clipboard is busy"), qPrintable(status));
        QVERIFY(commands.trigger("report.clipboard"));
        QVERIFY(window.statusBar()->currentMessage().startsWith("Table difference CSV copied"));
        QVERIFY(QApplication::clipboard()->text().contains("left_record_1based"));
#else
        QSKIP("Requires Windows.");
#endif
    }
};

QTEST_MAIN(ReportClipboard)
#include "tst_reportclipboard_win.moc"
