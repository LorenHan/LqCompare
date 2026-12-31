#include "folderpreview.h"
#include "relocations.h"
#include "intraline.h"
#include "textdiff.h"
#include "textdocument.h"

#include <QFile>
#include <QHeaderView>
#include <QLabel>
#include <QTableWidget>
#include <QThread>
#include <QTimer>
#include <QVBoxLayout>
#include <memory>

namespace LqCompare {
namespace {

constexpr int MaxBytes = 512 * 1024;
constexpr int MaxLines = 20000;
constexpr int MaxRows = 40;

struct Row {
    QString leftNumber, left, rightNumber, right, leftLine, rightLine;
};

struct Preview {
    QString summary;
    QVector<Row> rows;
    bool bytes = false;
};

QString ending(Text::Eol eol)
{
    switch (eol) {
    case Text::Eol::LF: return "LF";
    case Text::Eol::CR: return "CR";
    case Text::Eol::CRLF: return "CRLF";
    case Text::Eol::None: return "No line ending";
    }
    return {};
}

QString fragment(const QString &line, int start, int length)
{
    if (length == 0) return QString("Col %1  [gap]").arg(start + 1);
    const auto range = line.midRef(start, length);
    if (range.trimmed().isEmpty() && !range.contains('\t'))
        return QString("Col %1  [%2 spaces]").arg(start + 1).arg(length);
    QString part = line.mid(start, qMin(length, 100));
    if (length > 100) {
        if (part.at(part.size() - 1).isHighSurrogate()) part.chop(1);
        part += "...";
    }
    part.replace('\t', "[tab]");
    return QString("Col %1  %2").arg(start + 1).arg(part);
}

Preview textPreview(const Text::Document &left, const Text::Document &right)
{
    Preview result;
    Text::CompareOptions options;
    options.ignoreEol = false;
    const auto comparison = Text::compare(left.lines(), right.lines(), options);
    int modified = 0, inserted = 0, deleted = 0;
    bool clipped = false;
    for (const auto &row : comparison.rows) {
        if (row.change == Text::Change::Insert) { ++inserted; continue; }
        if (row.change == Text::Change::Delete) { ++deleted; continue; }
        if (row.change != Text::Change::Replace) continue;
        ++modified;
        if (modified > MaxRows) { clipped = true; continue; }
        const auto &a = left.lines().at(row.leftLine);
        const auto &b = right.lines().at(row.rightLine);
        const auto changes = Text::inlineChanges(a.text, b.text);
        QStringList before, after;
        for (const auto &change : changes.changes) {
            if (before.size() == 6) { clipped = true; break; }
            if (change.leftLength > 100 || change.rightLength > 100) clipped = true;
            before << fragment(a.text, change.leftStart, change.leftLength);
            after << fragment(b.text, change.rightStart, change.rightLength);
        }
        if (a.eol != b.eol) {
            before << ending(a.eol);
            after << ending(b.eol);
        }
        clipped |= changes.limited;
        result.rows.append({QString::number(row.leftLine + 1), before.join("   |   "),
                            QString::number(row.rightLine + 1), after.join("   |   "),
                            a.text.left(2000).toHtmlEscaped(), b.text.left(2000).toHtmlEscaped()});
    }
    result.summary = QString("%1 modified lines    |    %2 added    |    %3 removed")
                         .arg(modified).arg(inserted).arg(deleted);
    if (left.hasBom() != right.hasBom()) result.summary += "    |    BOM differs";
    if (left.codecName() != right.codecName()) result.summary += "    |    Encoding differs";
    if (comparison.alignmentLimited || comparison.similarityPairingLimited)
        result.summary += "    |    Alignment limited";
    if (clipped) result.summary += "    |    Preview shortened";
    return result;
}

Preview bytePreview(const QByteArray &left, const QByteArray &right, qint64 start, int position)
{
    Preview result;
    result.bytes = true;
    const auto context = [position](const QByteArray &data) {
        const QString before = data.left(position).toHex(' ').toUpper();
        if (position >= data.size()) return before + "  [EOF]";
        const QString value = data.mid(position, 1).toHex().toUpper();
        const QString after = data.mid(position + 1, 8).toHex(' ').toUpper();
        return before + "  [" + value + "]  " + after;
    };
    const auto offset = QString::number(start + position);
    result.summary = QString("First different byte at offset %1    |    Hexadecimal context").arg(offset);
    result.rows.append({offset, context(left), offset, context(right), {}, {}});
    return result;
}

Preview readPreview(const Folder::Entry &entry, const QString &leftRoot, const QString &rightRoot)
{
    const auto &a = entry.left.info;
    const auto &b = entry.right.info;
    const auto current = [&] {
        return Folder::sourceStillCurrent(a, leftRoot) && Folder::sourceStillCurrent(b, rightRoot);
    };
    const Preview stale{"File changed or unavailable. Run the comparison again.", {}};
    if (!current()) return stale;
    const bool large = qMax(a.size, b.size) > MaxBytes;
    if (large && entry.contentEvidence == Folder::ContentEvidence::ByteIdentical)
        return {"The scan verified identical file contents.", {}};
    if (large && entry.firstDifference < 0)
        return {"Large files. Recheck full contents to locate the first changed byte.", {}};
    // 大文件仅读取已确认偏移前后的上下文，避免列表导航触发全文件重读。
    const qint64 start = large ? qMax<qint64>(0, entry.firstDifference - 6) : 0;
    const auto read = [start, large](const Files::FileInfo &info, QByteArray &data) {
        QFile file(info.path);
        if (!file.open(QIODevice::ReadOnly) || !file.seek(start)) return false;
        const auto count = qMin<qint64>(qint64(info.size) - start, large ? 16 : MaxBytes);
        data = file.read(count);
        return file.error() == QFileDevice::NoError && data.size() == count;
    };
    QByteArray left, right;
    if (!read(a, left) || !read(b, right) || !current()) return stale;
    int first = 0;
    while (first < qMin(left.size(), right.size()) && left.at(first) == right.at(first)) ++first;
    if (entry.firstDifference >= 0 && (start + first != entry.firstDifference || left == right)) return stale;
    if (left == right) return {"File contents are identical.", {}};
    Text::Document docA, docB;
    if (!large && Text::Document::decode(left, &docA) && docA.canEdit()
        && Text::Document::decode(right, &docB) && docB.canEdit()
        && docA.lines().size() <= MaxLines && docB.lines().size() <= MaxLines) {
        return textPreview(docA, docB);
    }
    const int skip = qMax(0, first - 6);
    return bytePreview(left.mid(skip, 16), right.mid(skip, 16), start + skip, first - skip);
}

}

FolderPreview::FolderPreview(QWidget *parent) : QWidget(parent)
{
    setObjectName("folderPreview");
    auto *layout = new QVBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);
    m_summary = new QLabel(this);
    m_summary->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    m_summary->setObjectName("folderPreviewSummary");
    m_summary->setTextFormat(Qt::PlainText);
    m_summary->setTextInteractionFlags(Qt::TextSelectableByMouse);
    layout->addWidget(m_summary);
    m_rows = new QTableWidget(0, 4, this);
    m_rows->setObjectName("folderPreviewRows");
    m_rows->setToolTip(tr("Double-click a row or press Enter to inspect this change in a new tab."));
    connect(m_rows, &QTableWidget::cellActivated, this, [this](int row, int) {
        if (row < 0 || row >= m_rows->rowCount()) return;
        const auto &a = m_entry.left.info;
        const auto &b = m_entry.right.info;
        if (!Folder::sourceStillCurrent(a, m_leftRoot) || !Folder::sourceStillCurrent(b, m_rightRoot)) {
            m_summary->setText(tr("File changed or unavailable. Run the comparison again."));
            m_rows->hide();
            return;
        }
        const qint64 position = m_rows->item(row, 0)->text().toLongLong();
        if (m_bytePreview)
            emit inspectDifference(a.path, b.path, 0, 0, position);
        else
            emit inspectDifference(a.path, b.path, int(position), m_rows->item(row, 2)->text().toInt(), -1);
    });
    m_rows->setMaximumHeight(170);
    m_rows->setMinimumHeight(90);
    m_rows->setSelectionBehavior(QAbstractItemView::SelectRows);
    m_rows->setEditTriggers(QAbstractItemView::NoEditTriggers);
    m_rows->setAlternatingRowColors(true);
    m_rows->setWordWrap(false);
    m_rows->verticalHeader()->hide();
    m_rows->verticalHeader()->setDefaultSectionSize(27);
    m_rows->horizontalHeader()->setSectionResizeMode(1, QHeaderView::Stretch);
    m_rows->horizontalHeader()->setSectionResizeMode(3, QHeaderView::Stretch);
    m_rows->setColumnWidth(0, 100);
    m_rows->setColumnWidth(2, 100);
    layout->addWidget(m_rows);
    m_timer = new QTimer(this);
    m_timer->setSingleShot(true);
    connect(m_timer, &QTimer::timeout, this, &FolderPreview::start);
}

