#include "tablecompareview.h"
#include "tablecomparesession.h"
#include "../../Services/Text/intraline.h"

#include <QDialog>
#include <QDialogButtonBox>
#include <QGridLayout>
#include <QJsonArray>
#include <QJsonDocument>
#include <QLabel>
#include <QMimeData>
#include <QPushButton>
#include <QTextEdit>

#include <algorithm>

namespace LqCompare {
namespace {

class CellDetailTextEdit : public QTextEdit {
public:
    explicit CellDetailTextEdit(QWidget *parent) : QTextEdit(parent)
    {
        setReadOnly(true);
    }

    void setSource(const QString &text)
    {
        m_source = text;
        m_breaks.clear();
        // Qt 把 CRLF 显示为一个位置。复制和高亮需要相反方向的坐标转换。
        for (int i = 0; i + 1 < text.size(); ++i) {
            if (text.at(i) == QLatin1Char('\r') && text.at(i + 1) == QLatin1Char('\n')) {
                m_breaks.append({i, i - m_breaks.size()});
                ++i;
            }
        }
        setPlainText(text);
    }

    void highlight(const Text::InlineResult &result, int active, bool left)
    {
        QList<ExtraSelection> selections;
        const QColor color = left ? QColor(255, 159, 149) : QColor(122, 226, 166);
        for (int i = 0; i < result.changes.size(); ++i) {
            const auto &change = result.changes.at(i);
            const int start = left ? change.leftStart : change.rightStart;
            const int length = left ? change.leftLength : change.rightLength;
            ExtraSelection mark;
            mark.cursor = QTextCursor(document());
            mark.cursor.setPosition(displayPosition(start));
            if (i == active) {
                setTextCursor(mark.cursor);
                ensureCursorVisible();
            }
            if (!length) continue;
            mark.cursor.setPosition(displayPosition(start + length), QTextCursor::KeepAnchor);
            mark.format.setBackground(i == active ? color : color.lighter(120));
            mark.format.setForeground(QColor(28, 34, 43));
            mark.format.setFontUnderline(i == active);
            selections.append(mark);
        }
        setExtraSelections(selections);
    }

protected:
    QMimeData *createMimeDataFromSelection() const override
    {
        if (document()->characterCount() - 1 != m_source.size() - m_breaks.size())
            return QTextEdit::createMimeDataFromSelection();
        const auto cursor = textCursor();
        const auto sourceBoundary = [this](int offset) {
            const auto it = std::lower_bound(m_breaks.cbegin(), m_breaks.cend(), offset,
                [](const Break &item, int position) { return item.display < position; });
            return offset + int(it - m_breaks.cbegin());
        };
        const int begin = sourceBoundary(cursor.selectionStart());
        auto *mime = new QMimeData;
        // 直接复制源字符串，不让文档片段改写换行或不间断空格。
        mime->setText(m_source.mid(begin, sourceBoundary(cursor.selectionEnd()) - begin));
        return mime;
    }

private:
    struct Break { int source; int display; };
    int displayPosition(int offset) const
    {
        const auto it = std::lower_bound(m_breaks.cbegin(), m_breaks.cend(), offset,
            [](const Break &item, int position) { return item.source < position; });
        return offset - int(it - m_breaks.cbegin());
    }
    QString m_source;
    QVector<Break> m_breaks;
};

QString statusLabel(Table::CellStatus status, bool rawDifference)
{
    switch (status) {
    case Table::CellStatus::Equal:
        return rawDifference ? QObject::tr("Equivalent by rules") : QObject::tr("Equal");
    case Table::CellStatus::Different: return QObject::tr("Changed");
    case Table::CellStatus::LeftOnly: return QObject::tr("Left only");
    case Table::CellStatus::RightOnly: return QObject::tr("Right only");
    case Table::CellStatus::Ignored: return QObject::tr("Ignored");
    case Table::CellStatus::NotCompared: return QObject::tr("Not compared");
    }
    return {};
}

QString spanLabel(const QString &value, int start, int length)
{
    if (!length) return QObject::tr("Position %1  •  Empty span").arg(start + 1);
    // 将换行、制表符等不可见差异放到编辑器外显示，不修改可复制的原文。
    int shown = qMin(length, 64);
    if (shown < length && value.at(start + shown - 1).isHighSurrogate()) --shown;
    const auto json = QJsonDocument(QJsonArray{value.mid(start, shown)}).toJson(QJsonDocument::Compact);
    const auto preview = QString::fromUtf8(json.constData() + 1, json.size() - 2);
    return QObject::tr("Position %1  •  Length %2  •  %3").arg(start + 1).arg(length)
        .arg(shown == length ? preview : preview + QStringLiteral("…"));
}

} // namespace

void TableCompareView::showCell(bool left, const QModelIndex &index)
{
    const int origin = left ? 0 : 1;
    auto *model = m_models[origin];
    if (!index.isValid() || model->resultRow(index.row()) < 0) return;
    QDialog dialog(this);
    dialog.setObjectName("tableCellDetails");
    dialog.setWindowTitle(tr("Cell details — read only"));
    auto *layout = new QVBoxLayout(&dialog);
    auto *bar = new QHBoxLayout;
    layout->addLayout(bar);
    const auto command = [&](const char *name, const QString &title, int key) {
        auto *button = new QPushButton(title, &dialog);
        button->setObjectName(QString::fromLatin1(name));
        button->setAutoDefault(false);
        const QKeySequence shortcut(Qt::ALT | key);
        button->setShortcut(shortcut);
        button->setToolTip(shortcut.toString(QKeySequence::NativeText));
        bar->addWidget(button);
        return button;
    };
    auto *previousCell = command("previousChangedCell", tr("Previous changed cell"), Qt::Key_Up);
    auto *nextCell = command("nextChangedCell", tr("Next changed cell"), Qt::Key_Down);
    bar->addStretch();
    auto *previousEdit = command("previousCellEdit", tr("Previous edit"), Qt::Key_Left);
    auto *nextEdit = command("nextCellEdit", tr("Next edit"), Qt::Key_Right);
    auto *summary = new QLabel(&dialog);
    summary->setObjectName("tableCellSummary");
    layout->addWidget(summary);

    auto *grid = new QGridLayout;
    layout->addLayout(grid, 1);
    CellDetailTextEdit *editors[2];
    QLabel *labels[2], *spans[2];
    // 先建当前侧，保持打开时的焦点和复制对象，布局始终左源在左。
    for (int side : {origin, 1 - origin}) {
        auto *label = labels[side] = new QLabel(&dialog);
        label->setObjectName(side ? "rightCellInfo" : "leftCellInfo");
        label->setTextFormat(Qt::PlainText);
        label->setWordWrap(true);
        auto *editor = editors[side] = new CellDetailTextEdit(&dialog);
        editor->setObjectName(side ? "rightCellValue" : "leftCellValue");
        editor->setAccessibleName(side ? tr("Right original value") : tr("Left original value"));
        auto *span = spans[side] = new QLabel(&dialog);
        span->setObjectName(side ? "rightCellSpan" : "leftCellSpan");
        span->setTextFormat(Qt::PlainText);
        span->setWordWrap(true);
        span->setToolTip(tr("Positions start at 1. Positions and lengths use UTF-16 units in the original field."));
        grid->addWidget(label, 0, side);
        grid->addWidget(editor, 1, side);
        grid->addWidget(span, 2, side);
        grid->setColumnStretch(side, 1);
    }
    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Close, &dialog);
    connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    layout->addWidget(buttons);
    connect(model, &QAbstractItemModel::modelAboutToBeReset, &dialog, &QDialog::reject);

