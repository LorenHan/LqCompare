#ifndef LQCOMPARE_HEXREVIEW_H
#define LQCOMPARE_HEXREVIEW_H

#include "hexcomparesession.h"

#include <QActionGroup>
#include <QApplication>
#include <QClipboard>
#include <QComboBox>
#include <QFileDialog>
#include <QFontDatabase>
#include <QHeaderView>
#include <QInputDialog>
#include <QLabel>
#include <QMenu>
#include <QMimeData>
#include <QPointer>
#include <QFile>
#include <QFileInfo>
#include <QLineEdit>
#include <QMap>
#include <QScopedValueRollback>
#include <QSplitter>
#include <QTableWidget>
#include <QToolButton>
#include <QVBoxLayout>
#include <QtEndian>
#include <cmath>
#include <cstring>
#include <functional>

namespace LqCompare {

// 所有命令都针对已加载的只读快照，不能从路径输入框重新打开文件。
class HexReview : public QToolButton {
public:
    HexReview(HexCompareSession *session, QSplitter *splitter, QVBoxLayout *layout,
              QLabel *feedback, QComboBox *query, QComboBox *kind, QWidget *parent)
        : QToolButton(parent), m_session(session), m_feedback(feedback)
    {
        setText(tr("Review"));
        m_feedback->setTextFormat(Qt::PlainText);
        setToolTip(tr("Select with Shift+arrows or drag. Ctrl+C copies bytes. Review selections, bookmarks and differences."));
        setObjectName("hexReview");
        setPopupMode(QToolButton::InstantPopup);
        auto *root = new QMenu(this);
        setMenu(root);
        m_inspector = new QLabel(parent);
        m_inspector->setObjectName("hexInspector");
        m_inspector->setTextFormat(Qt::PlainText);
        m_inspector->setTextInteractionFlags(Qt::TextSelectableByMouse);
        m_inspector->setWordWrap(true);
        m_inspector->setMinimumWidth(0);
        m_inspector->hide();
        layout->addWidget(m_inspector);
        m_list = new QTableWidget(0, 4, parent);
        m_list->setObjectName("hexRegionTable");
        m_list->setHorizontalHeaderLabels({tr("Offset"), tr("Length"), tr("Left preview"), tr("Right preview")});
        m_list->setEditTriggers(QAbstractItemView::NoEditTriggers);
        m_list->setSelectionBehavior(QAbstractItemView::SelectRows);
        m_list->setSelectionMode(QAbstractItemView::SingleSelection);
        m_list->setMaximumHeight(160);
        m_list->verticalHeader()->setVisible(false);
        m_list->horizontalHeader()->setSectionResizeMode(QHeaderView::Stretch);
        m_list->hide();
        layout->addWidget(m_list);
        connect(m_list, &QTableWidget::cellDoubleClicked, this, [this](int row, int) {
            if (!ready()) return;
            select(m_list->item(row, 0)->data(Qt::UserRole).toLongLong(),
                   m_list->item(row, 1)->data(Qt::UserRole).toLongLong());
        });

        auto *selection = root->addMenu(tr("Select bytes"));
        command(selection, "hexSelectRange", tr("Select by start and length…"), [this] {
            const QPointer<HexReview> owner(this);
            const auto generation = m_generation;
            bool ok = false;
            const auto value = QInputDialog::getText(this, tr("Select bytes"), tr("Start + length (decimal or 0x)"),
                QLineEdit::Normal, address(current()) + " + 1", &ok);
            if (!owner || !ok || !ready() || generation != m_generation) return;
            const auto parts = value.split('+');
            qint64 start, count;
            if (parts.size() != 2 || !Hex::Comparison::parseOffset(parts[0], &start)
                || !Hex::Comparison::parseOffset(parts[1], &count)) {
                message(tr("Use start + length, for example 0x20 + 16."));
                return;
            }
            select(start, count);
        });
        command(selection, "hexSelectRow", tr("Current row"), [this] {
            const int width = m_session->bytesPerRow();
            const qint64 start = current() / width * width;
            select(start, qMin<qint64>(width, snapshot().extent() - start));
        });
        command(selection, "hexSelectRegion", tr("Current difference region"), [this] {
            const auto region = snapshot().differenceAt(current());
            if (region.isValid()) select(region.offset, region.length);
            else message(tr("Place the cursor on a difference first."));
        });
        command(selection, "hexSelectHit", tr("Last search match"), [this] {
            const auto result = m_session->searchResult();
            if (result.state != Hex::SearchState::Found) {
                message(tr("Find a match first."));
                return;
            }
            m_session->setSearchLeftSide(m_session->isSearchMatch(true, result.offset));
            select(result.offset, result.length);
        });
        command(selection, "hexSelectAll", tr("All bytes on active side"), [this] { selectAll(); });
        command(selection, "hexClearSelection", tr("Collapse to cursor"), [this] { move(current(), false); });

        auto *copy = root->addMenu(tr("Copy or export selection"));
        command(copy, "hexCopyAddress", tr("Copy cursor address"), [this] {
            if (snapshot().extent()) QApplication::clipboard()->setText(address(current()));
            else message(tr("Empty files have no byte address."));
        });
        command(copy, "hexCopyBytes", tr("Copy bytes with hex text"), [this] { copyBytes(); });
        command(copy, "hexCopyDump", tr("Copy addressed hex and ASCII dump"), [this] {
            const auto bytes = selectedBytes(left());
            if (bytes.isEmpty()) return;
            QString dump;
            const int width = m_session->bytesPerRow();
            for (int i = 0; i < bytes.size(); i += width) {
                const auto row = bytes.mid(i, width);
                dump += address(start() + i).leftJustified(12) + hex(row).leftJustified(width * 3 + 1) + ascii(row) + '\n';
            }
            QApplication::clipboard()->setText(dump);
        });
        command(copy, "hexCopyCArray", tr("Copy C byte array"), [this] {
            const auto bytes = selectedBytes(left());
            if (bytes.isEmpty()) return;
            QByteArray result("const unsigned char data[] = {");
            for (int i = 0; i < bytes.size(); ++i) {
                if (i) result += ',';
                result += (i % 16 == 0) ? "\n    0x" : " 0x";
                result += QByteArray::number(uchar(bytes[i]), 16).rightJustified(2, '0').toUpper();
            }
            QApplication::clipboard()->setText(QString::fromLatin1(result + "\n};"));
        });
        command(copy, "hexCopyXor", tr("Copy left XOR right"), [this] {
            auto a = selectedBytes(true);
            if (a.isEmpty()) return;
            const auto b = selectedBytes(false);
            if (b.isEmpty()) return;
            for (int i = 0; i < a.size(); ++i) a[i] = char(uchar(a[i]) ^ uchar(b[i]));
            QApplication::clipboard()->setText(hex(a));
        });
        command(copy, "hexExportBytes", tr("Export raw bytes to new file…"), [this] {
            const auto bytes = selectedBytes(left());
            if (!bytes.isEmpty()) exportNew(bytes, "selection.bin");
        });
        command(root, "hexSelectionStats", tr("Selection statistics"), [this] { statistics(); });
        command(root, "hexSearchSelection", tr("Use selection as hex search"), [this, query, kind] {
            if (length() > 4096) { message(tr("Search patterns are limited to 4096 bytes.")); return; }
            const auto bytes = selectedBytes(left());
            if (bytes.isEmpty()) return;
            kind->setCurrentIndex(1);
            query->setEditText(hex(bytes));
            query->setFocus();
        });
        command(root, "hexClearSearchHistory", tr("Clear search history"), [this, query] {
            const auto text = query->currentText();
            query->clear();
            query->setEditText(text);
            m_session->sessionSettings()->setValue("hex.searchHistory", QStringList());
            message(tr("Search history cleared."));
        });

        auto *navigation = root->addMenu(tr("Navigate"));
        command(navigation, "hexSideEnd", tr("Last byte on active side"), [this] {
            if (snapshot().size(left())) m_session->jumpToOffset(snapshot().size(left()) - 1);
            else message(tr("The active side is empty."));
        });
        command(navigation, "hexBookmark", tr("Toggle bookmark on selection or cursor"), [this] {
            if (!snapshot().extent()) {
                message(tr("There are no bytes to bookmark."));
                return;
            }
            if (!m_marks.remove(start())) m_marks.insert(start(), length());
            message(tr("%1 bookmarks in this comparison.").arg(m_marks.size()));
            repaintPanes();
        });
        command(navigation, "hexNextBookmark", tr("Next bookmark"), [this] { bookmark(true); });
        command(navigation, "hexPreviousBookmark", tr("Previous bookmark"), [this] { bookmark(false); });
        command(navigation, "hexClearBookmarks", tr("Clear bookmarks"), [this] {
            m_marks.clear();
            repaintPanes();
            message(tr("Bookmarks cleared."));
        });
        auto *inspector = root->addMenu(tr("Byte inspector"));
        toggle(inspector, "hexInspectorVisible", tr("Inspect both sides at cursor"), false, [this](bool on) {
            m_inspector->setVisible(on);
            inspect();
        });
        toggle(inspector, "hexBigEndian", tr("Big endian"), false, [this](bool on) {
            m_bigEndian = on;
            inspect();
        });
        command(inspector, "hexFollowPointer", tr("Follow unsigned 32-bit offset"), [this] {
            auto bytes = readAtCursor(left());
            if (bytes.size() < 4) { message(tr("Reading an offset requires four bytes.")); return; }
            QString error;
            if (!m_session->jumpToOffset(unsignedValue<quint32>(bytes), &error)) message(error);
        });
        auto *differences = root->addMenu(tr("Differences"));
        toggle(differences, "hexShowRegions", tr("Show difference list"), false, [this](bool on) {
            m_list->setVisible(on);
            refreshList();
        });
        toggle(differences, "hexSplitRegions", tr("List individual bytes"), false, [this](bool on) {
            m_individual = on;
            refreshList();
        });
        command(differences, "hexCopyRegions", tr("Copy difference report as CSV"), [this] { report(); });
        command(differences, "hexRegionSummary", tr("Region summary"), [this] {
            const auto first = snapshot().firstDifference();
            const auto last = snapshot().lastDifference();
            if (!first.isValid()) { message(tr("All bytes match.")); return; }
            const auto changed = snapshot().differentBytes();
            message(tr("First %1, last %2 • %3% changed • %4 unpaired bytes")
                .arg(address(first.offset), address(last.offset + last.length - 1))
                .arg(100.0 * changed / snapshot().extent(), 0, 'f', 3)
                .arg(qAbs(snapshot().size(true) - snapshot().size(false))));
        });

        auto *display = root->addMenu(tr("Display"));
        toggle(display, "hexStacked", tr("Stack panes vertically"), false, [splitter](bool on) {
            splitter->setOrientation(on ? Qt::Vertical : Qt::Horizontal);
        });
        toggle(display, "hexAddresses", tr("Show address column"), true, [this](bool on) { addresses = on; });
        toggle(display, "hexDecimal", tr("Decimal addresses"), false, [this](bool on) { decimal = on; });
        toggle(display, "hexAsciiColumn", tr("Show ASCII column"), true, [this](bool on) { showAscii = on; });
        toggle(display, "hexClassColors", tr("Color control and high bytes"), false, [this](bool on) { colors = on; });
        toggle(display, "hexStripes", tr("Alternate row backgrounds"), false, [this](bool on) { stripes = on; });
        toggle(display, "hexLinkScroll", tr("Link horizontal scrolling"), false, [this](bool on) { link = on; });
        auto *groups = display->addMenu(tr("Byte grouping"));
        auto *group = new QActionGroup(groups);
        const int saved = session->sessionSettings()->value("hex.grouping", 0).toInt();
        for (int size : {0, 2, 4, 8}) {
            auto *action = groups->addAction(size ? tr("%1 bytes").arg(size) : tr("None"));
            group->addAction(action);
            action->setObjectName(QStringLiteral("hexGroup%1").arg(size));
            action->setCheckable(true);
            if (saved == size) grouping = size;
            action->setChecked(size == grouping);
            connect(action, &QAction::triggered, this, [this, size] {
                grouping = size;
                if (m_session) m_session->sessionSettings()->setValue("hex.grouping", size);
                repaintPanes();
            });
        }
        const auto zoom = [this, display](const QString &name, const QString &label, int delta) {
            auto *action = display->addAction(label);
            action->setObjectName(name);
            connect(action, &QAction::triggered, this, [this, delta] {
                fontDelta = delta ? qBound(-4, fontDelta + delta, 16) : 0;
                if (m_session) m_session->sessionSettings()->setValue("hex.fontDelta", fontDelta);
                repaintPanes();
            });
        };
        fontDelta = qBound(-4, session->sessionSettings()->value("hex.fontDelta", 0).toInt(), 16);
        zoom("hexZoomIn", tr("Increase font size"), 1);
        zoom("hexZoomOut", tr("Decrease font size"), -1);
        zoom("hexZoomReset", tr("Reset font size"), 0);

        connect(session, &HexCompareSession::currentOffsetChanged, this, [this] {
            if (!m_extending) {
                m_anchor = -1;
                m_alignedSelection = false;
            }
            if (m_anchor >= 0) {
                message(tr("%1 selection %2–%3 • %4 bytes")
                    .arg(left() ? tr("Left") : tr("Right"), address(start()), address(start() + length() - 1)).arg(length()));
            }
            inspect();
        });
        connect(session, &HexCompareSession::searchLeftSideChanged, this, [this] {
            if (m_alignedSelection) {
                m_alignedSelection = false;
                m_anchor = -1;
                repaintPanes();
            }
            if (m_anchor >= 0) message(tr("Selection on %1: %2 bytes").arg(left() ? tr("left") : tr("right")).arg(length()));
        });
        connect(session, &HexCompareSession::comparisonChanged, this, [this] {
            ++m_generation;
            m_anchor = -1;
            m_alignedSelection = false;
            m_marks.clear();
            refreshList();
            inspect();
        });
        connect(session, &CompareSession::stateChanged, this, [this](CompareSession::State state) {
            if (state == CompareSession::State::Closed) {
                m_inspector->clear();
                m_list->setRowCount(0);
            }
        });
    }