FolderPreview::~FolderPreview()
{
    if (m_worker) m_worker->wait();
}

void FolderPreview::select(const Folder::Entry *entry, const QString &leftRoot, const QString &rightRoot)
{
    ++m_revision;
    m_timer->stop();
    m_pending = false;
    m_rows->setRowCount(0);
    m_rows->hide();
    if (!entry || entry->excludedByMask || entry->left.kind != Folder::Kind::File
        || entry->right.kind != Folder::Kind::File || entry->status == Folder::Status::Error) {
        m_summary->setText(tr("Select a file present in both folders to preview its changes."));
        return;
    }
    m_entry = *entry;
    m_leftRoot = leftRoot;
    m_rightRoot = rightRoot;
    m_pending = true;
    m_summary->setText(tr("Reading %1...").arg(entry->relativePath));
    m_timer->start(90);
}

void FolderPreview::start()
{
    if (m_worker || !m_pending) return;
    m_pending = false;
    const auto result = std::make_shared<Preview>();
    m_worker = QThread::create([entry = m_entry, a = m_leftRoot, b = m_rightRoot, result] {
        *result = readPreview(entry, a, b);
    });
    m_worker->setParent(this);
    connect(m_worker, &QThread::finished, this, [this, result, revision = m_revision] {
        m_worker->deleteLater();
        m_worker = nullptr;
        // 快速切换文件时仅显示最新选择，旧任务结束后再读最后一次请求。
        if (revision != m_revision) {
            if (!m_timer->isActive()) start();
            return;
        }
        m_bytePreview = result->bytes;
        auto text = m_entry.relativePath + "    |    " + result->summary;
        if (!result->rows.isEmpty()) text += tr("    |    Double-click a row to inspect");
        m_summary->setText(text);
        m_summary->setToolTip(text.toHtmlEscaped());
        m_rows->setHorizontalHeaderLabels(result->bytes
            ? QStringList{tr("Offset"), tr("Left bytes"), tr("Offset"), tr("Right bytes")}
            : QStringList{tr("Left line"), tr("Before"), tr("Right line"), tr("After")});
        m_rows->setRowCount(result->rows.size());
        for (int i = 0; i < result->rows.size(); ++i) {
            const auto &row = result->rows.at(i);
            m_rows->setItem(i, 0, new QTableWidgetItem(row.leftNumber));
            m_rows->setItem(i, 2, new QTableWidgetItem(row.rightNumber));
            auto *before = new QTableWidgetItem(row.left);
            auto *after = new QTableWidgetItem(row.right);
            before->setToolTip(row.leftLine);
            after->setToolTip(row.rightLine);
            before->setBackground(QColor("#ffe8e5"));
            after->setBackground(QColor("#def4e9"));
            before->setForeground(QColor("#842e23"));
            after->setForeground(QColor("#115842"));
            m_rows->setItem(i, 1, before);
            m_rows->setItem(i, 3, after);
        }
        m_rows->setVisible(!result->rows.isEmpty());
    });
    m_worker->start();
}

}
