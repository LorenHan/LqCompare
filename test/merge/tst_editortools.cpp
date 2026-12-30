#include "edittools.h"
#include "textcomparesession.h"
#include "textmergesession.h"

#include <QtTest>
#include <QAction>
#include <QCheckBox>
#include <QClipboard>
#include <QDialogButtonBox>
#include <QInputDialog>
#include <QLineEdit>
#include <QListWidget>
#include <QMenu>
#include <QMessageBox>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QTextBlock>

using namespace LqCompare;

namespace {
bool writeFile(const QString &path, const QByteArray &data)
{
    QFile file(path);
    return file.open(QIODevice::WriteOnly) && file.write(data) == data.size();
}

struct Fixture {
    QTemporaryDir dir;
    QString base = dir.filePath("base.txt");
    QString left = dir.filePath("left.txt");
    QString right = dir.filePath("right.txt");
    QString output = dir.filePath("output.txt");
    TextMergeSession session{base, left, right, output};
    QScopedPointer<QWidget> view;
    bool open()
    {
        if (!writeFile(base, "a\ncommon\nb\nsame\nc\n")
            || !writeFile(left, "one\ncommon\ntwo\nsame\nthree\n")
            || !writeFile(right, "four\ncommon\nfive\nsame\nsix\n")
            || !session.open() || session.unresolvedCount() != 3) return false;
        view.reset(session.createWidget());
        view->resize(1300, 600);
        view->show();
        QApplication::processEvents();
        return true;
    }
    void run(const QString &name)
    {
        auto *action = view->findChild<QAction *>(name);
        QVERIFY2(action, qPrintable(name));
        action->trigger();
    }
};

void setInt(int value)
{
    QTimer::singleShot(0, [value] {
        auto *dialog = qobject_cast<QInputDialog *>(QApplication::activeModalWidget());
        if (!dialog) qFatal("Integer dialog missing");
        dialog->setIntValue(value);
        dialog->accept();
    });
}
}

class EditorToolsTests : public QObject {
    Q_OBJECT
private slots:
    void transforms_data()
    {
        QTest::addColumn<QString>("id");
        QTest::addColumn<QString>("input");
        QTest::addColumn<QString>("expected");
        const auto row = [](const char *id, const QString &input, const QString &expected) {
            QTest::newRow(id) << QString::fromLatin1(id) << input << expected;
        };
        row("textUpper", QStringLiteral("a\u00e9"), QStringLiteral("A\u00c9"));
        row("textLower", QStringLiteral("B\u00c9"), QStringLiteral("b\u00e9"));
        row("textCapitalize", QStringLiteral("a\u0301bc def"), QStringLiteral("A\u0301bc Def"));
        row("trimStart", "\t red\n  blue \n", "red\nblue \n");
        row("trimEnd", QStringLiteral("red \t\n blue\u00a0 "), QStringLiteral("red\n blue\u00a0"));
        row("indentLines", "one\ntwo\n", "    one\n    two\n");
        row("outdentLines", "     one\n\ttwo\n  three", " one\ntwo\nthree");
        row("tabsToSpaces", "\ta\tb", "    a   b");
        row("spacesToTabs", "     one\n  two", "\t one\n  two");
        row("uniqueLines", "b\na\nb\nA\n", "b\na\nA\n");
        row("removeBlank", "\n \t\none\n\ntwo\n", "one\ntwo\n");
        row("reverseLines", "a\nb\nc\n", "c\nb\na\n");
        row("joinLines", "one\ntwo\n", "one two\n");
        row("sortLines", "file2\nfile10\n", "file10\nfile2\n");
        row("sortNatural", "file10\nfile2\n", "file2\nfile10\n");
    }
    void transforms()
    {
        QFETCH(QString, id);
        QFETCH(QString, input);
        QFETCH(QString, expected);
        QPlainTextEdit editor;
        QMenu menu;
        addEditorTools(&menu, &editor);
        auto *command = menu.findChild<QAction *>(id);
        QVERIFY(command);
        editor.setPlainText(input);
        command->trigger();
        const auto raw = [&] {
            return editor.document()->toRawText().replace(QChar::ParagraphSeparator, QLatin1Char('\n'));
        };
        QCOMPARE(raw(), expected);
        editor.undo();
        QCOMPARE(raw(), input);
        QVERIFY(!editor.document()->isUndoAvailable());
        editor.setReadOnly(true);
        command->trigger();
        QCOMPARE(raw(), input);
    }