    QModelIndex previous, next;
    Text::InlineResult diff;
    QString values[2], status;
    int active = 0;
    const auto displayEdit = [&] {
        previousEdit->setEnabled(active > 0);
        nextEdit->setEnabled(active + 1 < diff.changes.size());
        QString heading = status;
        if (!diff.changes.isEmpty()) {
            heading += tr("  •  Raw edit %1 of %2").arg(active + 1).arg(diff.changes.size());
            if (diff.limited) heading += tr("  •  Approximate range");
        }
        summary->setText(heading);
        for (int side = 0; side < 2; ++side) {
            editors[side]->highlight(diff, active, side == 0);
            if (diff.changes.isEmpty()) {
                spans[side]->clear();
                continue;
            }
            const auto &change = diff.changes.at(active);
            spans[side]->setText(spanLabel(values[side], side ? change.rightStart : change.leftStart,
                                          side ? change.rightLength : change.leftLength));
        }
    };
    const auto displayCell = [&](const QModelIndex &cell) {
        const auto &result = m_session->comparison();
        const auto &mapping = result.columns.at(cell.column());
        const auto &row = result.rows.at(model->resultRow(cell.row()));
        for (int side = 0; side < 2; ++side) {
            const auto item = m_models[side]->index(cell.row(), cell.column());
            const QVariant raw = item.data(Qt::EditRole);
            const auto &source = side ? m_session->rightDocument() : m_session->leftDocument();
            const int column = side ? mapping.right : mapping.left;
            QString title = side ? tr("Right") : tr("Left");
            if (column >= 0) {
                const auto header = source.headers.value(column);
                int shown = qMin(header.size(), 96);
                if (shown < header.size() && header.at(shown - 1).isHighSurrogate()) --shown;
                title += QStringLiteral("  •  ") + header.left(shown);
                if (shown < header.size()) title += QStringLiteral("…");
            }
            if (raw.isValid() && raw.toString().isEmpty()) title += tr("  •  Empty field");
            labels[side]->setText(title + QStringLiteral("  •  ") + item.data(TableGridModel::CellMetadataRole).toString());
            values[side] = raw.toString();
            editors[side]->setSource(values[side]);
        }
        diff = Text::inlineChanges(values[0], values[1]);
        status = statusLabel(row.cells.at(cell.column()), !diff.changes.isEmpty());
        previous = changedCellTarget(origin, cell, -1, false);
        next = changedCellTarget(origin, cell, 1, false);
        previousCell->setEnabled(previous.isValid());
        nextCell->setEnabled(next.isValid());
        active = 0;
        displayEdit();
    };
    const auto navigate = [&](QModelIndex target) {
        moveToCell(target.row(), target.column());
        displayCell(target);
    };
    connect(previousCell, &QPushButton::clicked, &dialog, [&] { navigate(previous); });
    connect(nextCell, &QPushButton::clicked, &dialog, [&] { navigate(next); });
    connect(previousEdit, &QPushButton::clicked, &dialog, [&] { --active; displayEdit(); });
    connect(nextEdit, &QPushButton::clicked, &dialog, [&] { ++active; displayEdit(); });
    displayCell(index);
    editors[origin]->setFocus();
    dialog.resize(960, 440);
    dialog.exec();
}

} // namespace LqCompare