    std::function<void()> repaintPanes = [] {};
    bool addresses = true, decimal = false, showAscii = true;
    bool colors = false, stripes = false, link = false;
    int grouping = 0, fontDelta = 0;

    bool selected(bool side, qint64 pos) const
    {
        return m_anchor >= 0 && (!m_alignedSelection || side == left()) && pos >= start() && pos < start() + length();
    }
    // 对齐后的另一侧可能在完全不同的地址，绝对地址窗格仅高亮被激活的原文范围。
    void selectAligned(bool side, const Hex::AlignedRange &range)
    {
        m_session->setSearchLeftSide(side);
        select(side ? range.leftOffset : range.rightOffset, side ? range.leftLength : range.rightLength, true);
    }
    bool bookmarked(qint64 pos) const { return m_marks.contains(pos); }

    void move(qint64 pos, bool extend)
    {
        if (!ready() || pos < 0 || pos >= snapshot().extent()) return;
        if (extend && m_anchor < 0) m_anchor = current();
        const QScopedValueRollback<bool> guard(m_extending, extend);
        m_session->jumpToOffset(pos);
    }
    void selectAll()
    {
        if (ready()) select(0, snapshot().size(left()));
    }
    void copyBytes()
    {
        if (!ready()) return;
        const auto bytes = selectedBytes(left());
        if (bytes.isEmpty()) return;
        auto *mime = new QMimeData;
        mime->setData("application/octet-stream", bytes);
        mime->setText(hex(bytes));
        QApplication::clipboard()->setMimeData(mime);
    }

private:
    bool ready() const
    {
        return m_session && m_session->state() == CompareSession::State::Open && snapshot().isLoaded();
    }

