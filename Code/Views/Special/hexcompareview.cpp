#include "hexcompareview.h"
#include "hexcomparesession.h"
#include "hexreview.h"
#include <QAbstractScrollArea>
#include <QAbstractTableModel>
#include <QApplication>
#include <QClipboard>
#include <QComboBox>
#include <QCheckBox>
#include <QSpinBox>
#include <QFileDialog>
#include <QFontDatabase>
#include <QHBoxLayout>
#include <QKeyEvent>
#include <QLabel>
#include <QLineEdit>
#include <QMouseEvent>
#include <QPainter>
#include <QPushButton>
#include <QScrollBar>
#include <QScopedValueRollback>
#include <QShortcut>
#include <QSignalBlocker>
#include <QSplitter>
#include <QTableView>
#include <QVBoxLayout>

namespace LqCompare {
namespace {
// 对齐列表独立于原始地址窗格。预览按可见行读取，跳转和选择仍使用快照原始地址。
class HexAlignedModel : public QAbstractTableModel {
public:
    HexAlignedModel(HexCompareSession *session, QObject *parent)
        : QAbstractTableModel(parent), m_session(session) {}

    void reload(bool enabled)
    {
        beginResetModel();
        m_error.clear();
        m_changes = enabled && m_session && m_session->comparison().isLoaded()
            ? m_session->comparison().alignedChanges(&m_error) : Hex::AlignedChanges();
        filter();
        endResetModel();
    }

    void setModifiedOnly(bool on)
    {
        beginResetModel();
        m_modifiedOnly = on;
        filter();
        endResetModel();
    }

    QString summary() const
    {
        if (!m_error.isEmpty()) return m_error;
        if (!m_session || !m_session->comparison().isLoaded()) return tr("Open two binary files.");
        QString label = tr("Aligned bytes • %1 modified • %2 inserted • %3 deleted")
            .arg(m_changes.modified).arg(m_changes.inserted).arg(m_changes.deleted);
        if (m_changes.approximate) label += tr(" • Approximate pairing");
        if (truncated()) label += tr(" • First %1 of %2 ranges").arg(m_changes.ranges.size()).arg(m_changes.totalRanges);
        return label;
    }

    int rowCount(const QModelIndex &parent = {}) const override { return parent.isValid() ? 0 : m_indices.size(); }
    int columnCount(const QModelIndex &parent = {}) const override { return parent.isValid() ? 0 : 7; }
    QVariant headerData(int section, Qt::Orientation orientation, int role) const override
    {
        if (orientation != Qt::Horizontal || role != Qt::DisplayRole) return {};
        switch (section) {
        case 0: return tr("Change");
        case 1: return tr("Left offset");
        case 2: return tr("Left bytes");
        case 3: return tr("Before");
        case 4: return tr("Right offset");
        case 5: return tr("Right bytes");
        case 6: return tr("After");
        }
        return {};
    }

    const Hex::AlignedRange &range(int row) const { return m_changes.ranges.at(m_indices.at(row)); }
    QVariant data(const QModelIndex &index, int role) const override
    {
        if (!index.isValid() || role != Qt::DisplayRole || !m_session) return {};
        const auto &item = range(index.row());
        if (index.column() == 0) return kind(item);
        const bool left = index.column() <= 3;
        const auto offset = left ? item.leftOffset : item.rightOffset;
        const auto count = left ? item.leftLength : item.rightLength;
        if (index.column() == 1 || index.column() == 4)
            return QStringLiteral("0x") + QString::number(offset, 16).toUpper();
        if (index.column() == 2 || index.column() == 5) return count;
        if (!count) return QStringLiteral("—");
        const auto preview = m_session->comparison().read(left, offset, int(qMin<qint64>(count, 8)));
        if (preview.isEmpty()) return tr("Read error");
        return QString::fromLatin1(preview.toHex(' ').toUpper()) + (count > 8 ? QStringLiteral(" …") : QString());
    }

    bool canCopy() const { return !truncated() && !m_indices.isEmpty(); }
    QString csv() const
    {
        QString text = QStringLiteral("Change,LeftOffset,LeftLength,RightOffset,RightLength\r\n");
        for (int i : m_indices) {
            const auto &item = m_changes.ranges.at(i);
            text += QStringLiteral("%1,%2,%3,%4,%5\r\n").arg(kind(item))
                .arg(item.leftOffset).arg(item.leftLength).arg(item.rightOffset).arg(item.rightLength);
        }
        return text;
    }

private:
    static QString kind(const Hex::AlignedRange &item)
    {
        if (!item.leftLength) return QStringLiteral("Insert");
        if (!item.rightLength) return QStringLiteral("Delete");
        return QStringLiteral("Modify");
    }
    bool truncated() const { return m_changes.totalRanges > m_changes.ranges.size(); }
    void filter()
    {
        m_indices.clear();
        for (int i = 0; i < m_changes.ranges.size(); ++i) {
            const auto &item = m_changes.ranges.at(i);
            if (!m_modifiedOnly || (item.leftLength && item.rightLength)) m_indices.append(i);
        }
    }

