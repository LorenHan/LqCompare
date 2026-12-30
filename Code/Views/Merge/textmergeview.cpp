#include "textmergeview.h"
#include "textmergesession.h"
#include "confirmedsavepath.h"
#include "mergesaveapproval.h"
#include "../Text/edittools.h"

#include <QApplication>
#include <QClipboard>
#include <QInputDialog>
#include <QMenu>
#include <QToolButton>

#include <QAction>
#include <QCheckBox>
#include <QDialog>
#include <QDialogButtonBox>
#include <QFileDialog>
#include <QFontDatabase>
#include <QKeyEvent>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QMessageBox>
#include <QMouseEvent>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QScrollBar>
#include <QScopedValueRollback>
#include <QSignalBlocker>
#include <QSplitter>
#include <QTextBlock>
#include <QTextCursor>
#include <QTextDocument>
#include <QTimer>
#include <QToolBar>
#include <QVBoxLayout>
#include <functional>

namespace LqCompare {
namespace {
QString mergeEditorText(const QPlainTextEdit *editor)
{
    // 保留原文中的不换行空格，只有 Qt 段落分隔符应还原成换行。
    QString text = editor->document()->toRawText();
    return text.replace(QChar::ParagraphSeparator, QLatin1Char('\n'));
}

// A click on the caret itself does not emit cursorPositionChanged, but must
// still select this source's block if the output or another pane moved.
class MergeSourcePane : public QPlainTextEdit {
public:
    explicit MergeSourcePane(QWidget *parent) : QPlainTextEdit(parent) {}
    std::function<void()> clicked;
protected:
    void mouseReleaseEvent(QMouseEvent *event) override {
        QPlainTextEdit::mouseReleaseEvent(event);
        if (event->button() == Qt::LeftButton && clicked) clicked();
    }
};

class MergeEditor : public QPlainTextEdit {
public:
    explicit MergeEditor(TextMergeSession *session, QWidget *parent) : QPlainTextEdit(parent), m_session(session) {}
protected:
    bool event(QEvent *event) override {
        if (m_session && !m_session->usesLocalShortcuts() && event->type() == QEvent::ShortcutOverride) {
            auto *key = static_cast<QKeyEvent *>(event);
            if (key->matches(QKeySequence::Undo) || key->matches(QKeySequence::Redo)) {
                // QPlainTextEdit accepts these even when its native undo stack
                // is disabled. Let the window's command binding handle them.
                event->ignore();
                return false;
            }
        }
        return QPlainTextEdit::event(event);
    }
    void keyPressEvent(QKeyEvent *event) override {
        if (m_session && m_session->usesLocalShortcuts()) {
            if (event->matches(QKeySequence::Undo)) { m_session->undo(); return; }
            if (event->matches(QKeySequence::Redo)) { m_session->redo(); return; }
        }
        QPlainTextEdit::keyPressEvent(event);
    }
private:
    QPointer<TextMergeSession> m_session;
};
QTextEdit::ExtraSelection selection(QPlainTextEdit *edit, int start, int length, const QColor &color)
{
    QTextEdit::ExtraSelection value;
    value.cursor = QTextCursor(edit->document());
    const int last = qMax(0, edit->document()->characterCount() - 1);
    value.cursor.setPosition(qBound(0, start, last));
    value.cursor.setPosition(qBound(0, start + length, last), QTextCursor::KeepAnchor);
    value.format.setBackground(color);
    value.format.setProperty(QTextFormat::FullWidthSelection, true);
    return value;
}
int linePosition(QPlainTextEdit *edit, int line)
{
    const auto block = edit->document()->findBlockByNumber(line);
    return block.isValid() ? block.position() : edit->document()->characterCount() - 1;
}
}
TextMergeView::TextMergeView(TextMergeSession *session, QWidget *parent)
    : QWidget(parent), m_session(session)
{
    auto *layout = new QVBoxLayout(this);
    layout->setContentsMargins(6, 6, 6, 6);
    auto *bar = new QToolBar(this);
    bar->setObjectName(QStringLiteral("mergeActions"));
    layout->addWidget(bar);
    auto action = [&](const QString &label, const QString &name) {
        auto *result = bar->addAction(label); result->setObjectName(name); return result;
    };
    auto *previous = action(tr("Previous conflict"), QStringLiteral("mergePreviousConflict"));
    auto *next = action(tr("Next conflict"), QStringLiteral("mergeNextConflict"));
    connect(previous, &QAction::triggered, session, &TextMergeSession::previousConflict);
    connect(next, &QAction::triggered, session, &TextMergeSession::nextConflict);
    bar->addSeparator();
    auto resolve = [&](const QString &label, const QString &name, Merge::Resolution choice) {
        auto *result = action(label, name);
        connect(result, &QAction::triggered, this, [this, choice] {
            if (!m_session) return;
            QString error;
            if (!m_session->resolveCurrent(choice, &error)) showError(error);
        });
        return result;
    };
    m_acceptLeft = resolve(tr("Use left"), QStringLiteral("mergeAcceptLeft"), Merge::Resolution::Left);
    m_acceptRight = resolve(tr("Use right"), QStringLiteral("mergeAcceptRight"), Merge::Resolution::Right);
    m_acceptBase = resolve(tr("Use base"), QStringLiteral("mergeAcceptBase"), Merge::Resolution::Base);
    m_leftRight = resolve(tr("Left then right"), QStringLiteral("mergeAcceptLeftRight"), Merge::Resolution::LeftThenRight);
    m_rightLeft = resolve(tr("Right then left"), QStringLiteral("mergeAcceptRightLeft"), Merge::Resolution::RightThenLeft);
    m_resolve = resolve(tr("Mark resolved"), QStringLiteral("mergeMarkResolved"), Merge::Resolution::Manual);
    m_reopen = resolve(tr("Reopen conflict"), QStringLiteral("mergeReopenConflict"), Merge::Resolution::Unresolved);
    auto *editBar = new QToolBar(this);
    layout->addWidget(editBar);
    m_undo = editBar->addAction(tr("Undo")); m_undo->setObjectName(QStringLiteral("mergeUndo"));
    m_redo = editBar->addAction(tr("Redo")); m_redo->setObjectName(QStringLiteral("mergeRedo"));
    connect(m_undo, &QAction::triggered, session, &TextMergeSession::undo);
    connect(m_redo, &QAction::triggered, session, &TextMergeSession::redo);
    editBar->addSeparator();
    m_save = editBar->addAction(tr("Save merge output")); m_save->setObjectName(QStringLiteral("mergeSave"));
    m_save->setShortcutContext(Qt::WidgetWithChildrenShortcut);
    m_save->setAutoRepeat(false);
    addAction(m_save);
    auto *saveAs = editBar->addAction(tr("Save as…"));
    saveAs->setObjectName(QStringLiteral("mergeSaveAs"));
    connect(m_save, &QAction::triggered, this, [this] { saveOutput(false); });
    connect(saveAs, &QAction::triggered, this, [this] { saveOutput(true); });
    auto *showBase = editBar->addAction(tr("Show base"));
    showBase->setCheckable(true); showBase->setChecked(true);
    showBase->setObjectName(QStringLiteral("mergeShowBase"));
    editBar->addSeparator();
    const auto searchAction = [&](const QString &label, const QString &name) {
        auto *item = editBar->addAction(label);
        item->setObjectName(name);
        item->setShortcutContext(Qt::WidgetWithChildrenShortcut);
        item->setAutoRepeat(false);
        addAction(item);
        return item;
    };
    m_find = searchAction(tr("Find…"), QStringLiteral("mergeFind"));
    m_findNext = searchAction(tr("Find next"), QStringLiteral("mergeFindNext"));
    m_findPrevious = searchAction(tr("Find previous"), QStringLiteral("mergeFindPrevious"));
    connect(m_find, &QAction::triggered, this, &TextMergeView::promptFind);
    connect(m_findNext, &QAction::triggered, this, [this] { repeatFind(false); });
    connect(m_findPrevious, &QAction::triggered, this, [this] { repeatFind(true); });
    connect(session, &TextMergeSession::localShortcutsChanged, this, &TextMergeView::setUseLocalShortcuts);
    setUseLocalShortcuts(session->usesLocalShortcuts());
    auto *main = new QSplitter(Qt::Horizontal, this);
    layout->addWidget(main, 1);
    m_conflicts = new QListWidget(main);
    m_conflicts->setObjectName(QStringLiteral("mergeConflictList"));
    m_conflicts->setMinimumWidth(160);
    auto *panes = new QSplitter(Qt::Horizontal, main);
    auto pane = [&](const QString &role, const QString &path, const QString &name, bool output,
                    QPlainTextEdit **editor) {
        auto *container = new QWidget(panes);
        auto *column = new QVBoxLayout(container);
        column->setContentsMargins(2, 0, 2, 0);
        auto *label = new QLabel(role + QStringLiteral("\n") + path, container);
        label->setWordWrap(true); label->setTextInteractionFlags(Qt::TextSelectableByMouse);
        label->setTextFormat(Qt::PlainText);
        column->addWidget(label);
        if (output) *editor = new MergeEditor(session, container);
        else {
            auto *source = new MergeSourcePane(container);
            *editor = source;
            const auto navigate = [this, source] { selectSourcePosition(source); };
            source->clicked = navigate;
            connect(source, &QPlainTextEdit::cursorPositionChanged, this, navigate);
        }
        (*editor)->setObjectName(name);
        (*editor)->setReadOnly(!output);
        // Read-only Qt editors normally allow only mouse selection. Keep the
        // inputs non-editable, but support ordinary keyboard caret navigation.
        if (!output) (*editor)->setTextInteractionFlags(Qt::TextSelectableByMouse | Qt::TextSelectableByKeyboard);
        (*editor)->setLineWrapMode(QPlainTextEdit::NoWrap);
        (*editor)->setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
        column->addWidget(*editor, 1);
        if (output) m_outputLabel = label;
        return container;
    };
    pane(tr("LEFT · read only"), session->leftPath(), QStringLiteral("mergeLeftPane"), false, &m_left);
    m_baseContainer = pane(tr("BASE · read only"), session->basePath(), QStringLiteral("mergeBasePane"), false, &m_base);
    pane(tr("RIGHT · read only"), session->rightPath(), QStringLiteral("mergeRightPane"), false, &m_right);
    pane(tr("MERGED OUTPUT · editable"), session->outputPath(), QStringLiteral("mergeOutputPane"), true, &m_output);
    // The result is the initial target if no pane has been chosen yet.
    // Subsequent real focus/clicks keep the last visible pane across Ribbon
    // or toolbar actions. Peer navigation never changes the active target.
    m_findPane = m_output;
    for (auto *editor : {m_left, m_base, m_right, m_output}) {
        editor->installEventFilter(this);
        editor->viewport()->installEventFilter(this);
    }
    m_output->setUndoRedoEnabled(false);
    addTools(editBar);
    main->setStretchFactor(0, 0); main->setStretchFactor(1, 1);
    main->setSizes({190, 1000});
    connect(showBase, &QAction::toggled, this, [this](bool show) {
        const bool wasTarget = m_findPane == m_base;
        m_baseContainer->setVisible(show);
        // Do not redirect the last Base search to another pane merely
        // because Qt moved keyboard focus while hiding it.
        if (!show && wasTarget) m_findPane = nullptr;
    });
    m_status = new QLabel(this);
    m_status->setWordWrap(true); m_status->setTextFormat(Qt::PlainText);
    m_status->setObjectName(QStringLiteral("mergeStatus"));
    layout->addWidget(m_status);
    connect(session, &TextMergeSession::statusTextChanged, m_status, &QLabel::setText);
    connect(session, &TextMergeSession::mergeChanged, this, &TextMergeView::refresh);
    connect(session, &TextMergeSession::outputPathChanged, this, &TextMergeView::refresh);
    connect(session, &TextMergeSession::dirtyChanged, this, &TextMergeView::refresh);
    connect(session, &TextMergeSession::stateChanged, this, [this](CompareSession::State state) {
        setEnabled(state != CompareSession::State::Closed); refresh();
    });
    connect(session, &QObject::destroyed, this, [this] { setEnabled(false); });
    connect(session, &TextMergeSession::currentBlockChanged, this, [this] { if (!m_refreshing) { refresh(); highlight(true); } });
    connect(m_conflicts, &QListWidget::currentRowChanged, this, [this](int row) {
        if (m_refreshing || !m_session || row < 0) return;
        m_session->selectBlock(m_conflicts->item(row)->data(Qt::UserRole).toInt());
    });
    connect(m_conflicts, &QListWidget::itemDoubleClicked, this, [this](QListWidgetItem *item) {
        // 当前条目被再次双击时，行号没有变化，但各窗格可能已经滚离冲突。
        if (m_session && !m_refreshing) m_session->selectBlock(item->data(Qt::UserRole).toInt());
    });
    connect(m_output, &QPlainTextEdit::textChanged, this, [this] {
        if (m_refreshing || !m_session) return;
        QString error;
        bool accepted;
        {
            // The edit changes block ranges. Remap the caret only after those
            // ranges are current, without navigating to the selected block's
            // beginning or refreshing the view using the previous selection.
            const QScopedValueRollback<bool> refreshing(m_refreshing, true);
            accepted = m_session->setOutputText(mergeEditorText(m_output), &error);
            if (accepted && m_session)
                m_session->selectOutputPosition(m_output->textCursor().position());
        }
        refresh();
        if (!accepted) showError(error);
    });
    connect(m_output, &QPlainTextEdit::cursorPositionChanged, this, [this] {
        if (m_refreshing || !m_session) return;
        // Qt can move the caret before emitting textChanged. A newer editor
        // revision still has the old session ranges; the textChanged handler
        // will select against the updated ranges instead.
        if (m_output->document()->revision() != m_outputRevision) return;
        {
            const QScopedValueRollback<bool> refreshing(m_refreshing, true);
            m_session->selectOutputPosition(m_output->textCursor().position());
        }
        // Only repaint here. Re-selecting in a queued callback could undo an
        // explicit conflict-list or toolbar navigation performed in between.
        QTimer::singleShot(0, this, [this] { refresh(); });
    });
    refresh();
    highlight(true);
}
void TextMergeView::addTools(QToolBar *bar)
{
    auto *menu = new QMenu(tr("Merge tools"), bar);
    menu->setObjectName(QStringLiteral("mergeTools"));
    bar->addAction(menu->menuAction());
    if (auto *button = qobject_cast<QToolButton *>(bar->widgetForAction(menu->menuAction())))
        button->setPopupMode(QToolButton::InstantPopup);
    addEditorTools(menu->addMenu(tr("Edit output")), m_output);
    const auto command = [menu](const QString &label, const QString &name) {
        auto *action = menu->addAction(label);
        action->setObjectName(name);
        return action;
    };
    auto *first = command(tr("First conflict"), QStringLiteral("mergeFirstConflict"));
    auto *last = command(tr("Last conflict"), QStringLiteral("mergeLastConflict"));
    connect(first, &QAction::triggered, m_session.data(), &TextMergeSession::firstConflict);
    connect(last, &QAction::triggered, m_session.data(), &TextMergeSession::lastConflict);
    connect(command(tr("Go to conflict…"), QStringLiteral("mergeGoToConflict")), &QAction::triggered,
            this, &TextMergeView::goToConflict);
    connect(command(tr("Go to line in active pane…"), QStringLiteral("mergeGoToLine")), &QAction::triggered,
            this, &TextMergeView::goToLine);
    auto *include = command(tr("Navigate resolved conflicts too"), QStringLiteral("mergeIncludeResolved"));
    include->setCheckable(true);
    connect(include, &QAction::toggled, m_session.data(), &TextMergeSession::setIncludeResolved);
    auto *advance = command(tr("Advance after resolving"), QStringLiteral("mergeAutoAdvance"));
    advance->setCheckable(true);
    connect(advance, &QAction::toggled, m_session.data(), &TextMergeSession::setAutoAdvance);
    auto *filter = command(tr("List unresolved conflicts only"), QStringLiteral("mergeUnresolvedOnly"));
    filter->setCheckable(true);
    connect(filter, &QAction::toggled, this, [this](bool enabled) {
        m_unresolvedOnly = enabled;
        refresh();
    });
    auto *report = command(tr("Copy conflict summary"), QStringLiteral("mergeCopySummary"));
    connect(report, &QAction::triggered, this, [this] {
        if (!m_session || m_session->state() != CompareSession::State::Open) return;
        const auto &blocks = m_session->mergeResult().blocks;
        const auto &ranges = m_session->outputRanges();
        QString summary = QStringLiteral("Conflict\tLeft line\tRight line\tStatus\tEdited\n");
        int ordinal = 0;
        for (int i = 0; i < blocks.size(); ++i) {
            if (blocks[i].kind != Merge::Kind::Conflict) continue;
            summary += QStringLiteral("%1\t%2\t%3\t%4\t%5\n")
                .arg(++ordinal).arg(blocks[i].leftStart + 1).arg(blocks[i].rightStart + 1)
                .arg(ranges[i].resolution == Merge::Resolution::Unresolved ? QStringLiteral("Unresolved") : QStringLiteral("Resolved"))
                .arg(ranges[i].manuallyEdited ? QStringLiteral("Yes") : QStringLiteral("No"));
        }
        QApplication::clipboard()->setText(summary);
        m_session->setStatusText(tr("Copied %1 conflicts as tab-separated text.").arg(ordinal));
    });
    menu->addSeparator();
    auto *whitespace = command(tr("Show spaces and tabs"), QStringLiteral("mergeShowWhitespace"));
    whitespace->setCheckable(true);
    connect(whitespace, &QAction::toggled, this, [this](bool show) {
        for (auto *pane : {m_left, m_base, m_right, m_output}) {
            auto option = pane->document()->defaultTextOption();
            auto flags = option.flags();
            flags.setFlag(QTextOption::ShowTabsAndSpaces, show);
            option.setFlags(flags);
            pane->document()->setDefaultTextOption(option);
        }
    });
    auto *wrap = command(tr("Wrap long lines"), QStringLiteral("mergeWrap"));
    wrap->setCheckable(true);
    connect(wrap, &QAction::toggled, this, [this](bool enabled) {
        for (auto *pane : {m_left, m_base, m_right, m_output})
            pane->setLineWrapMode(enabled ? QPlainTextEdit::WidgetWidth : QPlainTextEdit::NoWrap);
    });
    connect(command(tr("Tab width…"), QStringLiteral("mergeTabWidth")), &QAction::triggered, this, [this] {
        const QPointer<TextMergeView> owner(this);
        const int space = qMax(1, m_output->fontMetrics().horizontalAdvance(QLatin1Char(' ')));
        bool accepted = false;
        const int width = QInputDialog::getInt(this, tr("Tab width"), tr("Columns per tab stop"),
            qBound(1, qRound(m_output->tabStopDistance() / space), 16), 1, 16, 1, &accepted);
        if (!owner || !accepted) return;
        for (auto *pane : {m_left, m_base, m_right, m_output})
            pane->setTabStopDistance(width * pane->fontMetrics().horizontalAdvance(QLatin1Char(' ')));
    });
}

void TextMergeView::goToConflict()
{
    if (!m_session || m_session->state() != CompareSession::State::Open) return;
    const int total = m_session->mergeResult().conflictCount();
    if (!total) { m_session->setStatusText(tr("No conflicts.")); return; }
    QPointer<TextMergeSession> session(m_session);
    bool accepted = false;
    const int number = QInputDialog::getInt(this, tr("Go to conflict"), tr("Conflict number"), 1, 1, total, 1, &accepted);
    if (accepted && session) session->goToConflict(number);
}

void TextMergeView::goToLine()
{
    QPointer<QPlainTextEdit> pane(activeFindPane());
    if (!pane) return;
    const QPointer<TextMergeView> owner(this);
    bool accepted = false;
    const int line = QInputDialog::getInt(this, tr("Go to line"), tr("Line number in %1 pane").arg(findPaneName(pane)),
        pane->textCursor().blockNumber() + 1, 1, pane->blockCount(), 1, &accepted);
    if (!owner || !pane || !accepted || activeFindPane() != pane || line > pane->blockCount()) return;
    const QTextCursor cursor(pane->document()->findBlockByNumber(line - 1));
    pane->setTextCursor(cursor);
    if (pane == m_output) m_session->selectOutputPosition(cursor.position());
    else selectSourcePosition(pane);
    pane->centerCursor();
    pane->setFocus();
}

void TextMergeView::setUseLocalShortcuts(bool enabled)
{
    m_save->setShortcut(enabled ? QKeySequence(QKeySequence::Save) : QKeySequence());
    m_find->setShortcut(enabled ? QKeySequence(QKeySequence::Find) : QKeySequence());
    m_findNext->setShortcut(enabled ? QKeySequence(Qt::Key_F3) : QKeySequence());
    m_findPrevious->setShortcut(enabled ? QKeySequence(Qt::SHIFT | Qt::Key_F3) : QKeySequence());
    updateFindActions();
}
void TextMergeView::updateFindActions()
{
    const bool open = m_session && m_session->state() == CompareSession::State::Open;
    m_find->setEnabled(open);
    m_findNext->setEnabled(open && hasSearchText());
    m_findPrevious->setEnabled(open && hasSearchText());
}

bool TextMergeView::eventFilter(QObject *watched, QEvent *event)
{
    const bool focusOrClick = event->type() == QEvent::FocusIn || event->type() == QEvent::MouseButtonPress;
    bool deliberateKey = event->type() == QEvent::KeyPress;
    if (event->type() == QEvent::ShortcutOverride) {
        const auto *key = static_cast<QKeyEvent *>(event);
        deliberateKey = key->matches(QKeySequence::Find)
            || (key->key() == Qt::Key_F3 && (key->modifiers() == Qt::NoModifier || key->modifiers() == Qt::ShiftModifier));
    }
    if (focusOrClick || deliberateKey) {
        for (auto *pane : {m_left, m_base, m_right, m_output}) {
            if (pane && pane->isVisible() && (watched == pane || watched == pane->viewport())
                && (focusOrClick || pane->hasFocus())) m_findPane = pane;
        }
    }
    return QWidget::eventFilter(watched, event);
}

QPlainTextEdit *TextMergeView::activeFindPane() const
{
    return m_session && m_session->state() == CompareSession::State::Open && m_findPane
        && m_findPane->isVisible() && !m_refreshing ? m_findPane : nullptr;
}

QString TextMergeView::findPaneName(QPlainTextEdit *pane) const
{
    return pane == m_left ? tr("left") : pane == m_right ? tr("right")
        : pane == m_base ? tr("base") : tr("output");
}

void TextMergeView::promptFind()
{
    QPointer<QPlainTextEdit> pane(activeFindPane());
    if (!pane) {
        if (m_session && m_session->state() == CompareSession::State::Open)
            m_session->setStatusText(tr("Choose a visible merge pane before finding text."));
        return;
    }
    const QPointer<TextMergeView> owner(this);
    // Heap ownership also makes it safe if the original session/view closes
    // during the native modal loop. Never apply its query to another pane.
    QPointer<QDialog> dialog(new QDialog(this));
    dialog->setObjectName(QStringLiteral("textFindDialog"));
    dialog->setWindowTitle(tr("Find in %1 merge pane").arg(findPaneName(pane.data())));
    auto *layout = new QVBoxLayout(dialog.data());
    auto *label = new QLabel(tr("Find in %1 merge pane:").arg(findPaneName(pane.data())), dialog.data());
    auto *input = new QLineEdit(dialog.data());
    input->setObjectName(QStringLiteral("findTextInput"));
    const auto cursor = pane->textCursor();
    QString initial = m_searchText;
    if (cursor.hasSelection() && !cursor.selectedText().contains(QChar::ParagraphSeparator))
        initial = cursor.selectedText();
    input->setText(initial);
    label->setBuddy(input);
    layout->addWidget(label);
    layout->addWidget(input);
    auto *matchCase = new QCheckBox(tr("Match case"), dialog.data());
    matchCase->setObjectName(QStringLiteral("findMatchCase"));
    matchCase->setChecked(m_searchCaseSensitive);
    layout->addWidget(matchCase);
    auto *whole = new QCheckBox(tr("Whole words"), dialog.data());
    whole->setObjectName(QStringLiteral("findWholeWords"));
    whole->setChecked(m_searchWholeWords);
    layout->addWidget(whole);
    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, dialog.data());
    buttons->button(QDialogButtonBox::Ok)->setDefault(true);
    layout->addWidget(buttons);
    connect(buttons, &QDialogButtonBox::accepted, dialog.data(), &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, dialog.data(), &QDialog::reject);
    input->setFocus(Qt::OtherFocusReason);
    input->selectAll();
    const int result = dialog->exec();
    if (!dialog) return;
    const QString text = input->text();
    const bool caseSensitive = matchCase->isChecked();
    const bool wholeWords = whole->isChecked();
    delete dialog.data();
    if (!owner || result != QDialog::Accepted || text.isEmpty() || !pane
        || owner->activeFindPane() != pane.data()) return;
    const bool first = !owner->hasSearchText();
    // An explicit nonempty query is remembered even on a miss. Cancel and
    // an accepted empty input leave both the previous query and mode alone.
    owner->m_searchText = text;
    owner->m_searchCaseSensitive = caseSensitive;
    owner->m_searchWholeWords = wholeWords;
    owner->updateFindActions();
    if (first) emit owner->searchAvailabilityChanged();
    if (owner && pane && owner->activeFindPane() == pane.data())
        owner->findInPane(pane.data(), text, false, caseSensitive);
}