    const Hex::Comparison &snapshot() const { return m_session->comparison(); }
    bool left() const { return m_session->searchLeftSide(); }
    qint64 current() const { return m_session->currentOffset(); }
    qint64 start() const { return m_anchor < 0 ? current() : qMin(current(), m_anchor); }
    qint64 length() const { return m_anchor < 0 ? 1 : qAbs(current() - m_anchor) + 1; }

    template<typename Handler>
    void command(QMenu *menu, const QString &name, const QString &label, Handler handler)
    {
        auto *action = menu->addAction(label);
        action->setObjectName(name);
        connect(action, &QAction::triggered, this, [this, handler] {
            if (ready()) handler();
            else message(tr("Open a comparison first."));
        });
    }

    template<typename Handler>
    void toggle(QMenu *menu, const QString &name, const QString &label, bool initial, Handler handler)
    {
        auto *action = menu->addAction(label);
        action->setObjectName(name);
        action->setCheckable(true);
        const QString key = "hex." + name;
        action->setChecked(m_session->sessionSettings()->value(key, initial).toBool());
        handler(action->isChecked());
        connect(action, &QAction::toggled, this, [this, key, handler](bool on) {
            if (m_session) m_session->sessionSettings()->setValue(key, on);
            handler(on);
            repaintPanes();
        });
    }