    void selectionAndSortOptions()
    {
        QPlainTextEdit editor;
        QMenu menu;
        addEditorTools(&menu, &editor);
        editor.setPlainText("head\nb\nA\na\nZ\ntail");
        auto cursor = editor.textCursor();
        cursor.setPosition(5);
        cursor.setPosition(13, QTextCursor::KeepAnchor);
        editor.setTextCursor(cursor);
        menu.findChild<QAction *>("sortIgnoreCase")->setChecked(true);
        menu.findChild<QAction *>("sortLines")->trigger();
        QCOMPARE(editor.toPlainText(), QString("head\nA\na\nb\nZ\ntail"));
        editor.undo();
        QCOMPARE(editor.toPlainText(), QString("head\nb\nA\na\nZ\ntail"));
    }

    void replace_data()
    {
        QTest::addColumn<bool>("all");
        QTest::newRow("next") << false;
        QTest::newRow("selection-only-all") << true;
    }

    void replace()
    {
        QFETCH(bool, all);
        QPlainTextEdit editor;
        QMenu menu;
        addEditorTools(&menu, &editor);
        const QString original = "cat CAT cat";
        editor.setPlainText(original);
        if (all) {
            auto cursor = editor.textCursor();
            cursor.setPosition(7, QTextCursor::KeepAnchor);
            editor.setTextCursor(cursor);
        }
        QTimer::singleShot(0, [all] {
            auto *dialog = qobject_cast<QDialog *>(QApplication::activeModalWidget());
            if (!dialog) qFatal("Replace dialog missing");
            dialog->findChild<QLineEdit *>("replaceFindInput")->setText("cat");
            dialog->findChild<QLineEdit *>("replaceWithInput")->setText("dog");
            if (all) QTimer::singleShot(0, [] {
                auto *summary = qobject_cast<QMessageBox *>(QApplication::activeModalWidget());
                if (!summary || !summary->text().contains("2 matches")) qFatal("Missing replacement count");
                summary->button(QMessageBox::Ok)->click();
            });
            dialog->findChild<QPushButton *>(all ? "replaceAll" : "replaceNext")->click();
        });
        menu.findChild<QAction *>("editorReplace")->trigger();
        QCOMPARE(editor.toPlainText(), all ? QString("dog dog cat") : QString("dog CAT cat"));
        editor.undo();
        QCOMPARE(editor.toPlainText(), original);
    }

    void textEditor_data()
    {
        QTest::addColumn<bool>("stale");
        QTest::newRow("normal") << false;
        QTest::newRow("stale") << true;
    }
    void textEditor()
    {
        QFETCH(bool, stale);
        QTemporaryDir dir;
        const QString path = dir.filePath("file.txt");
        QVERIFY(writeFile(path, "one\r\ntwo\r\n"));
        TextCompareSession session({}, path);
        QVERIFY(session.open());
        QScopedPointer<QWidget> view(session.createWidget());
        QTimer::singleShot(0, [&] {
            auto *dialog = qobject_cast<QDialog *>(QApplication::activeModalWidget());
            if (!dialog) qFatal("Editor missing");
            dialog->findChild<QAction *>("textUpper")->trigger();
            if (stale) {
                if (!session.setText(false, "new\n")) qFatal("Failed to update text");
                QTimer::singleShot(0, [] {
                    auto *message = qobject_cast<QMessageBox *>(QApplication::activeModalWidget());
                    if (!message) qFatal("Warning missing");
                    message->button(QMessageBox::Ok)->click();
                });
            }
            dialog->findChild<QDialogButtonBox *>()->button(QDialogButtonBox::Apply)->click();
        });
        session.editSide(false);
        QCOMPARE(session.rightDocument().bytes(), stale ? QByteArray("new\r\n") : QByteArray("ONE\r\nTWO\r\n"));
        session.undo();
        QCOMPARE(session.rightDocument().bytes(), QByteArray("one\r\ntwo\r\n"));
        QFile file(path);
        QVERIFY(file.open(QIODevice::ReadOnly));
        QCOMPARE(file.readAll(), QByteArray("one\r\ntwo\r\n"));
    }