void TextMergeView::repeatFind(bool backward)
{
    if (!hasSearchText()) return;
    auto *pane = activeFindPane();
    if (!pane) {
        if (m_session && m_session->state() == CompareSession::State::Open)
            m_session->setStatusText(tr("Choose a visible merge pane before finding text."));
        return;
    }
    findInPane(pane, m_searchText, backward, m_searchCaseSensitive);
}

bool TextMergeView::findInPane(QPlainTextEdit *pane, const QString &text, bool backward, bool caseSensitive)
{
    if (pane != activeFindPane() || !pane || text.isEmpty()) return false;
    const auto &source = pane == m_left ? m_session->leftDocument()
        : pane == m_right ? m_session->rightDocument()
        : pane == m_base ? m_session->baseDocument() : m_session->outputDocument();
    // The session owns the real text/EOL representation. Verify the exact
    // UTF-16 editor mapping rather than searching the display or Qt's
    // whitespace-folding QTextDocument::find.
    const QString raw = source.normalizedText();
    if (pane->document()->characterCount() - 1 != raw.size() || mergeEditorText(pane) != raw) {
        m_session->setStatusText(tr("The %1 merge pane is not ready for an exact text search.").arg(findPaneName(pane)));
        return false;
    }
    if (text.contains(QLatin1Char('\n')) || text.contains(QLatin1Char('\r'))
        || text.contains(QChar::ParagraphSeparator)) {
        m_session->setStatusText(tr("Enter a single-line literal search in the %1 merge pane.").arg(findPaneName(pane)));
        return false;
    }
    const auto cursor = pane->textCursor();
    const auto sensitivity = caseSensitive ? Qt::CaseSensitive : Qt::CaseInsensitive;
    const int length = text.size();
    const int origin = backward ? cursor.selectionStart() : cursor.selectionEnd();
    const auto search = [&](int from) {
        int found = backward ? (from < length ? -1 : raw.lastIndexOf(text, from - length, sensitivity))
                             : raw.indexOf(text, from, sensitivity);
        while (m_searchWholeWords && found >= 0 && !wholeWordAt(raw, found, length)) {
            found = backward ? (found == 0 ? -1 : raw.lastIndexOf(text, found - 1, sensitivity))
                             : raw.indexOf(text, found + 1, sensitivity);
        }
        return found;
    };
    int found = search(origin);
    const bool wrapped = found < 0;
    if (wrapped) found = search(backward ? raw.size() : 0);
    if (found < 0) {
        m_session->setStatusText(tr("Text not found in the %1 merge pane: %2").arg(findPaneName(pane), text));
        return false;
    }
    const int end = found + length;
    QTextCursor match(pane->document());
    match.setPosition(found);
    match.setPosition(end, QTextCursor::KeepAnchor);
    if (pane == m_output) {
        // The ordinary caret lookup deliberately retains a co-positioned
        // zero-width conflict. A text search has an actual nonempty range:
        // only one positive range containing the complete match may own it.
        // Cross-range or unmapped hits clear the active decision instead.
        int target = -1;
        const auto &ranges = m_session->outputRanges();
        for (int i = 0; i < ranges.size(); ++i) {
            const auto &range = ranges[i];
            if (range.length <= 0 || range.start >= end || range.start + range.length <= found) continue;
            if (target >= 0 || range.start > found || range.start + range.length < end) {
                target = -1;
                break;
            }
            target = i;
        }
        const bool moved = target != m_session->currentBlock();
        {
            const QScopedValueRollback<bool> refreshing(m_refreshing, true);
            pane->setTextCursor(match);
            if (moved) {
                if (target >= 0) m_session->selectBlock(target);
                else m_session->clearBlockSelection();
            }
        }
        refresh();
        if (moved) highlight(true, pane);
    } else {
        // Select the exact original-row owner explicitly even if Qt did not
        // emit cursorPositionChanged for an already-selected match.
        {
            const QScopedValueRollback<bool> refreshing(m_refreshing, true);
            pane->setTextCursor(match);
        }
        selectSourcePosition(pane);
    }
    pane->ensureCursorVisible();
    pane->setFocus();
    m_session->setStatusText(wrapped
        ? tr("Search wrapped to the %1 of the %2 merge pane.")
              .arg(backward ? tr("end") : tr("start"), findPaneName(pane))
        : tr("Found text in the %1 merge pane.").arg(findPaneName(pane)));
    return true;
}