    static QString address(qint64 pos) { return "0x" + QString::number(pos, 16).toUpper(); }
    static QString hex(const QByteArray &bytes) { return QString::fromLatin1(bytes.toHex(' ').toUpper()); }
    static QString ascii(QByteArray bytes)
    {
        for (auto &byte : bytes) if (byte < 32 || byte > 126) byte = '.';
        return QString::fromLatin1(bytes);
    }
    void message(const QString &text)
    {
        m_feedback->setText(text);
        m_feedback->setToolTip(text);
    }

    void select(qint64 offset, qint64 count, bool aligned = false)
    {
        if (offset < 0 || count <= 0 || count > snapshot().extent() - offset) {
            message(tr("Select at least one byte within the comparison."));
            return;
        }
        m_alignedSelection = aligned;
        m_anchor = offset + count - 1;
        move(offset, true);
    }
    void bookmark(bool next)
    {
        if (m_marks.isEmpty()) { message(tr("No bookmarks in this comparison.")); return; }
        auto it = next ? m_marks.upperBound(start()) : m_marks.lowerBound(start());
        if (next) {
            if (it == m_marks.end()) it = m_marks.begin();
        } else {
            if (it == m_marks.begin()) it = m_marks.end();
            --it;
        }
        select(it.key(), it.value());
    }
    QByteArray selectedBytes(bool side)
    {
        if (length() > Hex::Comparison::MaximumReadBytes) {
            message(tr("This action accepts up to 1 MiB. Select a smaller range."));
            return {};
        }
        if (length() > snapshot().size(side) - start()) {
            message(tr("Selection exceeds the %1 file.").arg(side ? tr("left") : tr("right")));
            return {};
        }
        QString error;
        const auto bytes = snapshot().read(side, start(), int(length()), &error);
        if (!error.isEmpty()) message(error);
        return bytes;
    }

