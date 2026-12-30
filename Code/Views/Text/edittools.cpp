#include "edittools.h"
#include "textdocument.h"
#include <QMessageBox>
#include <QAction>
#include <QCheckBox>
#include <QCollator>
#include <QDialog>
#include <QDialogButtonBox>
#include <QFormLayout>
#include <QLabel>
#include <QLineEdit>
#include <QMenu>
#include <QPlainTextEdit>
#include <QPointer>
#include <QPushButton>
#include <QTextBlock>
#include <QTextCursor>
#include <algorithm>

namespace LqCompare {
// 按完整的 Unicode 码点判定单词边界，连接符和组合标记同样属于标识符。
static bool isWordAt(const QString &line, int position)
{
    if (position < 0 || position >= line.size()) return false;
    const QChar c = line.at(position);
    uint scalar = c.unicode();
    if (c.isHighSurrogate() && position + 1 < line.size()
        && line.at(position + 1).isLowSurrogate()) {
        scalar = QChar::surrogateToUcs4(c, line.at(position + 1));
    } else if (c.isLowSurrogate() && position > 0
               && line.at(position - 1).isHighSurrogate()) {
        scalar = QChar::surrogateToUcs4(line.at(position - 1), c);
    }
    return QChar::isLetterOrNumber(scalar) || QChar::isMark(scalar)
        || QChar::category(scalar) == QChar::Punctuation_Connector;
}

static bool scalarBoundary(const QString &line, int position)
{
    return position <= 0 || position >= line.size()
        || !(line.at(position - 1).isHighSurrogate() && line.at(position).isLowSurrogate());
}

bool wholeWordAt(const QString &line, int start, int length)
{
    const int end = start + length;
    return scalarBoundary(line, start) && scalarBoundary(line, end)
        && !isWordAt(line, start - 1) && !isWordAt(line, end);
}

namespace {
QString rawText(QPlainTextEdit *editor)
{
    return editor->document()->toRawText().replace(QChar::ParagraphSeparator, QLatin1Char('\n'));
}

void replaceRange(QPlainTextEdit *editor, int start, int end, const QString &value, bool select)
{
    QTextCursor cursor(editor->document());
    cursor.setPosition(start);
    cursor.setPosition(end, QTextCursor::KeepAnchor);
    cursor.beginEditBlock();
    if (value.isEmpty()) cursor.removeSelectedText();
    else cursor.insertText(value);
    cursor.endEditBlock();
    // 合并视图拒绝本次编辑时会同步恢复文档，此时保留恢复后的光标。
    if (select && cursor.position() == start + value.size())
        cursor.setPosition(start, QTextCursor::KeepAnchor);
    editor->setTextCursor(cursor);
    editor->setFocus();
}

QString capitalizeWords(const QString &text)
{
    QString result;
    result.reserve(text.size());
    bool first = true;
    for (uint scalar : text.toUcs4()) {
        const bool letter = QChar::isLetter(scalar);
        if (first && letter) scalar = QChar::toTitleCase(scalar);
        if (QChar::requiresSurrogates(scalar)) {
            result.append(QChar(QChar::highSurrogate(scalar)));
            result.append(QChar(QChar::lowSurrogate(scalar)));
        } else result.append(QChar(ushort(scalar)));
        if (!QChar::isMark(scalar)) first = !letter && !QChar::isNumber(scalar);
    }
    return result;
}

void replaceLiteral(QPlainTextEdit *editor)
{
    const QPointer<QPlainTextEdit> target(editor);
    const auto original = editor->textCursor();
    const int revision = editor->document()->revision();
    QPointer<QDialog> dialog(new QDialog(editor));
    dialog->setWindowTitle(QObject::tr("Replace text"));
    dialog->setObjectName(QStringLiteral("replaceTextDialog"));
    auto *layout = new QFormLayout(dialog);
    auto *needle = new QLineEdit(dialog);
    needle->setObjectName(QStringLiteral("replaceFindInput"));
    if (original.hasSelection() && !original.selectedText().contains(QChar::ParagraphSeparator))
        needle->setText(original.selectedText());
    layout->addRow(QObject::tr("Find literal"), needle);
    auto *replacement = new QLineEdit(dialog);
    replacement->setObjectName(QStringLiteral("replaceWithInput"));
    layout->addRow(QObject::tr("Replace with"), replacement);
    auto *matchCase = new QCheckBox(QObject::tr("Match case"), dialog);
    auto *whole = new QCheckBox(QObject::tr("Whole words"), dialog);
    auto *selected = new QCheckBox(QObject::tr("Selection only"), dialog);
    selected->setEnabled(original.hasSelection());
    selected->setChecked(original.hasSelection());
    layout->addRow(matchCase);
    layout->addRow(whole);
    layout->addRow(selected);
    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Cancel, dialog);
    auto *once = buttons->addButton(QObject::tr("Replace next"), QDialogButtonBox::AcceptRole);
    auto *all = buttons->addButton(QObject::tr("Replace all"), QDialogButtonBox::AcceptRole);
    once->setObjectName(QStringLiteral("replaceNext"));
    all->setObjectName(QStringLiteral("replaceAll"));
    layout->addRow(buttons);
    const auto validate = [=] {
        const bool valid = !needle->text().isEmpty();
        once->setEnabled(valid);
        all->setEnabled(valid);
    };
    validate();
    QObject::connect(needle, &QLineEdit::textChanged, dialog, validate);
    QObject::connect(once, &QPushButton::clicked, dialog, &QDialog::accept);
    QObject::connect(all, &QPushButton::clicked, dialog, [dialog] { dialog->done(2); });
    QObject::connect(buttons, &QDialogButtonBox::rejected, dialog, &QDialog::reject);
    needle->selectAll();
    needle->setFocus();
    const int result = dialog->exec();
    if (!dialog) return;
    const QString term = needle->text();
    const QString value = replacement->text();
    const auto sensitivity = matchCase->isChecked() ? Qt::CaseSensitive : Qt::CaseInsensitive;
    const bool words = whole->isChecked();
    const bool limited = selected->isChecked();
    delete dialog.data();
    if (!result || term.isEmpty() || !target || editor->isReadOnly()) return;
    if (revision != editor->document()->revision()) {
        QMessageBox::warning(editor, QObject::tr("Replace text"), QObject::tr("The text changed. Start the replacement again."));
        return;
    }
    const QString text = rawText(editor);
    const int start = limited ? original.selectionStart() : 0;
    const int end = limited ? original.selectionEnd() : text.size();
    const auto find = [&](int from) {
        int at = text.indexOf(term, from, sensitivity);
        while (at >= 0 && at + term.size() <= end) {
            if (!words || wholeWordAt(text, at, term.size())) return at;
            at = text.indexOf(term, at + 1, sensitivity);
        }
        return -1;
    };
    const bool replaceAll = result == 2;
    int at = find(replaceAll ? start : original.selectionStart());
    if (at < 0 && !replaceAll && !limited) at = find(0);
    if (at < 0) {
        QMessageBox::information(editor, QObject::tr("Replace text"), QObject::tr("No matches found."));
        return;
    }
    const int first = at;
    int tail = first;
    int count = 0;
    QString changed;
    while (at >= 0) {
        // 限制展开量，避免短模式替换为超长文本时耗尽 32 位进程的地址空间。
        if (qint64(changed.size()) + at - tail + value.size() > Text::Document::MaximumFileBytes) {
            QMessageBox::warning(editor, QObject::tr("Replace text"), QObject::tr("The replacement exceeds the editor limit."));
            return;
        }
        changed += text.midRef(tail, at - tail);
        changed += value;
        tail = at + term.size();
        ++count;
        if (!replaceAll) break;
        at = find(tail);
    }
    if (qint64(text.size()) - (tail - first) + changed.size() > Text::Document::MaximumFileBytes) {
        QMessageBox::warning(editor, QObject::tr("Replace text"), QObject::tr("The replacement exceeds the editor limit."));
        return;
    }
    if (text.midRef(first, tail - first) != changed)
        replaceRange(editor, first, tail, changed, false);
    if (replaceAll && target)
        QMessageBox::information(editor, QObject::tr("Replace text"), QObject::tr("%1 matches processed.").arg(count));
}
}