    void conflictNavigation()
    {
        Fixture f;
        QVERIFY(f.open());
        auto &s = f.session;
        const int first = s.currentBlock();
        s.nextConflict();
        const int middle = s.currentBlock();
        QVERIFY(s.resolveCurrent(Merge::Resolution::Left));
        const auto revision = s.dirtyRevision();
        f.run("mergeLastConflict");
        const int last = s.currentBlock();
        QVERIFY(first < middle && middle < last);
        s.previousConflict();
        QCOMPARE(s.currentBlock(), first);
        f.run("mergeIncludeResolved");
        s.nextConflict();
        QCOMPARE(s.currentBlock(), middle);
        f.run("mergeFirstConflict");
        QCOMPARE(s.currentBlock(), first);
        setInt(3);
        f.run("mergeGoToConflict");
        QCOMPARE(s.currentBlock(), last);
        QVERIFY(!s.goToConflict(0) && !s.goToConflict(4));
        auto *list = f.view->findChild<QListWidget *>("mergeConflictList");
        f.run("mergeUnresolvedOnly");
        QCOMPARE(list->count(), 2);
        QVERIFY(list->item(1)->text().startsWith("3."));
        QSignalSpy locations(&s, &TextMergeSession::currentBlockChanged);
        const QPoint point = list->visualItemRect(list->currentItem()).center();
        QTest::mouseClick(list->viewport(), Qt::LeftButton, Qt::NoModifier, point);
        QTest::mouseDClick(list->viewport(), Qt::LeftButton, Qt::NoModifier, point);
        QVERIFY(!locations.isEmpty());
        QCOMPARE(s.dirtyRevision(), revision);
        f.run("mergeCopySummary");
        const auto summary = QApplication::clipboard()->text();
        QVERIFY(summary.contains("2\t3\t3\tResolved\tNo"));
        QVERIFY(summary.contains("3\t5\t5\tUnresolved\tNo"));
        f.run("mergeFirstConflict");
        f.run("mergeAutoAdvance");
        QVERIFY(s.resolveCurrent(Merge::Resolution::Right));
        QCOMPARE(s.currentBlock(), last);
        QCOMPARE(list->count(), 1);
        QVERIFY(!QFile::exists(f.output));
        s.undo();
        QCOMPARE(list->count(), 2);
    }

    void mergeDisplayAndEditing()
    {
        Fixture f;
        QVERIFY(f.open());
        auto *output = f.view->findChild<QPlainTextEdit *>("mergeOutputPane");
        const QString original = f.session.outputText();
        f.run("mergeShowWhitespace");
        f.run("mergeWrap");
        setInt(5);
        f.run("mergeTabWidth");
        for (auto *pane : f.view->findChildren<QPlainTextEdit *>()) {
            QVERIFY(pane->document()->defaultTextOption().flags().testFlag(QTextOption::ShowTabsAndSpaces));
            QCOMPARE(pane->lineWrapMode(), QPlainTextEdit::WidgetWidth);
            QCOMPARE(pane->tabStopDistance(), qreal(5 * pane->fontMetrics().horizontalAdvance(QLatin1Char(' '))));
        }
        output->setFocus();
        setInt(5);
        f.run("mergeGoToLine");
        QCOMPARE(output->textCursor().blockNumber(), 4);
        QVERIFY(!f.session.isDirty());
        f.run("textUpper");
        QCOMPARE(f.session.outputText(), original.toUpper());
        QCOMPARE(f.session.unresolvedCount(), 3);
        f.session.undo();
        QCOMPARE(f.session.outputText(), original);
        QVERIFY(!f.session.canUndo());
        QVERIFY(!QFile::exists(f.output));
    }

    void searchSelectionAndWholeWords()
    {
        Fixture f;
        QVERIFY(f.open());
        auto *output = f.view->findChild<QPlainTextEdit *>("mergeOutputPane");
        QVERIFY(f.session.setOutputText("tie tie_ tie\n"));
        output->setFocus();
        auto cursor = output->textCursor();
        cursor.setPosition(0);
        cursor.setPosition(3, QTextCursor::KeepAnchor);
        output->setTextCursor(cursor);
        const auto revision = f.session.dirtyRevision();
        QTimer::singleShot(0, [] {
            auto *dialog = qobject_cast<QDialog *>(QApplication::activeModalWidget());
            if (!dialog || dialog->findChild<QLineEdit *>("findTextInput")->text() != "tie") qFatal("Selection missing");
            dialog->findChild<QCheckBox *>("findWholeWords")->setChecked(true);
            dialog->accept();
        });
        f.session.findText();
        QCOMPARE(output->textCursor().selectionStart(), 9);
        f.session.findPrevious();
        QCOMPARE(output->textCursor().selectionStart(), 0);
        QCOMPARE(f.session.dirtyRevision(), revision);
    }
};

QTEST_MAIN(EditorToolsTests)
#include "tst_editortools.moc"