    void exportNew(const QByteArray &bytes, const QString &name)
    {
        const QPointer<HexReview> owner(this);
        const auto generation = m_generation;
        const auto path = QFileDialog::getSaveFileName(this, tr("Export to a new file"), name,
            tr("All files (*)"), nullptr, QFileDialog::DontConfirmOverwrite);
        if (!owner || path.isEmpty() || !ready() || generation != m_generation) return;
        for (bool side : {true, false}) {
            if (QFileInfo(path).absoluteFilePath().compare(QFileInfo(snapshot().path(side)).absoluteFilePath(),
                                                         Qt::CaseInsensitive) == 0) {
                message(tr("Choose a different file from either input."));
                return;
            }
        }
        // 独占新建，避免对话框关闭到实际写入之间意外覆盖现有文件。
        QFile output(path);
        if (!output.open(QIODevice::WriteOnly | QIODevice::NewOnly)) {
            message(tr("Cannot create a new file: %1").arg(output.errorString()));
            return;
        }
        if (output.write(bytes) != bytes.size() || !output.flush()) {
            const QString error = output.errorString();
            if (output.remove()) message(tr("Export failed: %1").arg(error));
            else message(tr("Export failed; incomplete file remains: %1").arg(error));
            return;
        }
        output.close();
        message(tr("Exported %1 bytes.").arg(bytes.size()));
    }

    void statistics()
    {
        const auto bytes = selectedBytes(left());
        if (bytes.isEmpty()) return;
        const auto offset = start();
        int counts[256] = {};
        int printable = 0, changed = 0, distinct = 0;
        for (int i = 0; i < bytes.size(); ++i) {
            const uchar byte = uchar(bytes.at(i));
            ++counts[byte];
            if (byte >= 32 && byte <= 126) ++printable;
            if (snapshot().differs(offset + i)) ++changed;
        }
        double entropy = 0;
        for (int count : counts) {
            if (!count) continue;
            ++distinct;
            const double frequency = double(count) / bytes.size();
            entropy -= frequency * std::log2(frequency);
        }
        message(tr("%1 bytes • %2 changed • %3 printable • %4 distinct • %5 bits/byte")
            .arg(bytes.size()).arg(changed).arg(printable).arg(distinct).arg(entropy, 0, 'f', 3));
    }

    QByteArray readAtCursor(bool side) const
    {
        if (current() >= snapshot().size(side)) return {};
        return snapshot().read(side, current(), 8);
    }
    template<typename T>
    T unsignedValue(const QByteArray &bytes) const
    {
        return m_bigEndian ? qFromBigEndian<T>(bytes.constData()) : qFromLittleEndian<T>(bytes.constData());
    }