void addEditorTools(QMenu *menu, QPlainTextEdit *editor)
{
    auto *scope = menu->addAction(QString());
    scope->setEnabled(false);
    QObject::connect(menu, &QMenu::aboutToShow, editor, [=] {
        scope->setText(editor->textCursor().hasSelection() ? QObject::tr("Transform selection")
                                                            : QObject::tr("Transform entire buffer"));
    });
    const auto action = [=](const QString &name, const QString &label, auto transform) {
        auto *command = menu->addAction(label);
        command->setObjectName(name);
        QObject::connect(command, &QAction::triggered, editor, [=] {
            if (editor->isReadOnly()) return;
            const auto cursor = editor->textCursor();
            const QString text = rawText(editor);
            const int start = cursor.hasSelection() ? cursor.selectionStart() : 0;
            const int end = cursor.hasSelection() ? cursor.selectionEnd() : text.size();
            const QString original = text.mid(start, end - start);
            if (original.isEmpty()) return;
            const QString changed = transform(original);
            if (changed == original) return;
            if (qint64(text.size()) - original.size() + changed.size() > Text::Document::MaximumFileBytes) {
                QMessageBox::warning(editor, QObject::tr("Edit tools"), QObject::tr("The change exceeds the editor limit."));
                return;
            }
            replaceRange(editor, start, end, changed, cursor.hasSelection());
        });
    };
    action(QStringLiteral("textUpper"), QObject::tr("Uppercase"), [](const QString &s) { return s.toUpper(); });
    action(QStringLiteral("textLower"), QObject::tr("Lowercase"), [](const QString &s) { return s.toLower(); });
    action(QStringLiteral("textCapitalize"), QObject::tr("Capitalize words"), capitalizeWords);
    menu->addSeparator();
    const auto linesAction = [&](const QString &name, const QString &label, auto transform) {
        action(name, label, [transform](QString text) {
            // 结尾换行属于前一行，不能在排序时产生虚假的空行。
            const bool terminated = text.endsWith(QLatin1Char('\n'));
            if (terminated) text.chop(1);
            QStringList lines = text.split(QLatin1Char('\n'));
            transform(lines);
            QString result = lines.join(QLatin1Char('\n'));
            if (terminated && !lines.isEmpty()) result += QLatin1Char('\n');
            return result;
        });
    };
    linesAction(QStringLiteral("trimStart"), QObject::tr("Trim leading spaces and tabs"), [](QStringList &lines) {
        for (QString &line : lines) {
            int start = 0;
            while (start < line.size() && (line[start] == QLatin1Char(' ') || line[start] == QLatin1Char('\t'))) ++start;
            line.remove(0, start);
        }
    });
    linesAction(QStringLiteral("trimEnd"), QObject::tr("Trim trailing spaces and tabs"), [](QStringList &lines) {
        for (QString &line : lines)
            while (line.endsWith(QLatin1Char(' ')) || line.endsWith(QLatin1Char('\t'))) line.chop(1);
    });
    linesAction(QStringLiteral("indentLines"), QObject::tr("Indent by four spaces"), [](QStringList &lines) {
        for (QString &line : lines) line.prepend(QStringLiteral("    "));
    });
    linesAction(QStringLiteral("outdentLines"), QObject::tr("Remove one indent"), [](QStringList &lines) {
        for (QString &line : lines) {
            if (line.startsWith(QLatin1Char('\t'))) line.remove(0, 1);
            else {
                int spaces = 0;
                while (spaces < 4 && spaces < line.size() && line[spaces] == QLatin1Char(' ')) ++spaces;
                line.remove(0, spaces);
            }
        }
    });
    linesAction(QStringLiteral("tabsToSpaces"), QObject::tr("Expand tabs to four-column stops"), [](QStringList &lines) {
        for (QString &line : lines) {
            if (!line.contains(QLatin1Char('\t'))) continue;
            QString expanded;
            int column = 0;
            for (const QChar c : line) {
                if (c == QLatin1Char('\t')) {
                    const int spaces = 4 - column % 4;
                    expanded += QString(spaces, QLatin1Char(' '));
                    column += spaces;
                } else {
                    expanded += c;
                    if (!c.isLowSurrogate()) ++column;
                }
            }
            line = expanded;
        }
    });
    linesAction(QStringLiteral("spacesToTabs"), QObject::tr("Convert leading groups of four spaces to tabs"), [](QStringList &lines) {
        for (QString &line : lines) {
            int spaces = 0;
            while (spaces < line.size() && line[spaces] == QLatin1Char(' ')) ++spaces;
            line.replace(0, spaces - spaces % 4, QString(spaces / 4, QLatin1Char('\t')));
        }
    });
    menu->addSeparator();
    linesAction(QStringLiteral("uniqueLines"), QObject::tr("Remove duplicate lines"), [](QStringList &lines) { lines.removeDuplicates(); });
    linesAction(QStringLiteral("removeBlank"), QObject::tr("Remove blank lines"), [](QStringList &lines) {
        lines.erase(std::remove_if(lines.begin(), lines.end(), [](const QString &s) {
            return std::all_of(s.cbegin(), s.cend(), [](QChar c) { return c == QLatin1Char(' ') || c == QLatin1Char('\t'); });
        }), lines.end());
    });
    linesAction(QStringLiteral("reverseLines"), QObject::tr("Reverse line order"), [](QStringList &lines) { std::reverse(lines.begin(), lines.end()); });
    linesAction(QStringLiteral("joinLines"), QObject::tr("Join lines with spaces"), [](QStringList &lines) {
        lines = QStringList{lines.join(QLatin1Char(' '))};
    });
    auto *ignoreCase = menu->addAction(QObject::tr("Ignore case when sorting"));
    ignoreCase->setObjectName(QStringLiteral("sortIgnoreCase"));
    ignoreCase->setCheckable(true);
    linesAction(QStringLiteral("sortLines"), QObject::tr("Sort lines alphabetically"), [=](QStringList &lines) {
        const auto mode = ignoreCase->isChecked() ? Qt::CaseInsensitive : Qt::CaseSensitive;
        std::stable_sort(lines.begin(), lines.end(), [=](const QString &a, const QString &b) { return a.compare(b, mode) < 0; });
    });
    linesAction(QStringLiteral("sortNatural"), QObject::tr("Sort lines naturally"), [=](QStringList &lines) {
        QCollator collator{QLocale(QLocale::English)};
        collator.setNumericMode(true);
        collator.setCaseSensitivity(ignoreCase->isChecked() ? Qt::CaseInsensitive : Qt::CaseSensitive);
        std::stable_sort(lines.begin(), lines.end(), collator);
    });
    menu->addSeparator();
    auto *replace = menu->addAction(QObject::tr("Replace…"));
    replace->setObjectName(QStringLiteral("editorReplace"));
    QObject::connect(replace, &QAction::triggered, editor, [editor] {
        if (!editor->isReadOnly()) replaceLiteral(editor);
    });
}
}