    QPointer<HexCompareSession> m_session;
    Hex::AlignedChanges m_changes;
    QVector<int> m_indices;
    QString m_error;
    bool m_modifiedOnly = false;
};

void addAlignedReview(HexCompareSession *session, HexReview *review, QHBoxLayout *toolbar,
                      QVBoxLayout *layout, QWidget *parent)
{
    auto *show = new QCheckBox(HexCompareView::tr("Aligned edits"), parent);
    show->setObjectName("hexAlignedEdits");
    show->setToolTip(HexCompareView::tr("Find insertions and deletions by matching content. The panes keep absolute offsets."));
    toolbar->insertWidget(toolbar->count() - 1, show);
    auto *panel = new QWidget(parent);
    auto *box = new QVBoxLayout(panel);
    box->setContentsMargins(0, 0, 0, 0);
    auto *bar = new QHBoxLayout;
    auto *summary = new QLabel(panel);
    summary->setObjectName("hexAlignedSummary");
    summary->setTextFormat(Qt::PlainText);
    summary->setWordWrap(true);
    auto *only = new QCheckBox(HexCompareView::tr("Modified only"), panel);
    only->setObjectName("hexModifiedOnly");
    auto *copy = new QPushButton(HexCompareView::tr("Copy aligned CSV"), panel);
    copy->setObjectName("hexCopyAligned");
    bar->addWidget(summary, 1);
    bar->addWidget(only);
    bar->addWidget(copy);
    box->addLayout(bar);
    auto *table = new QTableView(panel);
    auto *model = new HexAlignedModel(session, table);
    table->setObjectName("hexAlignedRanges");
    table->setToolTip(HexCompareView::tr("Double-click a side to select its original bytes. A zero length marks a gap."));
    table->setModel(model);
    table->verticalHeader()->hide();
    table->horizontalHeader()->setSectionResizeMode(QHeaderView::Stretch);
    table->setMaximumHeight(165);
    table->setSelectionBehavior(QAbstractItemView::SelectRows);
    table->setSelectionMode(QAbstractItemView::SingleSelection);
    table->setEditTriggers(QAbstractItemView::NoEditTriggers);
    table->setAlternatingRowColors(true);
    table->setWordWrap(false);
    box->addWidget(table);
    layout->addWidget(panel);

    QObject::connect(model, &QAbstractItemModel::modelReset, panel, [model, summary, copy, table] {
        summary->setText(model->summary());
        copy->setEnabled(model->canCopy());
        table->setVisible(model->rowCount() > 0);
    });
    QObject::connect(copy, &QPushButton::clicked, model, [model] {
        if (model->canCopy()) QApplication::clipboard()->setText(model->csv());
    });
    QObject::connect(table, &QTableView::activated, session, [session, review, model](const QModelIndex &index) {
        if (!index.isValid() || session->state() != CompareSession::State::Open) return;
        const auto item = model->range(index.row());
        const bool preferLeft = index.column() == 0 ? session->searchLeftSide() : index.column() <= 3;
        const bool left = item.leftLength && (!item.rightLength || preferLeft);
        review->selectAligned(left, item);
    });
    const auto update = [panel, model, show] {
        panel->setVisible(show->isChecked());
        model->reload(show->isChecked());
    };
    show->setChecked(session->sessionSettings()->value("hex.alignedEdits", false).toBool());
    only->setChecked(session->sessionSettings()->value("hex.modifiedOnly", false).toBool());
    model->setModifiedOnly(only->isChecked());
    update();
    QObject::connect(show, &QCheckBox::toggled, session, [session, update](bool enabled) {
        session->sessionSettings()->setValue("hex.alignedEdits", enabled);
        update();
    });
    QObject::connect(only, &QCheckBox::toggled, session, [session, model](bool enabled) {
        session->sessionSettings()->setValue("hex.modifiedOnly", enabled);
        model->setModifiedOnly(enabled);
    });
    QObject::connect(session, &HexCompareSession::comparisonChanged, panel, update);
    QObject::connect(session, &CompareSession::stateChanged, model, [model](CompareSession::State state) {
        if (state == CompareSession::State::Closed) model->reload(false);
    });
}
}

// 只读取可见行。滚动条按行计数，512 MiB 的比较上限确保行号在 int 范围内。
class HexPane : public QAbstractScrollArea {
public:
    HexPane(HexCompareSession *session, HexReview *review, bool left, QWidget *parent)
        : QAbstractScrollArea(parent), m_session(session), m_review(review), m_left(left)
    {
        setFocusPolicy(Qt::StrongFocus);
        setObjectName(left ? QStringLiteral("hexLeftPane") : QStringLiteral("hexRightPane"));
        connect(verticalScrollBar(), &QScrollBar::valueChanged, viewport(), QOverload<>::of(&QWidget::update));
        connect(horizontalScrollBar(), &QScrollBar::valueChanged, viewport(), QOverload<>::of(&QWidget::update));
        connect(session, &HexCompareSession::comparisonChanged, this, [this] { reset(); });
        connect(session, &HexCompareSession::bytesPerRowChanged, this, [this] { reset(); reveal(); });
        connect(session, &HexCompareSession::currentOffsetChanged, this, [this] { reveal(); });
        connect(session, &HexCompareSession::searchChanged, viewport(), QOverload<>::of(&QWidget::update));
        configure(false);
    }
    void configure(bool revealCursor = true)
    {
        QFont font = QFontDatabase::systemFont(QFontDatabase::FixedFont);
        if (font.pointSize() > 0) font.setPointSize(qMax(6, font.pointSize() + m_review->fontDelta));
        else font.setPixelSize(qMax(8, font.pixelSize() + m_review->fontDelta));
        setFont(font);
        reset();
        if (revealCursor) reveal();
    }
    void reset()
    {
        if (!m_session) return;
        const qint64 rows = (m_session->comparison().extent() + widthBytes() - 1) / widthBytes();
        const int visible = qMax(1, viewport()->height() / rowHeight());
        verticalScrollBar()->setPageStep(visible);
        verticalScrollBar()->setRange(0, int(qMax<qint64>(0, rows - visible)));
        horizontalScrollBar()->setPageStep(viewport()->width());
        horizontalScrollBar()->setRange(0, qMax(0, (eofColumn() + 4) * charWidth() - viewport()->width()));
        viewport()->update();
    }
protected:
    void resizeEvent(QResizeEvent *event) override { QAbstractScrollArea::resizeEvent(event); reset(); reveal(); }
    void paintEvent(QPaintEvent *) override
    {
        QPainter painter(viewport());
        painter.fillRect(viewport()->rect(), palette().base());
        painter.setPen(palette().text().color());
        if (!m_session) return;
        const auto &comparison = m_session->comparison();
        if (!comparison.isLoaded()) {
            painter.setPen(palette().text().color());
            painter.drawText(viewport()->rect().adjusted(12, 12, -12, -12), Qt::AlignTop | Qt::TextWordWrap,
                tr("Choose a left and right binary file, then Compare. Files are opened read-only."));
            return;
        }
        if (comparison.extent() == 0) {
            painter.drawText(12, rowHeight(), tr("Empty file (0 bytes)"));
            return;
        }
        const int count = qMin(8192, (viewport()->height() / rowHeight() + 2) * widthBytes());
        const qint64 start = qint64(verticalScrollBar()->value()) * widthBytes();
        QString error;
        const QByteArray bytes = start < comparison.size(m_left)
            ? comparison.read(m_left, start, count, &error) : QByteArray();
        if (!error.isEmpty()) {
            painter.setPen(Qt::red);
            painter.drawText(viewport()->rect(), Qt::TextWordWrap, error);
            return;
        }
        const int cw = charWidth(), rh = rowHeight();
        const int xShift = horizontalScrollBar()->value();
        const int asciiStart = asciiColumn() * cw;
        for (int row = 0; row * widthBytes() < count; ++row) {
            const qint64 base = start + row * widthBytes();
            if (base >= comparison.extent()) break;
            const int top = row * rh, baseline = top + fontMetrics().ascent() + 3;
            if (m_review->stripes && (base / widthBytes()) % 2)
                painter.fillRect(0, top, viewport()->width(), rh, palette().alternateBase());
            if (m_review->addresses) {
                painter.setPen(palette().mid().color());
                const QString label = m_review->decimal ? QString::number(base).rightJustified(9, '0')
                    : QString::number(base, 16).toUpper().rightJustified(8, '0');
                painter.drawText(cw - xShift, baseline, label);
            }
            for (int col = 0; col < widthBytes(); ++col) {
                const qint64 pos = base + col;
                if (pos >= comparison.extent()) break;
                const int byteIndex = row * widthBytes() + col;
                const bool exists = pos < comparison.size(m_left);
                const bool changed = comparison.differs(pos);
                const bool selected = m_review->selected(m_left, pos);
                const QRect hexRect(hexColumn(col) * cw - xShift, top, 2 * cw + 1, rh);
                const QRect asciiRect(asciiStart + col * cw - xShift, top, cw, rh);
                if (selected || changed) {
                    const QColor bg = selected ? palette().highlight().color() :
                        exists ? QColor(255, 222, 165) : QColor(245, 195, 195);
                    painter.fillRect(hexRect, bg);
                    if (m_review->showAscii) painter.fillRect(asciiRect, bg);
                    if (selected && changed) painter.fillRect(hexRect.left(), top, hexRect.width(), 2, QColor(255, 162, 33));
                }
                const uchar byte = exists && byteIndex < bytes.size() ? uchar(bytes.at(byteIndex)) : 0;
                QColor ink = palette().text().color();
                if (selected) ink = palette().highlightedText().color();
                else if (changed) ink = QColor(60, 35, 15);
                else if (m_review->colors) {
                    const bool dark = palette().base().color().lightness() < 128;
                    if (byte >= 128) ink = dark ? QColor("#DDA8FF") : QColor("#7E308F");
                    else if (byte < 32 || byte == 127) ink = dark ? QColor("#64DBEB") : QColor("#006576");
                }
                painter.setPen(ink);
                painter.drawText(hexRect.left(), baseline, exists ? QStringLiteral("%1").arg(byte, 2, 16, QLatin1Char('0')).toUpper() : QStringLiteral("--"));
                if (m_review->showAscii)
                    painter.drawText(asciiRect.left(), baseline, exists ? QString(QChar(byte >= 32 && byte <= 126 ? byte : '.')) : QStringLiteral("·"));
                if (m_session->isSearchMatch(m_left, pos)) {
                    painter.setPen(QPen(QColor(15, 130, 75), 2));
                    painter.drawLine(hexRect.bottomLeft(), hexRect.bottomRight());
                    if (m_review->showAscii) painter.drawLine(asciiRect.bottomLeft(), asciiRect.bottomRight());
                }
                if (pos == m_session->currentOffset()) {
                    painter.setPen(QPen(selected ? ink : QColor(45, 105, 190), 2));
                    painter.drawRect(hexRect.adjusted(0, 1, -1, -1));
                    if (m_review->showAscii) painter.drawRect(asciiRect.adjusted(0, 1, -1, -1));
                }
                if (m_review->bookmarked(pos)) painter.fillRect(hexRect.left() - 3, top, 3, rh, QColor(197, 54, 135));
            }
            if (comparison.size(m_left) >= base && comparison.size(m_left) < base + widthBytes()) {
                painter.setPen(QColor(170, 45, 45));
                painter.drawText(eofColumn() * cw - xShift, baseline, tr("EOF"));
            }
        }
    }
    void focusInEvent(QFocusEvent *event) override
    {
        QAbstractScrollArea::focusInEvent(event);
        if (m_session && (event->reason() == Qt::TabFocusReason || event->reason() == Qt::BacktabFocusReason))
            m_session->setSearchLeftSide(m_left);
    }
    void mousePressEvent(QMouseEvent *event) override
    {
        if (!m_session || event->button() != Qt::LeftButton) return;
        setFocus();
        m_session->setSearchLeftSide(m_left);
        m_dragging = pointToByte(event->pos(), event->modifiers().testFlag(Qt::ShiftModifier));
    }
    void mouseMoveEvent(QMouseEvent *event) override
    {
        if (m_session && m_dragging && event->buttons().testFlag(Qt::LeftButton))
            pointToByte(event->pos(), true);
    }
    void mouseReleaseEvent(QMouseEvent *event) override
    {
        if (event->button() == Qt::LeftButton) m_dragging = false;
    }
    void keyPressEvent(QKeyEvent *event) override
    {
        if (!m_session) return;
        if (event->matches(QKeySequence::Copy)) { m_review->copyBytes(); return; }
        if (event->matches(QKeySequence::SelectAll)) { m_review->selectAll(); return; }
        qint64 offset = m_session->currentOffset();
        const int page = verticalScrollBar()->pageStep() * widthBytes();
        switch (event->key()) {
        case Qt::Key_PageUp: offset = qMax<qint64>(0, offset - page); break;
        case Qt::Key_PageDown: offset = qMin(m_session->comparison().extent() - 1, offset + page); break;
        case Qt::Key_Left: --offset; break;
        case Qt::Key_Right: ++offset; break;
        case Qt::Key_Up: offset -= widthBytes(); break;
        case Qt::Key_Down: offset += widthBytes(); break;
        case Qt::Key_Home: offset = event->modifiers().testFlag(Qt::ControlModifier) ? 0 : offset / widthBytes() * widthBytes(); break;
        case Qt::Key_End: offset = event->modifiers().testFlag(Qt::ControlModifier) ? m_session->comparison().extent() - 1 :
            qMin(m_session->comparison().extent() - 1, (offset / widthBytes() + 1) * widthBytes() - 1); break;
        default: QAbstractScrollArea::keyPressEvent(event); return;
        }
        m_review->move(offset, event->modifiers().testFlag(Qt::ShiftModifier));
        event->accept();
    }
private:
    int charWidth() const { return qMax(1, fontMetrics().horizontalAdvance(QLatin1Char('0'))); }
    int rowHeight() const { return fontMetrics().height() + 6; }
    int widthBytes() const { return m_session ? m_session->bytesPerRow() : 16; }
    int hexColumn(int col) const
    {
        return (m_review->addresses ? 11 : 1) + col * 3 + (m_review->grouping ? col / m_review->grouping : 0);
    }
    int asciiColumn() const { return hexColumn(widthBytes() - 1) + 4; }
    int eofColumn() const { return asciiColumn() + (m_review->showAscii ? widthBytes() + 1 : 0); }
    bool pointToByte(const QPoint &point, bool extend)
    {
        if (!viewport()->rect().contains(point)) return false;
        const int x = (point.x() + horizontalScrollBar()->value()) / charWidth();
        const bool ascii = m_review->showAscii && x >= asciiColumn() && x < asciiColumn() + widthBytes();
        int column = -1;
        if (ascii) column = x - asciiColumn();
        else {
            for (int i = 0; i < widthBytes(); ++i) {
                if (x >= hexColumn(i) && x < hexColumn(i) + 2) { column = i; break; }
            }
        }
        if (column < 0) return false;
        const auto pos = (qint64(verticalScrollBar()->value()) + point.y() / rowHeight()) * widthBytes() + column;
        if (pos >= m_session->comparison().extent()) return false;
        m_asciiFocus = ascii;
        m_review->move(pos, extend);
        return true;
    }
    void reveal()
    {
        if (!m_session) return;
        const int row = int(m_session->currentOffset() / widthBytes());
        const int first = verticalScrollBar()->value();
        const int visible = qMax(1, viewport()->height() / rowHeight());
        if (row < first) verticalScrollBar()->setValue(row);
        else if (row >= first + visible) verticalScrollBar()->setValue(row - visible + 1);
        // 联动时由当前侧决定横向位置，另一侧不能把 ASCII 光标拉回十六进制列。
        if (m_review->link && m_session->searchLeftSide() != m_left) {
            viewport()->update();
            return;
        }
        const int col = int(m_session->currentOffset() % widthBytes());
        const bool ascii = m_asciiFocus && m_review->showAscii;
        const int byteLeft = (ascii ? asciiColumn() + col : hexColumn(col)) * charWidth();
        const int byteRight = byteLeft + (ascii ? 1 : 2) * charWidth() + 1;
        const int horizontal = horizontalScrollBar()->value();
        if (byteLeft < horizontal) horizontalScrollBar()->setValue(byteLeft);
        else if (byteRight > horizontal + viewport()->width())
            horizontalScrollBar()->setValue(byteRight - viewport()->width());
        viewport()->update();
    }
    QPointer<HexCompareSession> m_session;
    HexReview *m_review;
    bool m_asciiFocus = false;
    bool m_dragging = false;
    bool m_left;
};

HexCompareView::HexCompareView(HexCompareSession *session, QWidget *parent) : QWidget(parent), m_session(session)
{
    setObjectName(QStringLiteral("hexCompareView"));
    connect(session, &QObject::destroyed, this, [this] { setEnabled(false); update(); });
    auto *layout = new QVBoxLayout(this);
    m_leftPath = new QLineEdit(session->leftPath(), this);
    m_rightPath = new QLineEdit(session->rightPath(), this);
    m_appliedPaths[0] = session->leftPath();
    m_appliedPaths[1] = session->rightPath();
    m_leftPath->setObjectName(QStringLiteral("hexLeftPath"));
    m_rightPath->setObjectName(QStringLiteral("hexRightPath"));
    const auto pathRow = [this, layout](const QString &label, QLineEdit *edit) {
        auto *row = new QHBoxLayout;
        row->addWidget(new QLabel(label, this)); row->addWidget(edit, 1);
        auto *browse = new QPushButton(tr("Browse…"), this); row->addWidget(browse);
        connect(browse, &QPushButton::clicked, this, [this, edit] {
            const QString file = QFileDialog::getOpenFileName(this, tr("Choose binary file"), edit->text());
            if (!file.isEmpty()) edit->setText(file);
        });
        layout->addLayout(row);
    };
    pathRow(tr("Left"), m_leftPath); pathRow(tr("Right"), m_rightPath);
    auto *toolbar = new QHBoxLayout;
    auto *compare = new QPushButton(tr("Compare"), this);
    compare->setObjectName(QStringLiteral("hexCompareButton"));
    toolbar->addWidget(compare);
    connect(compare, &QPushButton::clicked, this, &HexCompareView::comparePaths);
    const auto button = [this, toolbar, session](const QString &text, void (HexCompareSession::*slot)()) {
        auto *b = new QPushButton(text, this); toolbar->addWidget(b); connect(b, &QPushButton::clicked, session, slot);
    };
    button(tr("First Δ"), &HexCompareSession::firstDifference);
    button(tr("Previous Δ"), &HexCompareSession::previousDifference);
    button(tr("Next Δ"), &HexCompareSession::nextDifference);
    button(tr("Last Δ"), &HexCompareSession::lastDifference);
    auto *width = new QComboBox(this);
    width->setObjectName(QStringLiteral("hexBytesPerRow"));
    for (int n : {8, 16, 32, 64}) width->addItem(tr("%1 bytes/row").arg(n), n);
    width->setCurrentIndex(width->findData(session->bytesPerRow()));
    toolbar->addWidget(width);
    connect(width, QOverload<int>::of(&QComboBox::currentIndexChanged), session, [session, width](int) { session->setBytesPerRow(width->currentData().toInt()); });
    connect(session, &HexCompareSession::bytesPerRowChanged, this, [width](int n) { width->setCurrentIndex(width->findData(n)); });
    toolbar->addStretch(); layout->addLayout(toolbar);
    auto *navigation = new QHBoxLayout;
    auto *head = new QPushButton(tr("File start"), this);
    auto *tail = new QPushButton(tr("File end"), this);
    navigation->addWidget(head); navigation->addWidget(tail);
    connect(head, &QPushButton::clicked, session, &HexCompareSession::firstByte);
    connect(tail, &QPushButton::clicked, session, &HexCompareSession::lastByte);
    navigation->addWidget(new QLabel(tr("Offset (decimal or 0x):"), this));
    m_offset = new QLineEdit(QStringLiteral("0"), this); m_offset->setMaximumWidth(200);
    m_offset->setObjectName(QStringLiteral("hexOffsetInput")); navigation->addWidget(m_offset);
    m_offset->setToolTip(tr("Absolute byte address or signed displacement such as +16 or -0x20"));
    auto *go = new QPushButton(tr("Go"), this); navigation->addWidget(go);
    auto *address = new QLabel(this); address->setObjectName(QStringLiteral("hexAddress"));
    navigation->addWidget(address); navigation->addStretch(); layout->addLayout(navigation);

    auto *copyRow = new QHBoxLayout;
    auto *copyLeft = new QPushButton(tr("Copy left difference (hex)"), this);
    auto *copyRight = new QPushButton(tr("Copy right difference (hex)"), this);
    copyLeft->setObjectName(QStringLiteral("hexCopyLeftDifference"));
    copyRight->setObjectName(QStringLiteral("hexCopyRightDifference"));
    // Mouse copying must not steal the current byte/search focus. Tab and
    // keyboard activation remain available.
    copyLeft->setFocusPolicy(Qt::TabFocus);
    copyRight->setFocusPolicy(Qt::TabFocus);
    copyRow->addWidget(copyLeft);
    copyRow->addWidget(copyRight);
    auto *copyFeedback = new QLabel(this);
    copyFeedback->setObjectName(QStringLiteral("hexCopyDifferenceStatus"));
    // Keep the same one-line space for help, failure and success. A copy
    // must not resize the panes or change the current scroll location.
    copyFeedback->setWordWrap(false);
    copyFeedback->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Fixed);
    copyFeedback->setMinimumWidth(0);
    copyFeedback->setMinimumHeight(copyFeedback->fontMetrics().height() + 2);
    copyRow->addWidget(copyFeedback, 1);
    layout->addLayout(copyRow);
    const auto setCopyFeedback = [copyFeedback](const QString &message) {
        copyFeedback->setText(message);
        copyFeedback->setToolTip(message);
    };
    const auto updateCopyActions = [this, copyLeft, copyRight, setCopyFeedback] {
        const bool loaded = m_session && m_session->state() == CompareSession::State::Open
            && m_session->comparison().isLoaded();
        const qint64 offset = loaded ? m_session->currentOffset() : -1;
        const bool differing = loaded && m_session->comparison().differs(offset);
        QString help;
        if (!loaded) help = tr("Open two binary files before copying a difference.");
        else if (m_session->comparison().extent() == 0) help = tr("Empty files: no difference to copy.");
        else if (!differing) help = tr("Select a byte in a difference region to copy its complete region.");
        else help = tr("Copy the complete current difference from an available side (up to 1 MiB).");
        for (auto *button : {copyLeft, copyRight}) {
            const bool left = button == copyLeft;
            // A cheap current-byte check is enough here. Do not scan the
            // full contiguous region on every caret or navigation update.
            const bool present = differing && offset < m_session->comparison().size(left);
            button->setEnabled(present);
            button->setToolTip(!differing ? help : !present
                ? tr("The current byte is missing on this side (EOF).")
                : tr("Copy the full current difference from this loaded snapshot as spaced hexadecimal bytes."));
        }
        setCopyFeedback(help);
    };
    const auto copyDifference = [this, setCopyFeedback](bool left) {
        if (!m_session || m_session->state() != CompareSession::State::Open || !m_session->comparison().isLoaded()) {
            setCopyFeedback(tr("Open two binary files before copying a difference."));
            return;
        }
        const auto &snapshot = m_session->comparison();
        const auto region = snapshot.differenceAt(m_session->currentOffset());
        if (!region.isValid()) {
            setCopyFeedback(tr("Select a byte in a difference region to copy its complete region."));
            return;
        }
        if (region.length > Hex::Comparison::MaximumReadBytes) {
            setCopyFeedback(tr("Difference exceeds the 1 MiB copy limit; nothing copied."));
            return;
        }
        const qint64 size = snapshot.size(left);
        if (region.offset >= size || region.length > size - region.offset) {
            setCopyFeedback(tr("The complete difference is not present on this side (EOF); nothing copied."));
            return;
        }
        QString error;
        const QByteArray bytes = snapshot.read(left, region.offset, int(region.length), &error);
        if (!error.isEmpty() || bytes.size() != region.length) {
            setCopyFeedback(tr("Cannot read the complete difference snapshot; nothing copied."));
            return;
        }
        const QString text = QString::fromLatin1(bytes.toHex(' ').toUpper());
        // Update only our dedicated feedback, never the shared session
        // status or search state. Set it before the clipboard signal, which
        // could synchronously close the session or view.
        setCopyFeedback(tr("Copied %1 difference at 0x%2 (%3 bytes).")
            .arg(left ? tr("left") : tr("right"))
            .arg(QString::number(region.offset, 16).toUpper()).arg(region.length));
        QApplication::clipboard()->setText(text, QClipboard::Clipboard);
    };
    connect(copyLeft, &QPushButton::clicked, this, [copyDifference] { copyDifference(true); });
    connect(copyRight, &QPushButton::clicked, this, [copyDifference] { copyDifference(false); });
    connect(session, &HexCompareSession::comparisonChanged, this, updateCopyActions);
    connect(session, &HexCompareSession::currentOffsetChanged, this, updateCopyActions);
    connect(session, &CompareSession::stateChanged, this, updateCopyActions);
    updateCopyActions();