    QString decode(bool side) const
    {
        const auto bytes = readAtCursor(side);
        if (bytes.isEmpty()) return tr("Unavailable");
        const uchar first = uchar(bytes.front());
        QString value = tr("Bits %1 • u8 %2 • i8 %3").arg(QString::number(first, 2).rightJustified(8, '0'))
            .arg(first).arg(qint8(first));
        if (bytes.size() >= 2) {
            const auto n = unsignedValue<quint16>(bytes);
            value += tr(" • u16 %1 • i16 %2").arg(n).arg(qint16(n));
        }
        if (bytes.size() >= 4) {
            const auto n = unsignedValue<quint32>(bytes);
            float f;
            std::memcpy(&f, &n, sizeof(f));
            value += tr(" • u32 %1 • i32 %2 • f32 %3").arg(n).arg(qint32(n)).arg(f, 0, 'g', 9);
        }
        if (bytes.size() >= 8) {
            const auto n = unsignedValue<quint64>(bytes);
            double d;
            std::memcpy(&d, &n, sizeof(d));
            value += tr(" • u64 %1 • i64 %2 • f64 %3").arg(n).arg(qint64(n)).arg(d, 0, 'g', 17);
        }
        return value;
    }
    void inspect()
    {
        if (m_inspector->isHidden() || !m_session || !snapshot().isLoaded()) return;
        const QString order = m_bigEndian ? "BE" : "LE";
        m_inspector->setText(tr("Left (%1)  %2\nRight (%1)  %3").arg(order, decode(true), decode(false)));
    }

    QString preview(bool side, qint64 offset, qint64 count) const
    {
        if (offset >= snapshot().size(side)) return tr("EOF");
        const auto bytes = snapshot().read(side, offset, int(qMin<qint64>(count, 8)));
        if (bytes.isEmpty()) return tr("Read error");
        return hex(bytes) + (bytes.size() == count ? QString() :
            offset + bytes.size() == snapshot().size(side) ? " EOF" : " ...");
    }

    void refreshList()
    {
        if (m_list->isHidden() || !m_session || !snapshot().isLoaded()) return;
        const qint64 total = m_individual ? snapshot().differentBytes() : snapshot().differenceRegions();
        const int shown = int(qMin<qint64>(256, total));
        m_list->horizontalHeaderItem(0)->setText(tr("Offset (%1 of %2)").arg(shown).arg(total));
        m_list->setRowCount(shown);
        auto region = snapshot().firstDifference();
        for (int row = 0; row < shown; ++row) {
            const auto count = m_individual ? 1 : region.length;
            auto *offset = new QTableWidgetItem(address(region.offset));
            auto *size = new QTableWidgetItem(QString::number(count));
            offset->setData(Qt::UserRole, region.offset);
            size->setData(Qt::UserRole, count);
            m_list->setItem(row, 0, offset);
            m_list->setItem(row, 1, size);
            m_list->setItem(row, 2, new QTableWidgetItem(preview(true, region.offset, count)));
            m_list->setItem(row, 3, new QTableWidgetItem(preview(false, region.offset, count)));
            region.offset += count;
            region.length -= count;
            if (region.length == 0 && row + 1 < shown) region = snapshot().nextDifference(region.offset);
        }
    }
    void report()
    {
        if (snapshot().differenceRegions() > 4096) {
            message(tr("The CSV report supports up to 4096 regions. Nothing copied."));
            return;
        }
        QString csv = "Offset,Length,LeftFirst8,RightFirst8\r\n";
        auto region = snapshot().firstDifference();
        while (region.isValid()) {
            csv += QStringLiteral("%1,%2,%3,%4\r\n").arg(region.offset).arg(region.length)
                .arg(preview(true, region.offset, region.length), preview(false, region.offset, region.length));
            region = snapshot().nextDifference(region.offset + region.length);
        }
        QApplication::clipboard()->setText(csv);
    }

    QPointer<HexCompareSession> m_session;
    QLabel *m_feedback;
    QLabel *m_inspector;
    QTableWidget *m_list;
    QMap<qint64, qint64> m_marks;
    qint64 m_anchor = -1;
    quint64 m_generation = 0;
    bool m_extending = false;
    bool m_alignedSelection = false;
    bool m_individual = false;
    bool m_bigEndian = false;
};

}
#endif