void TextMergeView::refresh()
{
    if (!m_session || m_refreshing) return;
    m_refreshing = true;
    auto setText = [](QPlainTextEdit *editor, const QString &text) {
        if (mergeEditorText(editor) == text) return;
        const QSignalBlocker blocker(editor);
        const int cursor = editor->textCursor().position();
        const int scroll = editor->verticalScrollBar()->value();
        editor->setPlainText(text);
        auto next = editor->textCursor(); next.setPosition(qMin(cursor, text.size())); editor->setTextCursor(next);
        editor->verticalScrollBar()->setValue(scroll);
    };
    setText(m_left, m_session->leftDocument().normalizedText());
    setText(m_base, m_session->baseDocument().normalizedText());
    setText(m_right, m_session->rightDocument().normalizedText());
    setText(m_output, m_session->outputText());
    // The editor text and the session's output/ranges now have this revision.
    m_outputRevision = m_output->document()->revision();
    m_outputLabel->setText(tr("MERGED OUTPUT · editable\n%1").arg(m_session->outputPath().isEmpty() ? tr("Choose a path when saving") : m_session->outputPath()));
    m_status->setText(m_session->statusText());
    const QSignalBlocker listSignals(m_conflicts);
    m_conflicts->setCurrentRow(-1);
    const auto &blocks = m_session->mergeResult().blocks;
    const auto &ranges = m_session->outputRanges();
    const int current = m_session->currentBlock();
    int number = 0;
    int row = 0;
    for (int i = 0; i < blocks.size(); ++i) {
        if (blocks[i].kind != Merge::Kind::Conflict) continue;
        const bool unresolved = ranges[i].resolution == Merge::Resolution::Unresolved;
        ++number;
        if (m_unresolvedOnly && !unresolved) continue;
        // 保留条目对象，使第一击触发的刷新不会丢掉后续双击事件。
        auto *item = m_conflicts->item(row++);
        if (!item) item = new QListWidgetItem(m_conflicts);
        item->setText(tr("%1. %2\nLeft %3 · Right %4%5")
            .arg(number).arg(unresolved ? tr("Unresolved") : tr("Resolved"))
            .arg(blocks[i].leftStart + 1).arg(blocks[i].rightStart + 1)
            .arg(ranges[i].manuallyEdited ? tr(" · edited") : QString()));
        item->setData(Qt::UserRole, i);
        item->setForeground(unresolved ? QColor(160, 50, 20) : QColor(25, 120, 65));
        if (current == i) m_conflicts->setCurrentItem(item);
    }
    while (m_conflicts->count() > row) delete m_conflicts->takeItem(m_conflicts->count() - 1);
    const bool open = m_session->state() == CompareSession::State::Open;
    const bool selected = open && current >= 0 && current < blocks.size();
    const bool conflict = selected && blocks[current].kind == Merge::Kind::Conflict;
    m_acceptLeft->setEnabled(m_session->canChooseCurrentSource(Merge::Resolution::Left));
    m_acceptRight->setEnabled(m_session->canChooseCurrentSource(Merge::Resolution::Right));
    m_acceptBase->setEnabled(m_session->canChooseCurrentSource(Merge::Resolution::Base));
    m_leftRight->setEnabled(m_session->canChooseCurrentSource(Merge::Resolution::LeftThenRight));
    m_rightLeft->setEnabled(m_session->canChooseCurrentSource(Merge::Resolution::RightThenLeft));
    const QString choiceHint = selected && ranges[current].manualGroup
        ? tr("Manual editing joined several blocks. Undo that edit or review and mark resolved.") : QString();
    for (auto *choice : {m_acceptLeft, m_acceptRight, m_acceptBase, m_leftRight, m_rightLeft})
        choice->setToolTip(choiceHint);
    m_resolve->setEnabled(conflict && ranges[current].resolution == Merge::Resolution::Unresolved);
    m_reopen->setEnabled(conflict && ranges[current].resolution != Merge::Resolution::Unresolved);
    m_undo->setEnabled(m_session->canUndo()); m_redo->setEnabled(m_session->canRedo());
    m_save->setEnabled(m_session->canSave());
    updateFindActions();
    m_output->setReadOnly(!open);
    highlight(false);
    m_refreshing = false;
}
void TextMergeView::selectSourcePosition(QPlainTextEdit *source)
{
    if (m_refreshing || !m_session || !m_output || m_session->state() != CompareSession::State::Open)
        return;

    const bool left = source == m_left;
    const bool right = source == m_right;
    const auto &document = left ? m_session->leftDocument()
        : right ? m_session->rightDocument() : m_session->baseDocument();
    const auto &lines = document.lines();
    const auto cursor = source->textCursor();
    const int line = cursor.blockNumber();
    int target = -1;
    // Merge inputs reject literal paragraph separators. Our normalized display
    // has one Qt block per original line, plus a phantom block after a final
    // terminator. Verify that mapping rather than assigning empty or ambiguous
    // source positions to the previously selected difference.
    const int expectedBlocks = lines.isEmpty() ? 1
        : lines.size() + (lines.last().eol == Text::Eol::None ? 0 : 1);
    if (line >= 0 && line < lines.size()
        && source->document()->blockCount() == expectedBlocks
        && cursor.block().text() == lines[line].text) {
        const auto &blocks = m_session->mergeResult().blocks;
        for (int i = 0; i < blocks.size(); ++i) {
            const auto &block = blocks[i];
            const int start = left ? block.leftStart : right ? block.rightStart : block.baseStart;
            const int count = left ? block.leftCount : right ? block.rightCount : block.baseCount;
            if (count <= 0 || line < start || line - start >= count) continue;
            if (target >= 0) { target = -1; break; }
            target = i;
        }
    }
    if (target == m_session->currentBlock()) return;
    {
        // The originating read-only pane must keep its caret and selection.
        // Selecting the block synchronously refreshes the decision target; the
        // regular navigation callback would otherwise move the source caret.
        const QScopedValueRollback<bool> refreshing(m_refreshing, true);
        if (target >= 0) m_session->selectBlock(target);
        else m_session->clearBlockSelection();
    }
    refresh();
    highlight(true, source);
}