    m_error = new QLabel(this); m_error->setObjectName(QStringLiteral("hexError")); m_error->setWordWrap(true);
    m_error->setStyleSheet(QStringLiteral("color: #b42318")); m_error->hide(); layout->addWidget(m_error);
    const auto jump = [this] {
        if (!m_session) return;
        QString error;
        const auto value = m_offset->text().trimmed();
        if (value.startsWith('+') || value.startsWith('-')) {
            qint64 delta;
            if (Hex::Comparison::parseOffset(value.mid(1), &delta, &error)) {
                if (delta > m_session->comparison().extent()) error = tr("Displacement exceeds the compared files.");
                else m_session->jumpToOffset(m_session->currentOffset() + (value.startsWith('-') ? -delta : delta), &error);
            }
        } else m_session->jumpToOffset(value, &error);
        m_error->setText(error); m_error->setVisible(!error.isEmpty());
    };
    connect(go, &QPushButton::clicked, this, jump); connect(m_offset, &QLineEdit::returnPressed, this, jump);
    auto *searchRow = new QHBoxLayout;
    auto *searchKind = new QComboBox(this); searchKind->setObjectName(QStringLiteral("hexSearchKind"));
    searchKind->addItems({tr("Text (UTF-8)"), tr("Hex bytes"), tr("Text (UTF-16 LE)"), tr("Text (UTF-16 BE)")});
    searchRow->addWidget(searchKind);
    auto *query = new QComboBox(this); query->setObjectName(QStringLiteral("hexSearchQuery"));
    query->setEditable(true); query->setInsertPolicy(QComboBox::NoInsert); query->setMaxCount(10);
    query->addItems(session->sessionSettings()->value(QStringLiteral("hex.searchHistory")).toStringList());
    query->setCurrentText(QString()); query->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    query->lineEdit()->setPlaceholderText(tr("Text or hex pairs, e.g. 48 65 6C 6C 6F"));
    searchRow->addWidget(query, 1);
    auto *side = new QComboBox(this); side->setObjectName(QStringLiteral("hexSearchSide"));
    side->addItems({tr("Left"), tr("Right")});
    side->setCurrentIndex(session->searchLeftSide() ? 0 : 1);
    searchRow->addWidget(side);
    auto *findPrevious = new QPushButton(tr("Find previous"), this);
    auto *findNext = new QPushButton(tr("Find next"), this);
    auto *cancel = new QPushButton(tr("Cancel search"), this); cancel->setEnabled(false);
    findPrevious->setObjectName(QStringLiteral("hexFindPrevious")); findNext->setObjectName(QStringLiteral("hexFindNext"));
    cancel->setObjectName(QStringLiteral("hexCancelSearch"));
    searchRow->addWidget(findPrevious); searchRow->addWidget(findNext); searchRow->addWidget(cancel);
    layout->addLayout(searchRow);
    auto *searchOptions = new QHBoxLayout;
    auto *matchCase = new QCheckBox(tr("Match case (ASCII)"), this); matchCase->setObjectName(QStringLiteral("hexSearchCase"));
    auto *wholeWord = new QCheckBox(tr("Whole ASCII word"), this); wholeWord->setObjectName(QStringLiteral("hexSearchWholeWord"));
    auto *wrap = new QCheckBox(tr("Wrap once"), this); wrap->setChecked(true);
    wrap->setObjectName(QStringLiteral("hexSearchWrap"));
    auto *quota = new QComboBox(this); quota->setObjectName(QStringLiteral("hexSearchQuota"));
    for (int mb : {64, 128, 512}) quota->addItem(tr("%1 MiB scan limit").arg(mb), mb);
    auto *seconds = new QSpinBox(this); seconds->setObjectName(QStringLiteral("hexSearchSeconds"));
    seconds->setRange(1, 60); seconds->setValue(5); seconds->setSuffix(tr(" s limit"));
    searchOptions->addWidget(matchCase); searchOptions->addWidget(wholeWord); searchOptions->addWidget(wrap);
    searchOptions->addWidget(quota); searchOptions->addWidget(seconds); searchOptions->addStretch();
    layout->addLayout(searchOptions);
    auto *searchStatus = new QLabel(this); searchStatus->setObjectName(QStringLiteral("hexSearchStatus"));
    searchStatus->setWordWrap(true); layout->addWidget(searchStatus);
    query->setToolTip(tr("UTF-8 supports ASCII case folding and whole words. UTF-16 matches exact code units without adding a BOM. Hex mode requires exact byte pairs."));
    connect(side, QOverload<int>::of(&QComboBox::currentIndexChanged), session, [session](int index) { session->setSearchLeftSide(index == 0); });
    connect(session, &HexCompareSession::searchLeftSideChanged, side, [side](bool left) {
        const QSignalBlocker blocker(side);
        side->setCurrentIndex(left ? 0 : 1);
    });
    connect(searchKind, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [matchCase, wholeWord](int index) {
        matchCase->setEnabled(index == 0); wholeWord->setEnabled(index == 0);
    });
    const auto runSearch = [this, query, searchKind, side, matchCase, wholeWord, wrap, quota, seconds, searchStatus](bool backward) {
        if (!m_session) return;
        Hex::SearchPattern pattern;
        QString error;
        const QString text = query->currentText();
        const int kind = searchKind->currentIndex();
        if (kind == 0) Hex::textPattern(text, matchCase->isChecked(), wholeWord->isChecked(), &pattern, &error);
        else if (kind == 1) Hex::parseHexPattern(text, &pattern, &error);
        else if (text.isEmpty() || text.size() > 2048) error = tr("Enter 1 to 2048 UTF-16 code units.");
        else {
            pattern.bytes.resize(text.size() * 2);
            if (kind == 2) qToLittleEndian<quint16>(text.utf16(), text.size(), pattern.bytes.data());
            else qToBigEndian<quint16>(text.utf16(), text.size(), pattern.bytes.data());
        }
        if (!error.isEmpty()) { searchStatus->setText(error); return; }
        Hex::SearchOptions options;
        options.left = side->currentIndex() == 0; options.backward = backward;
        options.wrap = wrap->isChecked(); options.startOffset = m_session->currentOffset();
        options.maximumScanBytes = qint64(quota->currentData().toInt()) * 1024 * 1024;
        options.maximumElapsedMs = seconds->value() * 1000;
        const QString signature = QStringLiteral("%1/%2/%3/%4/%5/%6").arg(searchKind->currentIndex()).arg(side->currentIndex())
            .arg(matchCase->isChecked()).arg(wholeWord->isChecked()).arg(wrap->isChecked()).arg(text);
        if (signature == m_lastSearchSignature && m_session->searchResult().state == Hex::SearchState::Found &&
            m_session->currentOffset() == m_session->searchResult().offset)
            options.startOffset += backward ? -1 : 1;
        // 所选一侧可能比另一侧短；保留搜索引擎接受的首尾哨兵。
        options.startOffset = qBound<qint64>(-1, options.startOffset, m_session->comparison().size(options.left));
        if (!m_session->startSearch(pattern, options, &error)) { searchStatus->setText(error); return; }
        m_lastSearchSignature = signature;
        QStringList history = m_session->sessionSettings()->value(QStringLiteral("hex.searchHistory")).toStringList();
        history.removeAll(text); history.prepend(text); while (history.size() > 10) history.removeLast();
        m_session->sessionSettings()->setValue(QStringLiteral("hex.searchHistory"), history);
        const QSignalBlocker blocker(query);
        query->clear(); query->addItems(history); query->setCurrentText(text);
    };
    connect(findNext, &QPushButton::clicked, this, [runSearch] { runSearch(false); });
    connect(findPrevious, &QPushButton::clicked, this, [runSearch] { runSearch(true); });
    connect(query->lineEdit(), &QLineEdit::returnPressed, this, [runSearch] { runSearch(false); });
    connect(cancel, &QPushButton::clicked, session, &HexCompareSession::cancelSearch);
    connect(session, &HexCompareSession::findRequested, this, [query, searchKind, side, session] {
        searchKind->setCurrentIndex(0); side->setCurrentIndex(session->searchLeftSide() ? 0 : 1);
        query->setFocus(Qt::ShortcutFocusReason); query->lineEdit()->selectAll();
    });
    connect(session, &HexCompareSession::searchChanged, this, [this, cancel, searchStatus] {
        if (!m_session) return;
        cancel->setEnabled(m_session->isSearching());
        const auto &result = m_session->searchResult();
        if (m_session->isSearching()) searchStatus->setText(tr("Searching… %1 bytes scanned; green underline marks a result.").arg(result.scannedBytes));
        else if (result.state == Hex::SearchState::Found)
            searchStatus->setText(tr("Match: 0x%1 (%2), %3 bytes%4 • Green underline")
                .arg(QString::number(result.offset, 16).toUpper()).arg(result.offset).arg(result.length)
                .arg(result.wrapped ? tr(" • Wrapped") : QString()));
        else searchStatus->setText(result.message);
    });
    auto *findShortcut = new QShortcut(QKeySequence::Find, this);
    connect(findShortcut, &QShortcut::activated, session, QOverload<>::of(&HexCompareSession::findText));
    auto *repeatNext = new QShortcut(QKeySequence(Qt::Key_F3), this);
    connect(repeatNext, &QShortcut::activated, session, &HexCompareSession::findNext);
    auto *repeatPrevious = new QShortcut(QKeySequence(Qt::SHIFT | Qt::Key_F3), this);
    connect(repeatPrevious, &QShortcut::activated, session, &HexCompareSession::findPrevious);
    auto *note = new QLabel(tr("Read-only • Absolute offsets: inserted/deleted bytes shift all following comparisons • Snapshots use temporary disk space (up to 2 GiB during reload) • 512 MiB/file limit"), this);
    note->setWordWrap(true); layout->addWidget(note);
    auto *splitter = new QSplitter(this);
    auto *review = new HexReview(session, splitter, layout, copyFeedback, query, searchKind, this);
    toolbar->insertWidget(toolbar->count() - 1, review);
    addAlignedReview(session, review, toolbar, layout, this);
    const auto panel = [splitter, session, review](bool left, HexPane **pane) {
        auto *container = new QWidget(splitter);
        auto *box = new QVBoxLayout(container); box->setContentsMargins(0, 0, 0, 0);
        box->addWidget(new QLabel(left ? tr("LEFT") : tr("RIGHT"), container));
        *pane = new HexPane(session, review, left, container); box->addWidget(*pane, 1);
        splitter->addWidget(container);
    };
    panel(true, &m_left); panel(false, &m_right); layout->addWidget(splitter, 1);
    // 两栏宽度或高度可能不同，目标滚动条钳制后的值不能回写到源栏。
    const auto sync = [this](QScrollBar *target, int value) {
        if (m_syncingScroll) return;
        const QScopedValueRollback<bool> guard(m_syncingScroll, true);
        target->setValue(value);
    };
    review->repaintPanes = [this, review, sync] {
        m_left->configure();
        m_right->configure();
        if (review->link && m_session) {
            const bool left = m_session->searchLeftSide();
            auto *source = left ? m_left : m_right;
            auto *target = left ? m_right : m_left;
            sync(target->horizontalScrollBar(), source->horizontalScrollBar()->value());
        }
    };
    connect(m_left->horizontalScrollBar(), &QScrollBar::valueChanged, review, [this, review, sync](int n) {
        if (review->link) sync(m_right->horizontalScrollBar(), n);
    });
    connect(m_right->horizontalScrollBar(), &QScrollBar::valueChanged, review, [this, review, sync](int n) {
        if (review->link) sync(m_left->horizontalScrollBar(), n);
    });
    connect(m_left->verticalScrollBar(), &QScrollBar::valueChanged, review,
            [this, sync](int n) { sync(m_right->verticalScrollBar(), n); });
    connect(m_right->verticalScrollBar(), &QScrollBar::valueChanged, review,
            [this, sync](int n) { sync(m_left->verticalScrollBar(), n); });
    auto *summary = new QLabel(session->statusText(), this); summary->setWordWrap(true); layout->addWidget(summary);
    connect(session, &CompareSession::statusTextChanged, summary, &QLabel::setText);
    connect(session, &HexCompareSession::pathsChanged, this, [this] { syncAppliedPaths(); });
    const auto updateAddress = [this, address](qint64 offset) {
        address->setText(tr("0x%1 = %2 bytes").arg(QString::number(offset, 16).toUpper()).arg(offset));
        m_offset->setText(QStringLiteral("0x%1").arg(QString::number(offset, 16).toUpper()));
    };
    connect(session, &HexCompareSession::currentOffsetChanged, this, updateAddress); updateAddress(session->currentOffset());
    if (!session->usesWindowDifferenceShortcuts()) {
        auto *next = new QShortcut(QKeySequence(Qt::Key_F7), this);
        connect(next, &QShortcut::activated, session, &HexCompareSession::nextDifference);
    }
    auto *previous = new QShortcut(QKeySequence(Qt::SHIFT | Qt::Key_F7), this);
    // 保留老快捷键，但主窗口里只让当前有焦点的十六进制窗格响应。
    if (session->usesWindowDifferenceShortcuts()) previous->setContext(Qt::WidgetWithChildrenShortcut);
    connect(previous, &QShortcut::activated, session, &HexCompareSession::previousDifference);
}
void HexCompareView::comparePaths()
{
    if (!m_session) return;
    QString error;
    if (m_session->setPaths(m_leftPath->text(), m_rightPath->text(), &error)
        && (m_session->state() == CompareSession::State::Open || m_session->open(&error)))
        syncAppliedPaths(true);
    m_error->setText(error); m_error->setVisible(!error.isEmpty());
}
void HexCompareView::syncAppliedPaths(bool explicitSubmit)
{
    if (!m_session) return;
    const QString applied[] = {m_session->leftPath(), m_session->rightPath()};
    QLineEdit *const fields[] = {m_leftPath, m_rightPath};
    for (int side = 0; side < 2; ++side) {
        // 重新加载同一路径不覆盖草稿；主动比较成功后显示实际加载的路径。
        if ((explicitSubmit || m_appliedPaths[side] != applied[side])
            && fields[side]->text() != applied[side])
            fields[side]->setText(applied[side]);
        m_appliedPaths[side] = applied[side];
    }
}
}