void TextMergeView::highlight(bool navigate, QPlainTextEdit *origin)
{
    if (!m_session) return;
    QList<QTextEdit::ExtraSelection> left, base, right, output;
    const auto &blocks = m_session->mergeResult().blocks;
    const auto &ranges = m_session->outputRanges();
    const int current = m_session->currentBlock();
    for (int i = 0; i < blocks.size(); ++i) {
        if (blocks[i].kind == Merge::Kind::Unchanged && i != current) continue;
        const bool conflict = blocks[i].kind == Merge::Kind::Conflict;
        QColor color = conflict && ranges[i].resolution == Merge::Resolution::Unresolved
            ? QColor(255, 216, 206) : ranges[i].manuallyEdited ? QColor(237, 221, 249) : QColor(220, 241, 222);
        if (i == current) color = conflict && ranges[i].resolution == Merge::Resolution::Unresolved
            ? QColor(255, 182, 159) : QColor(185, 221, 251);
        const auto &block = blocks[i];
        auto source = [&](QPlainTextEdit *editor, int start, int count, QList<QTextEdit::ExtraSelection> &list) {
            const int position = linePosition(editor, start);
            list.append(selection(editor, position, linePosition(editor, start + count) - position, color));
        };
        source(m_left, block.leftStart, block.leftCount, left);
        source(m_base, block.baseStart, block.baseCount, base);
        source(m_right, block.rightStart, block.rightCount, right);
        output.append(selection(m_output, ranges[i].start, ranges[i].length, color));
    }
    m_left->setExtraSelections(left); m_base->setExtraSelections(base);
    m_right->setExtraSelections(right); m_output->setExtraSelections(output);
    if (!navigate || current < 0 || current >= blocks.size()) return;
    const bool previous = m_refreshing; m_refreshing = true;
    auto locate = [origin](QPlainTextEdit *edit, int position) {
        if (edit == origin) return;
        const QSignalBlocker blocker(edit);
        auto cursor = edit->textCursor();
        cursor.setPosition(qBound(0, position, edit->document()->characterCount() - 1));
        edit->setTextCursor(cursor); edit->centerCursor();
    };
    locate(m_left, linePosition(m_left, blocks[current].leftStart));
    locate(m_base, linePosition(m_base, blocks[current].baseStart));
    locate(m_right, linePosition(m_right, blocks[current].rightStart));
    locate(m_output, ranges[current].start);
    m_refreshing = previous;
}
void TextMergeView::showError(const QString &error) { QMessageBox::warning(this, tr("Merge output"), error); }
void TextMergeView::saveOutput(bool choosePath)
{
    if (!m_session) return;
    if (m_session->unresolvedCount()) {
        showError(tr("There are %1 unresolved conflicts. Review each conflict and choose a version or mark your edited result resolved before saving.").arg(m_session->unresolvedCount()));
        return;
    }
    QString error;
    if (choosePath || m_session->outputPath().isEmpty()) {
        const QPointer<TextMergeView> owner(this);
        const MergeSaveApproval source(m_session.data());
        Merge::OutputFile approval;
        if (!chooseConfirmedSavePath(this, tr("Save merged output"), m_session->outputPath(), &approval, &error)) {
            if (owner && !error.isEmpty()) showError(error);
            return;
        }
        if (!owner || !source.isOriginalTarget()) return;
        if (!source.beforePathChange()) { showError(saveSourceChangedMessage()); return; }
        if (!m_session->setOutputPath(approval.path(), true, &error, &approval)) { showError(error); return; }
        if (!owner || !source.isOriginalTarget()) return;
        if (!source.afterPathChange(approval)) { showError(saveSourceChangedMessage()); return; }
    }
    if (!m_session->save(&error)) showError(error);
    refresh();
}
}
