#include "vcsview.h"
#include "vcsavailability.h"
#include "reviewtools.h"

#include <QComboBox>
#include <QColor>
#include <QDialog>
#include <QDialogButtonBox>
#include <QDir>
#include <QFileDialog>
#include <QFileInfo>
#include <QFontMetrics>
#include <QFutureWatcher>
#include <QHeaderView>
#include <QJsonArray>
#include <QJsonObject>
#include <QLabel>
#include <QLineEdit>
#include <QPlainTextEdit>
#include <QPointer>
#include <QProgressBar>
#include <QPushButton>
#include <QRegularExpression>
#include <QScrollBar>
#include <QScopedValueRollback>
#include <QSignalBlocker>
#include <QSplitter>
#include <QStyle>
#include <QTimer>
#include <QTreeWidget>
#include <QVBoxLayout>
#include <QtConcurrent/QtConcurrentRun>
#include <functional>

namespace LqCompare {
namespace {
using namespace Vcs;
using CancelToken = QSharedPointer<std::atomic_bool>;
constexpr int PageSize = 100;

// QSplitter negotiates minimum sizes, not height-for-width geometry.
// Publish the wrapped label height at the layout's own minimum width so
// the History panel cannot advertise a size that clips its controls.
class HistoryMinimumLayout final : public QVBoxLayout {
public:
    explicit HistoryMinimumLayout(QWidget *parent, bool wrappedMinimum = true)
        : QVBoxLayout(parent), m_wrappedMinimum(wrappedMinimum) {}

    void setWrappedMinimum(bool enabled)
    {
        if (m_wrappedMinimum == enabled) return;
        m_wrappedMinimum = enabled;
        invalidate();
    }

    QSize minimumSize() const override
    {
        QSize result = QVBoxLayout::minimumSize();
        if (m_wrappedMinimum && hasHeightForWidth())
            result.setHeight(qMax(result.height(), QVBoxLayout::minimumHeightForWidth(result.width())));
        return result;
    }

private:
    bool m_wrappedMinimum;
};

// The normal scroll-area minimum need not leave room for even one full row.
// Reserve two actual commit rows, the native header, frame and the possible
// horizontal scrollbar, using the active font/style instead of screen pixels.
class HistoryTreeWidget final : public QTreeWidget {
public:
    using QTreeWidget::QTreeWidget;

    QSize minimumSizeHint() const override
    {
        QSize result = QTreeWidget::minimumSizeHint();
        int rowHeight = sizeHintForRow(0);
        if (rowHeight <= 0) {
            rowHeight = fontMetrics().lineSpacing()
                + 2 * style()->pixelMetric(QStyle::PM_FocusFrameVMargin, nullptr, this);
        }
        const int headerHeight = header()->isHidden() ? 0 : header()->sizeHint().height();
        const int scrollHeight = horizontalScrollBarPolicy() == Qt::ScrollBarAlwaysOff
            ? 0 : horizontalScrollBar()->sizeHint().height();
        result.setHeight(qMax(result.height(), 2 * rowHeight + headerHeight + 2 * frameWidth() + scrollHeight));
        return result;
    }
};

struct Scope {
    QString path;
    bool directory = false;
};

Scope pathScope(const Repository &repo, const QString &path)
{
    const QFileInfo info(path);
    QString absolute = info.absoluteFilePath();
    if (info.isDir() && !info.canonicalFilePath().isEmpty()) {
        absolute = info.canonicalFilePath();
    } else {
        // Canonicalize directory aliases, but retain the leaf (including a
        // symlink or deleted file) so the backend can enforce its file policy.
        QString ancestor = info.absolutePath();
        while (!QFileInfo::exists(ancestor)) {
            const QString parent = QFileInfo(ancestor).absolutePath();
            if (parent == ancestor) break;
            ancestor = parent;
        }
        const QString canonical = QFileInfo(ancestor).canonicalFilePath();
        if (!canonical.isEmpty()) absolute = QDir(canonical).filePath(QDir(ancestor).relativeFilePath(absolute));
    }
    const QString canonicalRoot = QFileInfo(repo.root).canonicalFilePath();
    QString relative = QDir::fromNativeSeparators(QDir(canonicalRoot.isEmpty() ? repo.root : canonicalRoot).relativeFilePath(absolute));
    if (relative == QStringLiteral(".")) relative.clear();
    return {relative, info.isDir() || path.endsWith('/') || path.endsWith('\\')};
}

// Bind history picks to the actual loaded path scope and repository, not
// merely to whatever text is currently present in the editable path field.
struct HistoryRevisionContext {
    QString requestedPath, root, gitDirectory, commonDirectory;
    Scope scope;
    bool isValid() const { return !requestedPath.isEmpty() && !root.isEmpty(); }
};

QString canonicalIdentity(const QString &path)
{
    if (path.isEmpty()) return {};
    const QFileInfo info(path);
    const QString canonical = info.canonicalFilePath();
    return QDir::fromNativeSeparators(QDir::cleanPath(canonical.isEmpty() ? info.absoluteFilePath() : canonical));
}

HistoryRevisionContext historyRevisionContext(const Repository &repo, const Scope &scope, const QString &path)
{
    return {path, canonicalIdentity(repo.root), canonicalIdentity(repo.gitDirectory),
        canonicalIdentity(repo.commonDirectory), scope};
}

bool sameHistoryRevisionContext(const HistoryRevisionContext &a, const HistoryRevisionContext &b)
{
    return a.isValid() && b.isValid() && a.requestedPath == b.requestedPath
        && a.root == b.root && a.gitDirectory == b.gitDirectory && a.commonDirectory == b.commonDirectory
        && a.scope.path == b.scope.path && a.scope.directory == b.scope.directory;
}

QVector<Change> scopedChanges(const QVector<Change> &changes, const Scope &scope)
{
    if (scope.path.isEmpty()) return changes;
    QVector<Change> selected;
    const auto matches = [&scope](const QString &path) {
        return path == scope.path || (scope.directory && path.startsWith(scope.path + '/'));
    };
    for (const auto &change : changes)
        if (matches(change.path) || (!change.oldPath.isEmpty() && matches(change.oldPath))) selected.append(change);
    return selected;
}

QString errorText(const Error &error)
{
    switch (error.code) {
    case ErrorCode::Unavailable: return QStringLiteral("未检测到 git 可执行文件。请安装 Git 后重新打开此视图。");
    case ErrorCode::NoHead: return QStringLiteral("此仓库尚无 HEAD（还没有提交）。可以选择“与暂存区比对”审阅工作副本。");
    case ErrorCode::NotRepository: return QStringLiteral("所选路径不属于 Git 仓库，请选择仓库内的文件或目录。");
    case ErrorCode::Cancelled: return QStringLiteral("已取消 Git 查询。");
    case ErrorCode::Timeout: return QStringLiteral("Git 查询超时，请重试或提高后端超时设置。");
    case ErrorCode::AmbiguousRevision: return QStringLiteral("修订引用存在歧义，请输入更完整的提交哈希或引用名称。") + error.message;
    case ErrorCode::InvalidRevision: return QStringLiteral("无法解析修订引用：") + error.message;
    default: return error.message.isEmpty() ? QStringLiteral("Git 查询失败。请查看详细错误后重试。") : error.message;
    }
}

struct WorkResult {
    Error error;
    Repository repository;
    Scope scope;
    QVector<Change> changes;
    QVector<Commit> commits;
    QVector<Reference> references;
    LogQuery historyQuery;
    HistoryRevisionContext historyContext;
    Source left, right;
    QString leftLabel, rightLabel;
    Comparison comparison;
};

Result<QString> resolveCommit(const Backend &backend, const Repository &repo, const QString &revision,
                              const std::atomic_bool *cancel)
{
    LogQuery query;
    query.revision = revision;
    query.limit = 1;
    const auto result = backend.log(repo, query, cancel);
    if (!result.ok()) return {{}, result.error};
    if (result.value.isEmpty())
        return {{}, {ErrorCode::InvalidRevision, QStringLiteral("“%1” 没有可比较的提交。").arg(revision), {}}};
    return {result.value.first().id, {}};
}
}

class VcsView::Private {
public:
    explicit Private(VcsView *owner, QSharedPointer<Backend> backend)
        : q(owner), backend(std::move(backend)),
          // 探测结果按路径缓存（VCS-001 第 4 条）。缓存与后端一起**按值**持有：
          // 工作线程里只允许出现值、后端与取消令牌（见 run()），缓存同理。
          cache(QSharedPointer<RepositoryCache>::create(this->backend)) {}
    ~Private() { if (token) token->store(true); }

    VcsView *q;
    HistoryMinimumLayout *mainLayout = nullptr;
    QSharedPointer<Backend> backend;
    QSharedPointer<RepositoryCache> cache;
    CancelToken token;
    quint64 generation = 0;
    bool busy = false, started = false, available = true, repositoryReady = false, hasMore = false;
    Mode currentMode = Head;
    Repository repository;
    Scope scope;
    Source left, right;
    QString leftLabel, rightLabel;
    QVector<Change> changes;
    QVector<Commit> commits;
    int historySelectedIndex = -1, historyParentIndex = 0;
    bool preparingHistoryDiff = false;
    // The submitted pair is independent of text being edited. Pagination
    // copies the exact query which produced the currently applied result.
    QString submittedHistoryAuthor, submittedHistoryMessage;
    LogQuery appliedHistoryQuery;
    HistoryRevisionContext appliedHistoryContext;
    QLineEdit *historyAuthorFilter = nullptr, *historyMessageFilter = nullptr;
    QPushButton *applyHistoryFiltersButton = nullptr;
    QPushButton *historyUseLeft = nullptr, *historyUseRight = nullptr, *historyCompareRevisions = nullptr;
    QLabel *historyFilterStatus = nullptr, *historyRevisionDraftSummary = nullptr;
    QLineEdit *path = nullptr, *leftRevision = nullptr, *rightRevision = nullptr;
    QPushButton *browseLeftReference = nullptr, *browseRightReference = nullptr;
    QPointer<QLineEdit> referenceTarget;
    QPointer<QDialog> referencePicker;
    QComboBox *mode = nullptr, *historyParent = nullptr;
    QLineEdit *changePathFilter = nullptr;
    QComboBox *changeTypeFilter = nullptr;
    QLabel *changeVisibleCount = nullptr;
    QPushButton *refreshButton = nullptr, *cancelButton = nullptr, *compareButton = nullptr, *loadMoreButton = nullptr;
    QTreeWidget *files = nullptr, *history = nullptr;
    QPlainTextEdit *details = nullptr;
    QLabel *description = nullptr, *status = nullptr;
    QProgressBar *progress = nullptr;
    QWidget *revisions = nullptr, *historyPanel = nullptr;
    QToolButton *reviewButton = nullptr, *historyTools = nullptr;
    QAction *matchCase = nullptr, *fileNameOnly = nullptr, *hideUntracked = nullptr;
    QAction *ignoreCase = nullptr, *mergesOnly = nullptr, *firstParent = nullptr;
    QAction *copyCommit = nullptr, *copyMessage = nullptr, *filterAuthor = nullptr;
    QAction *copyPath = nullptr, *historyWorking = nullptr, *historyIndex = nullptr;
    QMenu *conflictMenu = nullptr;

    // A wrapped label change can alter the splitter's minimum without
    // resizing the window yet. Propagate the new hint from the History panel
    // to the root layout before it negotiates the actual window minimum.
    // Do not activate the inner layout at its old, potentially too-small
    // geometry first, and leave the other four modes' sizing alone.
    void refreshHistoryMinimum()
    {
        if (currentMode != History || !q->isVisible()) return;
        historyPanel->layout()->invalidate();
        historyPanel->updateGeometry();
        historyPanel->parentWidget()->updateGeometry(); // the splitter
        mainLayout->invalidate();
        mainLayout->activate();
        q->updateGeometry();
    }

    void setStatus(const QString &message)
    {
        const bool changed = status->text() != message;
        status->setText(message);
        if (changed) refreshHistoryMinimum();
        emit q->statusChanged(message);
    }

    int selectedChangeIndex() const
    {
        auto *item = files->currentItem();
        if (!item || item->isHidden() || !item->isSelected()) return -1;
        bool valid = false;
        const int index = item->data(0, Qt::UserRole).toInt(&valid);
        return valid && index >= 0 && index < changes.size() ? index : -1;
    }

    void updateHistoryFilterStatus()
    {
        historyAuthorFilter->setToolTip(ignoreCase->isChecked()
            ? QStringLiteral("Match the raw author name or email literally, ignoring case.")
            : QStringLiteral("Match the raw author name or email literally, respecting case."));
        historyMessageFilter->setToolTip(ignoreCase->isChecked()
            ? QStringLiteral("Search the full commit message literally, ignoring case.")
            : QStringLiteral("Search the full commit message literally, respecting case."));
        QString summary = QStringLiteral("已加载 %1 条").arg(commits.size());
        if (hasMore) summary += QStringLiteral("（可能还有更多）");
        if (ignoreCase->isChecked()) summary += QStringLiteral(" / Ignore case");
        if (mergesOnly->isChecked()) summary += QStringLiteral(" / Merges");
        if (firstParent->isChecked()) summary += QStringLiteral(" / First parent");
        const bool applied = currentMode == History && repositoryReady;
        const QString queryAuthor = applied ? appliedHistoryQuery.author : submittedHistoryAuthor;
        const QString queryMessage = applied ? appliedHistoryQuery.message : submittedHistoryMessage;
        const QString author = queryAuthor.isEmpty() ? QStringLiteral("不限") : queryAuthor;
        const QString message = queryMessage.isEmpty() ? QStringLiteral("不限") : queryMessage;
        const QString queryLabel = applied ? QStringLiteral("已应用")
            : (busy ? QStringLiteral("正在查询") : QStringLiteral("尚未加载查询结果"));
        const QFontMetrics metrics(historyFilterStatus->font());
        summary += QStringLiteral(" · %1：作者 %2；消息 %3").arg(queryLabel,
            metrics.elidedText(author, Qt::ElideRight, 140),
            metrics.elidedText(message, Qt::ElideRight, 140));
        QString fullText = QStringLiteral("%1：作者 %2；完整提交消息 %3").arg(queryLabel, author, message);
        if (historyAuthorFilter->text() != submittedHistoryAuthor
            || historyMessageFilter->text() != submittedHistoryMessage) {
            summary += QStringLiteral(" · 有未应用筛选");
            fullText += QStringLiteral("\n输入已更改；应用后才会重新查询。继续加载使用当前已应用条件。");
        }
        const bool changed = historyFilterStatus->text() != summary;
        historyFilterStatus->setText(summary);
        // The exact applied/requested text remains inspectable even when
        // the compact summary elides a long value. Escape literal inputs.
        historyFilterStatus->setToolTip(QStringLiteral("<qt>%1</qt>")
            .arg(fullText.toHtmlEscaped().replace(QLatin1Char('\n'), QStringLiteral("<br/>"))));
        if (changed) refreshHistoryMinimum();
    }

    bool historyDraftReady() const
    {
        return available && currentMode == History && repositoryReady && !busy
            && appliedHistoryContext.isValid() && path->text() == appliedHistoryContext.requestedPath
            && scope.path == appliedHistoryContext.scope.path && scope.directory == appliedHistoryContext.scope.directory;
    }

    int selectedHistoryIndex() const
    {
        auto *item = history->currentItem();
        const auto selected = history->selectedItems();
        if (!item || item->isHidden() || selected.size() != 1 || selected.first() != item) return -1;
        bool valid = false;
        const int index = item->data(0, Qt::UserRole).toInt(&valid);
        return valid && index >= 0 && index < commits.size()
            && item->toolTip(0) == commits.at(index).id ? index : -1;
    }

    static bool isFullHistoryId(const QString &id)
    {
        static const QRegularExpression fullId(QStringLiteral("^(?:[0-9a-f]{40}|[0-9a-f]{64})$"));
        return fullId.match(id).hasMatch();
    }

    QString selectedHistoryCommitId() const
    {
        const int index = selectedHistoryIndex();
        if (index < 0) return {};
        const QString id = commits.at(index).id;
        return isFullHistoryId(id) ? id : QString();
    }

    void updateHistoryParentControl()
    {
        const bool ready = historyDraftReady() && historySelectedIndex >= 0
            && selectedHistoryIndex() == historySelectedIndex
            && historyParent->count() > 1 && !selectedHistoryCommitId().isEmpty();
        historyParent->setEnabled(ready);
    }

    void refreshHistoryParentLayout()
    {
        // Unlike the revision draft summary (left panel), the parent
        // selector is in the right splitter panel. Invalidate its own
        // geometry before the common History minimum is recomputed.
        auto *panel = historyParent->parentWidget();
        panel->layout()->invalidate();
        panel->updateGeometry();
        refreshHistoryMinimum();
    }

    void configureHistoryParentItems(const Commit *commit)
    {
        const QSignalBlocker blocker(historyParent);
        const bool previouslyVisible = !historyParent->isHidden();
        historyParent->hidePopup();
        historyParent->clear();
        bool selectable = commit && commit->parents.size() > 1 && isFullHistoryId(commit->id);
        if (selectable) for (const QString &id : commit->parents)
            if (!isFullHistoryId(id)) { selectable = false; break; }
        if (selectable) {
            // Git's exact parent order, including parents with the same
            // displayed abbreviation, is the selectable identity.
            for (int i = 0; i < commit->parents.size(); ++i) {
                const QString id = commit->parents.at(i);
                historyParent->addItem(QStringLiteral("父提交 %1：%2").arg(i + 1).arg(id.left(12)), id);
                historyParent->setItemData(i, id, Qt::ToolTipRole);
            }
            historyParent->setCurrentIndex(historyParentIndex);
            historyParent->setToolTip(QStringLiteral("当前父提交：%1").arg(commit->parents.at(historyParentIndex)));
        }
        historyParent->setVisible(selectable && currentMode == History);
        updateHistoryParentControl();
        if (previouslyVisible || selectable) refreshHistoryParentLayout();
    }

    void resetHistoryCommitSelection()
    {
        historySelectedIndex = -1;
        historyParentIndex = 0;
        configureHistoryParentItems(nullptr);
    }

    void updateHistoryRevisionControls()
    {
        const QString draftLeft = leftRevision->text(), draftRight = rightRevision->text();
        const QFontMetrics metrics(historyRevisionDraftSummary->font());
        QString summary = QStringLiteral("左修订：%1\n右修订：%2")
            .arg(metrics.elidedText(draftLeft, Qt::ElideRight, 230),
                 metrics.elidedText(draftRight, Qt::ElideRight, 230));
        QString full = QStringLiteral("左修订：%1\n右修订：%2\n只填写修订草稿，点击比较左右修订才应用。")
            .arg(draftLeft, draftRight);
        if (currentMode == History && repositoryReady
            && (!appliedHistoryContext.isValid() || path->text() != appliedHistoryContext.requestedPath)) {
            const QString pending = QStringLiteral("路径或仓库已变化，请刷新日志。");
            summary += QStringLiteral("\n") + pending;
            full += QStringLiteral("\n") + pending;
        }
        const bool changed = historyRevisionDraftSummary->text() != summary;
        historyRevisionDraftSummary->setText(summary);
        historyRevisionDraftSummary->setToolTip(QStringLiteral("<qt>%1</qt>")
            .arg(full.toHtmlEscaped().replace(QLatin1Char('\n'), QStringLiteral("<br/>"))));
        const bool ready = historyDraftReady();
        const bool canPick = ready && !selectedHistoryCommitId().isEmpty();
        historyUseLeft->setEnabled(canPick);
        historyUseRight->setEnabled(canPick);
        copyCommit->setEnabled(canPick);
        copyMessage->setEnabled(canPick);
        filterAuthor->setEnabled(canPick);
        historyCompareRevisions->setEnabled(ready && !draftLeft.trimmed().isEmpty() && !draftRight.trimmed().isEmpty());
        updateHistoryParentControl();
        if (changed) refreshHistoryMinimum();
    }

    bool verifyHistoryDraftContext()
    {
        if (!historyDraftReady()) return false;
        // Recheck filesystem canonical identity only on explicit action,
        // without a backend query or changing the existing history result.
        const QString requestedPath = path->text();
        const auto current = historyRevisionContext(repository, pathScope(repository, requestedPath), requestedPath);
        if (sameHistoryRevisionContext(appliedHistoryContext, current)) return true;
        appliedHistoryContext = {};
        updateHistoryRevisionControls();
        setStatus(QStringLiteral("路径或仓库已变化，请刷新日志后再选择修订。"));
        return false;
    }

    void chooseHistoryRevision(QLineEdit *target)
    {
        if ((target != leftRevision && target != rightRevision) || !historyDraftReady()) return;
        const QString id = selectedHistoryCommitId();
        if (id.isEmpty() || !verifyHistoryDraftContext()) return;
        target->setText(id); // Draft only; don't refresh or replace the parent comparison.
    }

    void compareHistoryRevisions()
    {
        if (leftRevision->text().trimmed().isEmpty() || rightRevision->text().trimmed().isEmpty()
            || !verifyHistoryDraftContext()) return;
        const auto expected = appliedHistoryContext;
        // This is an explicit new comparison. Re-detect and check the
        // actual repository/path against the loaded history context in the
        // worker before resolving/reading either revision.
        cache->invalidate(expected.requestedPath);
        changeMode(Revisions, expected);
    }

    void updateReferenceControls()
    {
        const bool enabled = available && currentMode == Revisions && !busy && !path->text().isEmpty();
        browseLeftReference->setEnabled(enabled);
        browseRightReference->setEnabled(enabled);
    }

    void updateControls()
    {
        updateReferenceControls();
        updateHistoryRevisionControls();
        const QString unavailable = QStringLiteral("未检测到 git 可执行文件");
        mode->setEnabled(available);
        revisions->setEnabled(available);
        refreshButton->setEnabled(available);
        cancelButton->setEnabled(busy);
        progress->setVisible(busy);
        files->setEnabled(available && repositoryReady);
        history->setEnabled(available && repositoryReady);
        changePathFilter->setEnabled(available && repositoryReady);
        changeTypeFilter->setEnabled(available && repositoryReady);
        compareButton->setEnabled(available && repositoryReady && !busy && selectedChangeIndex() >= 0);
        reviewButton->setEnabled(available && repositoryReady && !busy);
        historyTools->setEnabled(available && !busy);
        const int changeIndex = selectedChangeIndex();
        copyPath->setEnabled(changeIndex >= 0);
        historyWorking->setVisible(currentMode == History);
        historyIndex->setVisible(currentMode == History);
        historyWorking->setEnabled(historyDraftReady() && changeIndex >= 0 && !selectedHistoryCommitId().isEmpty());
        historyIndex->setEnabled(historyWorking->isEnabled());
        conflictMenu->menuAction()->setVisible(changeIndex >= 0 && changes.at(changeIndex).conflict);
        loadMoreButton->setEnabled(available && repositoryReady && !busy && hasMore);
        // A new explicit submission may supersede an in-flight read.
        const bool historyFilterEnabled = available && currentMode == History;
        historyAuthorFilter->setEnabled(historyFilterEnabled);
        historyMessageFilter->setEnabled(historyFilterEnabled);
        applyHistoryFiltersButton->setEnabled(historyFilterEnabled);
        updateHistoryFilterStatus();
        for (QWidget *widget : QList<QWidget *>{mode, refreshButton, compareButton, loadMoreButton})
            widget->setToolTip(available ? QString() : unavailable);
    }

    void showError(const Error &error)
    {
        if (error.code == ErrorCode::Unavailable) available = false;
        const QString message = errorText(error);
        status->setToolTip(error.detail);
        setStatus(message);
        updateControls();
        if (error.code != ErrorCode::Cancelled) emit q->errorOccurred(message);
    }

    void stop(bool report)
    {
        if (token) token->store(true);
        ++generation;
        const bool wasBusy = busy;
        busy = false;
        // Also invalidate a chooser that has already finished its worker.
        // Clear the identity before rejecting it, since finished is synchronous.
        QPointer<QDialog> picker = referencePicker;
        referencePicker.clear();
        referenceTarget.clear();
        if (picker) picker->reject();
        updateControls();
        if (wasBusy && report) setStatus(QStringLiteral("已取消 Git 查询。"));
    }

    // 仓库探测缓存按引用传进来，而不是让每个 lambda 自己捕获：工作线程里只允许出现
    // 值、后端、缓存与取消令牌（捕获 `this`/`d` 会在标签被关掉之后指向已析构的对象）。
    // 四个 lambda 必须共用同一个签名，因此只有一个真的用它——其余三个把参数名留空，
    // 因为本仓按 `-Wextra` 编译，命名了却不用的形参会直接报 `-Wunused-parameter`。
    void run(const QString &message,
             std::function<WorkResult(const Backend &, RepositoryCache &, const std::atomic_bool *)> work,
             std::function<void(const WorkResult &)> complete,
             QLineEdit *requestedReferenceTarget = nullptr)
    {
        stop(false);
        referenceTarget = requestedReferenceTarget;
        token = CancelToken::create(false);
        const auto thisToken = token;
        const auto thisGeneration = generation;
        const auto backendCopy = backend;
        const auto cacheCopy = cache;
        busy = true;
        status->setToolTip({});
        setStatus(message);
        updateControls();
        auto *watcher = new QFutureWatcher<WorkResult>(q);
        // The connection has a QObject context, so closing a tab disconnects it.
        // Only values, the backend, the cache and the cancellation token enter the worker.
        QObject::connect(watcher, &QFutureWatcher<WorkResult>::finished, q,
                         [this, watcher, thisGeneration, thisToken, complete] {
            const WorkResult result = watcher->result();
            watcher->deleteLater();
            if (thisGeneration != generation || thisToken->load()) return;
            busy = false;
            updateControls();
            if (result.error.isError()) {
                referenceTarget.clear();
                showError(result.error);
                return;
            }
            complete(result);
        });
        watcher->setFuture(QtConcurrent::run([backendCopy, cacheCopy, thisToken, work] {
            if (thisToken->load()) {
                WorkResult cancelled;
                cancelled.error = {ErrorCode::Cancelled, {}, {}};
                return cancelled;
            }
            return work(*backendCopy, *cacheCopy, thisToken.data());
        }));
    }

    bool isCurrentReferenceRequest(QLineEdit *target, quint64 requestGeneration,
                                   const QString &requestedPath, const QString &requestedDraft) const
    {
        return target && referenceTarget.data() == target && generation == requestGeneration
            && currentMode == Revisions && path->text() == requestedPath
            && target->text() == requestedDraft;
    }

    void invalidateReferenceDraft(QLineEdit *edited)
    {
        // An edit to the other revision is independent of this chooser.
        if (referenceTarget && (edited == path || edited == referenceTarget.data()))
            stop(true);
        updateControls();
    }

    void showReferencePicker(QLineEdit *target, quint64 requestGeneration,
                             const QString &requestedPath, const QString &requestedDraft,
                             const QVector<Reference> &references)
    {
        if (!isCurrentReferenceRequest(target, requestGeneration, requestedPath, requestedDraft))
            return;
        auto *dialog = new QDialog(q);
        referencePicker = dialog;
        dialog->setObjectName(QStringLiteral("vcsReferencePicker"));
        dialog->setAttribute(Qt::WA_DeleteOnClose);
        dialog->setWindowTitle(target == leftRevision ? QStringLiteral("选择左侧修订引用")
                                                       : QStringLiteral("选择右侧修订引用"));
        auto *layout = new QVBoxLayout(dialog);
        auto *hint = new QLabel(QStringLiteral("仅列出本地保存的分支、标签和远程跟踪引用，不联网。只能选择可在本地解析为提交的引用，刷新才应用。"), dialog);
        hint->setTextFormat(Qt::PlainText);
        hint->setWordWrap(true);
        layout->addWidget(hint);
        auto *filter = new QLineEdit(dialog);
        filter->setObjectName(QStringLiteral("vcsReferenceFilter"));
        filter->setAccessibleName(QStringLiteral("引用名称筛选"));
        filter->setPlaceholderText(QStringLiteral("筛选完整引用名称（不区分大小写）"));
        filter->setClearButtonEnabled(true);
        layout->addWidget(filter);
        auto *tree = new QTreeWidget(dialog);
        tree->setObjectName(QStringLiteral("vcsReferenceList"));
        tree->setAccessibleName(QStringLiteral("本地 Git 引用"));
        tree->setHeaderLabels({QStringLiteral("类型"), QStringLiteral("完整引用名称"), QStringLiteral("引用对象 ID")});
        tree->setRootIsDecorated(false);
        tree->setUniformRowHeights(true);
        tree->setSelectionMode(QAbstractItemView::SingleSelection);
        tree->setAllColumnsShowFocus(true);
        tree->header()->setStretchLastSection(false);
        tree->header()->setSectionResizeMode(0, QHeaderView::ResizeToContents);
        tree->header()->setSectionResizeMode(1, QHeaderView::Stretch);
        tree->header()->setSectionResizeMode(2, QHeaderView::ResizeToContents);
        for (const auto &reference : references) {
            const QString kind = reference.kind == QStringLiteral("branch") ? QStringLiteral("本地分支")
                : reference.kind == QStringLiteral("remote") ? QStringLiteral("远程跟踪")
                : reference.kind == QStringLiteral("tag") ? QStringLiteral("标签") : QStringLiteral("其他");
            const bool eligible = reference.commitUnavailableReason.isEmpty();
            auto *item = new QTreeWidgetItem(tree, {eligible ? kind : kind + QStringLiteral("（不可比较）"),
                                                  reference.name, reference.objectId});
            item->setData(1, Qt::UserRole, reference.name);
            item->setData(1, Qt::UserRole + 1, reference.commitUnavailableReason);
            // Keep an ineligible row inspectable/selectable in the list so
            // clicking it cannot accidentally retain a prior valid choice.
            if (!eligible)
                item->setToolTip(0, QStringLiteral("<qt>%1</qt>").arg(reference.commitUnavailableReason.toHtmlEscaped()));
            item->setToolTip(1, QStringLiteral("<qt>%1</qt>").arg(reference.name.toHtmlEscaped()));
            item->setToolTip(2, reference.objectId);
        }
        layout->addWidget(tree, 1);
        auto *count = new QLabel(dialog);
        count->setTextFormat(Qt::PlainText);
        layout->addWidget(count);
        auto *eligibility = new QLabel(dialog);
        eligibility->setObjectName(QStringLiteral("vcsReferenceEligibility"));
        eligibility->setTextFormat(Qt::PlainText);
        eligibility->setWordWrap(true);
        layout->addWidget(eligibility);
        auto *buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, dialog);
        layout->addWidget(buttons);
        const auto selectedItem = [tree]() -> QTreeWidgetItem * {
            const auto selected = tree->selectedItems();
            if (selected.size() != 1 || selected.first()->isHidden()
                || tree->currentItem() != selected.first()) return nullptr;
            return selected.first();
        };
        const auto selectedReference = [selectedItem] {
            const auto *item = selectedItem();
            if (!item || !item->data(1, Qt::UserRole + 1).toString().isEmpty()) return QString();
            return item->data(1, Qt::UserRole).toString();
        };
        const auto updateAccept = [buttons, eligibility, selectedItem, selectedReference] {
            const auto *item = selectedItem();
            const QString reason = item ? item->data(1, Qt::UserRole + 1).toString() : QString();
            eligibility->setText(reason.isEmpty() ? QStringLiteral("选择只会填写修订输入框。") : reason);
            buttons->button(QDialogButtonBox::Ok)->setEnabled(!selectedReference().isEmpty());
        };
        const auto applyFilter = [tree, filter, count, updateAccept] {
            int visible = 0;
            {
                const QSignalBlocker blocker(tree);
                auto *previous = tree->currentItem();
                if (previous && (!previous->isSelected() || previous->isHidden())) previous = nullptr;
                for (int i = 0; i < tree->topLevelItemCount(); ++i) {
                    auto *item = tree->topLevelItem(i);
                    const bool matches = item->data(1, Qt::UserRole).toString().contains(filter->text(), Qt::CaseInsensitive);
                    item->setHidden(!matches);
                    if (matches) ++visible;
                }
                if (!previous || previous->isHidden()) {
                    tree->clearSelection();
                    tree->setCurrentItem(nullptr);
                } else if (tree->currentItem() != previous || !previous->isSelected()) {
                    tree->clearSelection();
                    tree->setCurrentItem(previous);
                }
            }
            count->setText(QStringLiteral("可见 %1 / 共 %2 个引用").arg(visible).arg(tree->topLevelItemCount()));
            updateAccept();
        };
        QObject::connect(filter, &QLineEdit::textChanged, dialog, applyFilter);
        QObject::connect(tree, &QTreeWidget::itemSelectionChanged, dialog, updateAccept);
        QObject::connect(tree, &QTreeWidget::currentItemChanged, dialog, updateAccept);
        const auto acceptSelection = [dialog, selectedReference] {
            if (!selectedReference().isEmpty()) dialog->accept();
        };
        QObject::connect(buttons, &QDialogButtonBox::accepted, dialog, acceptSelection);
        QObject::connect(buttons, &QDialogButtonBox::rejected, dialog, &QDialog::reject);
        QObject::connect(tree, &QTreeWidget::itemDoubleClicked, dialog,
                         [selectedItem, acceptSelection](QTreeWidgetItem *item, int) {
            if (item && item == selectedItem()) acceptSelection();
        });
        const QPointer<QLineEdit> targetGuard(target);
        QObject::connect(dialog, &QDialog::finished, q,
                         [this, dialog, targetGuard, requestGeneration, requestedPath, requestedDraft, selectedReference](int result) {
            if (referencePicker.data() != dialog) return;
            const bool current = isCurrentReferenceRequest(targetGuard.data(), requestGeneration, requestedPath, requestedDraft);
            const QString chosen = result == QDialog::Accepted ? selectedReference() : QString();
            referencePicker.clear();
            referenceTarget.clear();
            // No refresh and no alteration of the already applied comparison.
            if (current && !chosen.isEmpty() && targetGuard) targetGuard->setText(chosen);
        });
        applyFilter();
        dialog->resize(820, 460);
        filter->setFocus();
        dialog->open();
    }

    void browseReferences(QLineEdit *target)
    {
        if (!available || busy || currentMode != Revisions || path->text().isEmpty()
            || (target != leftRevision && target != rightRevision)) return;
        const QString requestedPath = path->text(), requestedDraft = target->text();
        const QString priorStatus = status->text(), priorToolTip = status->toolTip();
        const quint64 requestGeneration = generation + 1; // run() invalidates the previous request.
        const QPointer<QLineEdit> targetGuard(target);
        run(QStringLiteral("正在读取本地 Git 引用…"),
            [requestedPath](const Backend &backend, RepositoryCache &cache, const std::atomic_bool *cancel) {
                WorkResult result;
                result.error = backend.availability();
                if (result.error.isError()) return result;
                const auto detected = cache.detect(requestedPath, cancel);
                if (!detected.ok()) { result.error = detected.error; return result; }
                const auto references = backend.references(detected.value, cancel);
                result.error = references.error;
                result.references = references.value;
                return result;
            }, [this, targetGuard, requestGeneration, requestedPath, requestedDraft, priorStatus, priorToolTip](const WorkResult &result) {
                if (!isCurrentReferenceRequest(targetGuard.data(), requestGeneration, requestedPath, requestedDraft))
                    return;
                // The chooser is a draft operation; retain the applied result's status.
                status->setToolTip(priorToolTip);
                setStatus(priorStatus);
                showReferencePicker(targetGuard.data(), requestGeneration, requestedPath, requestedDraft, result.references);
            }, target);
    }

    // Display-only filtering of the already applied, path-scoped Git result.
    // Never rebuild/reindex the items or query the repository on a filter edit.
    void applyChangeFilters(bool selectFirstVisible = false)
    {
        const QSignalBlocker blocker(files);
        const QString query = changePathFilter->text();
        const QString type = changeTypeFilter->currentData().toString();
        const auto sensitivity = matchCase->isChecked() ? Qt::CaseSensitive : Qt::CaseInsensitive;
        changePathFilter->setToolTip((fileNameOnly->isChecked()
            ? QStringLiteral("Search old and new file names.")
            : QStringLiteral("Search old and new relative paths."))
            + (matchCase->isChecked() ? QStringLiteral(" Match case.") : QStringLiteral(" Ignore case.")));
        reviewButton->setText(matchCase->isChecked() || fileNameOnly->isChecked() || hideUntracked->isChecked()
            ? QStringLiteral("Review *") : QStringLiteral("Review"));
        const auto matchesPath = [&](const QString &value) {
            const QString candidate = fileNameOnly->isChecked() ? value.section('/', -1) : value;
            return candidate.contains(query, sensitivity);
        };
        auto *current = files->currentItem();
        const int currentColumn = files->currentColumn();
        const bool hadSelection = current && current->isSelected();
        QTreeWidgetItem *firstVisible = nullptr;
        int visible = 0;
        for (int row = 0; row < files->topLevelItemCount(); ++row) {
            auto *item = files->topLevelItem(row);
            bool valid = false;
            const int index = item->data(0, Qt::UserRole).toInt(&valid);
            bool matches = false;
            if (valid && index >= 0 && index < changes.size()) {
                const auto &change = changes.at(index);
                const bool pathMatches = query.isEmpty() || matchesPath(change.path) || matchesPath(change.oldPath);
                matches = pathMatches && (type.isEmpty() || changeLabel(change) == type)
                    && (!hideUntracked->isChecked() || change.status != QStringLiteral("??"));
            }
            if (item->isHidden() == matches) item->setHidden(!matches);
            if (matches) {
                if (!firstVisible) firstVisible = item;
                ++visible;
            }
        }
        if (selectFirstVisible) {
            // A newly loaded result keeps the existing initial-selection
            // behavior, but its initial target must actually be visible.
            files->clearSelection();
            files->setCurrentItem(firstVisible);
        } else if (!hadSelection || current->isHidden()) {
            // Never silently substitute another file for a filtered-out
            // selection, even when a later filter edit reveals more rows.
            files->clearSelection();
            files->setCurrentItem(nullptr);
        } else if (files->currentItem() != current || !current->isSelected()) {
            files->clearSelection();
            files->setCurrentItem(current, currentColumn);
        }
        changeVisibleCount->setText(QStringLiteral("可见 %1 / 共 %2").arg(visible).arg(changes.size()));
        updateControls();
    }

    void populateFiles(const QVector<Change> &value)
    {
        changes = value;
        const QSignalBlocker blocker(files);
        files->clear();
        for (int i = 0; i < changes.size(); ++i) {
            const auto &change = changes.at(i);
            auto *item = new QTreeWidgetItem(files, {changeLabel(change), change.oldPath, change.path});
            item->setData(0, Qt::UserRole, i);
            item->setToolTip(0, change.status);
            item->setToolTip(1, change.oldPath);
            item->setToolTip(2, change.path);
            if (change.conflict) item->setForeground(0, QColor(Qt::darkRed));
        }
        applyChangeFilters(true);
    }

    void setDirection(const QString &a, const QString &b)
    {
        leftLabel = a;
        rightLabel = b;
        const QString text = a + QStringLiteral(" → ") + b + QStringLiteral(" · 只读比较，双击文件打开");
        const bool changed = description->text() != text;
        description->setText(text);
        if (changed) refreshHistoryMinimum();
    }

    void populateHistory(const QVector<Commit> &page, bool append)
    {
        const QSignalBlocker blocker(history);
        if (!append) { commits.clear(); history->clear(); }
        const int offset = commits.size();
        commits += page;
        for (int i = 0; i < page.size(); ++i) {
            const auto &commit = page.at(i);
            auto *item = new QTreeWidgetItem(history, {commit.id.left(12), commit.author,
                commit.date.toLocalTime().toString(QStringLiteral("yyyy-MM-dd HH:mm")), commit.subject});
            item->setData(0, Qt::UserRole, offset + i);
            item->setToolTip(0, commit.id);
            item->setToolTip(1, QStringLiteral("%1 <%2>").arg(commit.author, commit.email));
            item->setToolTip(2, commit.date.toLocalTime().toString(Qt::ISODate));
            item->setToolTip(3, commit.message);
        }
        history->updateGeometry();
        hasMore = page.size() == PageSize;
        loadMoreButton->setText(hasMore ? QStringLiteral("加载更多（已加载 %1 条）").arg(commits.size())
                                        : QStringLiteral("已加载全部 %1 条提交").arg(commits.size()));
        updateControls();
    }

    void refresh(bool submitHistoryDraft = false, HistoryRevisionContext expectedHistoryContext = {})
    {
        started = true;
        available = true; // An explicit refresh also retries unavailable backends.
        const Mode requestedMode = currentMode;
        if (requestedMode == History && submitHistoryDraft) {
            submittedHistoryAuthor = historyAuthorFilter->text();
            submittedHistoryMessage = historyMessageFilter->text();
        }
        const QString requestedAuthor = submittedHistoryAuthor;
        const QString requestedMessage = submittedHistoryMessage;
        repositoryReady = false;
        appliedHistoryContext = {};
        hasMore = false;
        populateFiles({});
        { const QSignalBlocker blocker(history); history->clear(); commits.clear(); }
        resetHistoryCommitSelection();
        history->updateGeometry();
        details->clear();
        if (requestedMode == History) {
            description->setText(QStringLiteral("选择提交查看父提交变更；合并提交默认第一个，可切换；根提交相对空版本。"));
            leftLabel.clear();
            rightLabel.clear();
            loadMoreButton->setText(QStringLiteral("加载更多"));
            updateHistoryFilterStatus();
        }
        const QString requestedPath = path->text();
        const QString revisionA = leftRevision->text().trimmed(), revisionB = rightRevision->text().trimmed();
        LogQuery options;
        options.ignoreCase = ignoreCase->isChecked();
        options.mergesOnly = mergesOnly->isChecked();
        options.firstParent = firstParent->isChecked();
        if (requestedPath.isEmpty()) {
            stop(false);
            setStatus(QStringLiteral("请输入 Git 仓库内的文件或目录路径。"));
            return;
        }
        run(QStringLiteral("正在读取 Git 仓库…"),
            [requestedPath, requestedMode, revisionA, revisionB, requestedAuthor, requestedMessage, expectedHistoryContext, options]
            (const Backend &backend, RepositoryCache &cache, const std::atomic_bool *cancel) {
                WorkResult result;
                result.error = backend.availability();
                if (result.error.isError()) return result;
                // 走缓存而不是直接问后端：切模式 / 刷新都会重来一遍，而同一个路径
                // 的仓库探测要起一次 git 进程（VCS-001 第 4 条）。
                const auto detected = cache.detect(requestedPath, cancel);
                if (!detected.ok()) { result.error = detected.error; return result; }
                result.repository = detected.value;
                result.scope = pathScope(result.repository, requestedPath);
                if (expectedHistoryContext.isValid()
                    && !sameHistoryRevisionContext(expectedHistoryContext,
                        historyRevisionContext(result.repository, result.scope, requestedPath))) {
                    result.error = {ErrorCode::StaleSource, QStringLiteral("路径或仓库已变化，请重新加载日志后再比较修订。"), {}};
                    return result;
                }
                if ((requestedMode == Head || requestedMode == History || requestedMode == Staged)
                    && !result.repository.hasHead) {
                    result.error = {ErrorCode::NoHead, {}, {}};
                    return result;
                }
                if (requestedMode == History) {
                    result.historyContext = historyRevisionContext(result.repository, result.scope, requestedPath);
                    LogQuery query = options;
                    query.revision = result.repository.head.isEmpty() ? QStringLiteral("HEAD") : result.repository.head;
                    query.path = result.scope.path;
                    query.author = requestedAuthor;
                    query.message = requestedMessage;
                    query.limit = PageSize;
                    result.historyQuery = query;
                    const auto page = backend.log(result.repository, query, cancel);
                    result.error = page.error;
                    result.commits = page.value;
                    return result;
                }
                result.right = Source::workingTree();
                result.rightLabel = QStringLiteral("工作副本");
                if (requestedMode == Head || requestedMode == Staged) {
                    result.left = Source::at(result.repository.head.isEmpty() ? QStringLiteral("HEAD") : result.repository.head);
                    result.leftLabel = QStringLiteral("HEAD %1").arg(result.repository.head.left(12));
                    if (requestedMode == Staged) {
                        result.right = Source::index(0);
                        result.rightLabel = QStringLiteral("暂存区（Index）");
                    }
                } else if (requestedMode == Index) {
                    result.left = Source::index();
                    result.leftLabel = QStringLiteral("暂存区（Index）");
                } else {
                    if (revisionA.isEmpty() || revisionB.isEmpty()) {
                        result.error = {ErrorCode::InvalidRevision, QStringLiteral("请输入左右两个修订引用。"), {}};
                        return result;
                    }
                    const auto resolvedA = resolveCommit(backend, result.repository, revisionA, cancel);
                    if (!resolvedA.ok()) { result.error = resolvedA.error; return result; }
                    const auto resolvedB = resolveCommit(backend, result.repository, revisionB, cancel);
                    if (!resolvedB.ok()) { result.error = resolvedB.error; return result; }
                    result.left = Source::at(resolvedA.value);
                    result.right = Source::at(resolvedB.value);
                    result.leftLabel = QStringLiteral("%1 (%2)").arg(revisionA, resolvedA.value.left(12));
                    result.rightLabel = QStringLiteral("%1 (%2)").arg(revisionB, resolvedB.value.left(12));
                }
                const auto diff = backend.diff(result.repository, result.left, result.right, cancel);
                result.error = diff.error;
                result.changes = scopedChanges(diff.value, result.scope);
                return result;
            }, [this, requestedMode](const WorkResult &result) {
                repository = result.repository;
                scope = result.scope;
                repositoryReady = true;
                if (requestedMode == History) {
                    appliedHistoryQuery = result.historyQuery;
                    appliedHistoryContext = result.historyContext;
                    populateHistory(result.commits, false);
                    if (history->topLevelItemCount()) history->setCurrentItem(history->topLevelItem(0));
                    else setStatus(appliedHistoryQuery.author.isEmpty() && appliedHistoryQuery.message.isEmpty()
                        ? QStringLiteral("当前路径没有提交记录。")
                        : QStringLiteral("当前路径及日志筛选条件没有匹配的提交。"));
                } else {
                    left = result.left;
                    right = result.right;
                    setDirection(result.leftLabel, result.rightLabel);
                    populateFiles(result.changes);
                    setStatus(QStringLiteral("%1 · %2 个变更文件").arg(repository.root).arg(changes.size()));
                }
                updateControls();
            });
    }

    void showHistoryParentDiff(const Commit &commit)
    {
        const QString parent = commit.parents.value(historyParentIndex);
        const bool merge = commit.parents.size() > 1 && !parent.isEmpty();
        const QString ordinal = QStringLiteral("父提交 %1").arg(historyParentIndex + 1);
        const QString relation = merge ? QStringLiteral("相对%1").arg(ordinal)
                                       : QStringLiteral("相对第一个父提交");
        left = parent.isEmpty() ? Source::empty() : Source::at(parent);
        right = Source::at(commit.id);
        const QString parentLabel = parent.isEmpty() ? QStringLiteral("空版本（根提交）")
            : (merge ? QStringLiteral("%1 %2").arg(ordinal, parent.left(12))
                     : QStringLiteral("第一个父提交 %1").arg(parent.left(12)));
        setDirection(parentLabel, QStringLiteral("提交 %1").arg(commit.id.left(12)));
        const QString explanation = merge
            ? QStringLiteral("下方清单显示此提交%1的变更。\n当前%2：%3").arg(relation, ordinal, parent)
            : QStringLiteral("下方清单显示此提交相对第一个父提交的变更；根提交相对空版本。");
        details->setPlainText(QStringLiteral("提交：%1\n作者：%2 <%3>\n日期：%4\n父提交：%5\n引用：%6\n\n%7\n\n%8")
            .arg(commit.id, commit.author, commit.email, commit.date.toLocalTime().toString(Qt::ISODate),
                 commit.parents.isEmpty() ? QStringLiteral("无（根提交）") : commit.parents.join(QStringLiteral("\n         ")),
                 commit.references, commit.message.isEmpty() ? commit.subject : commit.message, explanation));
        // The previous parent's files are not usable during the new read.
        // Keep the applied path/filter and exact parent/commit sources.
        populateFiles({});
        const Repository repo = repository;
        const Source sourceA = left, sourceB = right;
        const Scope queryScope = scope;
        const QString pending = merge
            ? QStringLiteral("正在读取提交 %1 %2的变更…").arg(commit.id.left(12), relation)
            : QStringLiteral("正在读取提交 %1 的变更…").arg(commit.id.left(12));
        run(pending,
            [repo, sourceA, sourceB, queryScope](const Backend &backend, RepositoryCache &, const std::atomic_bool *cancel) {
                WorkResult result;
                const auto diff = backend.diff(repo, sourceA, sourceB, cancel);
                result.error = diff.error;
                result.changes = scopedChanges(diff.value, queryScope);
                return result;
            }, [this, relation](const WorkResult &result) {
                populateFiles(result.changes);
                setStatus(QStringLiteral("已加载 %1 条提交 · 当前提交 %2 个变更文件（%3）")
                          .arg(commits.size()).arg(changes.size()).arg(relation));
            });
    }

    void selectCommit()
    {
        if (currentMode != History || !repositoryReady) return;
        const int index = selectedHistoryIndex();
        if (index == historySelectedIndex) return;
        const QScopedValueRollback<bool> preparing(preparingHistoryDiff, true);
        if (index < 0) {
            resetHistoryCommitSelection();
            stop(false);
            populateFiles({});
            details->clear();
            leftLabel.clear();
            rightLabel.clear();
            description->setText(QStringLiteral("请选择要查看的提交。"));
            setStatus(QStringLiteral("未选择提交。"));
            return;
        }
        // A genuinely different selected commit starts at its first
        // parent. Appending another history page leaves this index intact.
        historySelectedIndex = index;
        historyParentIndex = 0;
        const Commit commit = commits.at(index);
        configureHistoryParentItems(&commit);
        showHistoryParentDiff(commit);
    }

    void chooseHistoryParent(int row)
    {
        const QScopedValueRollback<bool> preparing(preparingHistoryDiff, true);
        const auto restoreChoice = [this] {
            const QSignalBlocker blocker(historyParent);
            if (historyParentIndex >= 0 && historyParentIndex < historyParent->count())
                historyParent->setCurrentIndex(historyParentIndex);
        };
        const int index = selectedHistoryIndex();
        if (!historyDraftReady() || index < 0 || index != historySelectedIndex
            || !historyParent->isVisibleTo(q) || !historyParent->isEnabled()
            || row < 0 || row >= commits.at(index).parents.size() || row >= historyParent->count()
            || historyParent->currentIndex() != row
            || historyParent->itemData(row).toString() != commits.at(index).parents.at(row)
            || selectedHistoryCommitId() != commits.at(index).id || !verifyHistoryDraftContext()) {
            restoreChoice();
            return;
        }
        if (row == historyParentIndex) return;
        historyParentIndex = row;
        const Commit commit = commits.at(index);
        historyParent->setToolTip(QStringLiteral("当前父提交：%1").arg(commit.parents.at(row)));
        showHistoryParentDiff(commit);
    }

    void loadMore()
    {
        if (preparingHistoryDiff || busy || currentMode != History || !repositoryReady || !hasMore) return;
        const Repository repo = repository;
        LogQuery query = appliedHistoryQuery;
        query.skip = commits.size();
        query.limit = PageSize;
        run(QStringLiteral("正在加载更多提交…"),
            [repo, query](const Backend &backend, RepositoryCache &, const std::atomic_bool *cancel) {
                WorkResult result;
                const auto page = backend.log(repo, query, cancel);
                result.error = page.error;
                result.commits = page.value;
                return result;
            }, [this](const WorkResult &result) {
                populateHistory(result.commits, true);
                QString message = QStringLiteral("已加载 %1 条提交；变更清单仍对应选中的提交。").arg(commits.size());
                if (historySelectedIndex >= 0 && historySelectedIndex < commits.size()
                    && commits.at(historySelectedIndex).parents.size() > 1)
                    message += QStringLiteral("（相对父提交 %1）").arg(historyParentIndex + 1);
                setStatus(message);
            });
    }

    void compare()
    {
        if (busy || !available || !repositoryReady) return;
        const int index = selectedChangeIndex();
        if (index < 0) return;
        const Change change = changes.at(index);
        if (change.conflict && (left.kind == SourceKind::Index || right.kind == SourceKind::Index)) {
            showError({ErrorCode::Conflict, QStringLiteral("此文件存在未解决的暂存区冲突，无法读取 stage 0。可与 HEAD 比对，或使用三方合并处理冲突。"), {}});
            return;
        }
        Source sourceA = left, sourceB = right;
        const QString state = change.status.trimmed();
        // A loaded deletion list may be older than its mutable source.
        // Read actual stage 0 / working-tree content and prove absence.
        const bool stagedDeletion = currentMode == Staged && state.startsWith('D')
            && sourceB.kind == SourceKind::Index && sourceB.stage == 0;
        const bool workingTreeDeletion = (currentMode == Head || currentMode == Index)
            && state.startsWith('D') && sourceB.kind == SourceKind::WorkingTree;
        const bool addition = state.startsWith('A') || state.startsWith('?');
        // 对未跟踪行重新读取暂存区，避免在外部暂存后仍把左侧当作空文件。
        // git add -N 在索引中保留占位记录，但 git diff 仍把它标为 A。
        const bool untrackedAgainstIndex = state.startsWith('?') && sourceA.kind == SourceKind::Index;
        if (addition && !untrackedAgainstIndex) sourceA = Source::empty();
        if (state.startsWith('D') && !stagedDeletion && !workingTreeDeletion) sourceB = Source::empty();
        const QString pathA = change.oldPath.isEmpty() ? change.path : change.oldPath;
        const QString pathB = change.path;
        const Repository repo = repository;
        const QString labelA = addition || sourceA.kind == SourceKind::Empty ? QStringLiteral("空版本（新增文件）") : leftLabel;
        const QString labelB = stagedDeletion || workingTreeDeletion || sourceB.kind == SourceKind::Empty
            ? QStringLiteral("空版本（已删除文件）") : rightLabel;
        run(QStringLiteral("正在读取只读比较快照…"),
            [repo, pathA, pathB, sourceA, sourceB, labelA, labelB, stagedDeletion, workingTreeDeletion, addition](const Backend &backend, RepositoryCache &, const std::atomic_bool *cancel) {
                WorkResult result;
                Result<Comparison> comparison;
                if (stagedDeletion)
                    comparison = backend.compareStagedDeletion(repo, pathA, sourceA, pathB, cancel);
                else if (workingTreeDeletion)
                    comparison = backend.compareWorkingTreeDeletion(repo, pathA, sourceA, pathB, cancel);
                else if (addition)
                    comparison = backend.compareAddition(repo, pathB, sourceA, sourceB, cancel);
                else
                    comparison = backend.compare(repo, pathA, sourceA, pathB, sourceB, cancel);
                result.error = comparison.error;
                result.comparison = comparison.value;
                if (comparison.ok()) {
                    result.comparison.leftLabel = labelA + QStringLiteral(" · ") + pathA;
                    result.comparison.rightLabel = labelB + QStringLiteral(" · ") + pathB;
                    result.comparison.title = pathB + QStringLiteral(" · ") + labelA + QStringLiteral(" → ") + labelB;
                }
                return result;
            }, [this](const WorkResult &result) {
                setStatus(QStringLiteral("只读比较已就绪：%1").arg(result.comparison.title));
                emit q->compareRequested(result.comparison);
            });
    }

    void compareSelectedSources(const Source &from, const Source &to)
    {
        const int index = selectedChangeIndex();
        if (busy || !repositoryReady || index < 0) return;
        const auto repo = repository;
        const auto change = changes.at(index);
        if (from.kind == SourceKind::Revision) {
            if (!verifyHistoryDraftContext() || from.revision.isEmpty()
                || from.revision != right.revision || historySelectedIndex != selectedHistoryIndex()) return;
        } else if (!change.conflict) return;
        // 指向选中提交中的新路径，不沿用其父提交的旧文件名。
        run(QStringLiteral("Reading comparison snapshots..."),
            [repo, change, from, to](const Backend &backend, RepositoryCache &, const std::atomic_bool *cancel) {
                WorkResult result;
                const auto capture = backend.compare(repo, change.path, from, change.path, to, cancel);
                result.error = capture.error;
                result.comparison = capture.value;
                return result;
            }, [this](const WorkResult &result) {
                setStatus(result.comparison.title);
                emit q->compareRequested(result.comparison);
            });
    }

    QVector<Change> visibleChanges() const
    {
        QVector<Change> visible;
        for (int row = 0; row < files->topLevelItemCount(); ++row) {
            const auto *item = files->topLevelItem(row);
            if (!item->isHidden()) visible.append(changes.at(item->data(0, Qt::UserRole).toInt()));
        }
        return visible;
    }

    void exportReport(bool historyReport)
    {
        QJsonArray rows;
        QJsonObject report;
        if (historyReport) {
            for (const auto &commit : commits) {
                rows.append(QJsonObject{{"id", commit.id}, {"parents", QJsonArray::fromStringList(commit.parents)},
                                        {"author", commit.author}, {"email", commit.email},
                                        {"date", commit.date.toString(Qt::ISODate)}, {"message", commit.message},
                                        {"references", commit.references}});
            }
            report = {{"revision", appliedHistoryQuery.revision}, {"path", scope.path},
                      {"author", appliedHistoryQuery.author}, {"message", appliedHistoryQuery.message},
                      {"ignoreCase", appliedHistoryQuery.ignoreCase}, {"firstParent", appliedHistoryQuery.firstParent},
                      {"mergesOnly", appliedHistoryQuery.mergesOnly},
                      {"commits", rows}, {"mayHaveMore", hasMore}};
        } else {
            for (const auto &change : visibleChanges()) {
                rows.append(QJsonObject{{"path", change.path}, {"oldPath", change.oldPath},
                                        {"status", change.status}, {"conflict", change.conflict}});
            }
            report = {{"left", left.revision}, {"right", right.revision},
                      {"leftKind", QString::fromLatin1(sourceName(left.kind))},
                      {"rightKind", QString::fromLatin1(sourceName(right.kind))}, {"changes", rows}};
        }
        const QPointer<VcsView> owner(q);
        const auto repo = repository;
        QStringList inputs{scope.path};
        for (const auto &change : changes) inputs << change.path << change.oldPath;
        const auto target = QFileDialog::getSaveFileName(q, QStringLiteral("Export Git report"),
            historyReport ? QStringLiteral("history.json") : QStringLiteral("changes.json"), QStringLiteral("JSON (*.json)"));
        if (!owner || target.isEmpty()) return;
        const auto error = ReviewTools::saveReport(target, QJsonDocument(report), repo, inputs);
        if (!error.isEmpty()) showError({ErrorCode::Io, QStringLiteral("Cannot save report: ") + error, target});
        else setStatus(QStringLiteral("Exported %1 rows to %2").arg(rows.size()).arg(target));
    }

    static const char *sourceName(SourceKind kind)
    {
        switch (kind) {
        case SourceKind::Revision: return "revision";
        case SourceKind::WorkingTree: return "workingTree";
        case SourceKind::Index: return "index";
        case SourceKind::Empty: return "empty";
        }
        return "";
    }

    void buildReviewMenu(QWidget *panel)
    {
        using namespace ReviewTools;
        reviewButton = menuButton(panel, "vcsReview", "Review");
        auto *menu = reviewButton->menu();
        historyWorking = action(menu, "vcsHistoryWorking", "Compare commit with working tree", [this] {
            compareSelectedSources(Source::at(selectedHistoryCommitId()), Source::workingTree());
        });
        historyIndex = action(menu, "vcsHistoryIndex", "Compare commit with index", [this] {
            compareSelectedSources(Source::at(selectedHistoryCommitId()), Source::index());
        });
        conflictMenu = menu->addMenu(QStringLiteral("Compare conflict stages"));
        action(conflictMenu, "vcsOursTheirs", "Ours vs. theirs", [this] {
            compareSelectedSources(Source::index(2), Source::index(3));
        });
        action(conflictMenu, "vcsBaseOurs", "Base vs. ours", [this] {
            compareSelectedSources(Source::index(1), Source::index(2));
        });
        action(conflictMenu, "vcsBaseTheirs", "Base vs. theirs", [this] {
            compareSelectedSources(Source::index(1), Source::index(3));
        });
        menu->addSeparator();
        copyPath = action(menu, "vcsCopyPath", "Copy selected relative path", [this] {
            const int row = selectedChangeIndex();
            if (row >= 0) copyText(changes.at(row).path);
        });
        action(menu, "vcsCopyVisible", "Copy visible paths", [this] {
            QStringList names;
            for (const auto &item : visibleChanges()) names.append(item.path);
            if (!names.isEmpty()) copyText(names.join('\n'));
        });
        action(menu, "vcsExportChanges", "Export visible changes as JSON...", [this] { exportReport(false); });
        menu->addSeparator();
        const auto apply = [this] { applyChangeFilters(); };
        matchCase = action(menu, "vcsMatchCase", "Match path case", apply);
        matchCase->setCheckable(true);
        fileNameOnly = action(menu, "vcsFileNameOnly", "Search file names only", apply);
        fileNameOnly->setCheckable(true);
        hideUntracked = action(menu, "vcsHideUntracked", "Hide untracked files", apply);
        hideUntracked->setCheckable(true);
        action(menu, "vcsClearFilters", "Reset change filters", [this] {
            matchCase->setChecked(false);
            fileNameOnly->setChecked(false);
            hideUntracked->setChecked(false);
            changePathFilter->clear();
            changeTypeFilter->setCurrentIndex(0);
            applyChangeFilters();
        });
    }

    void buildHistoryMenu()
    {
        using namespace ReviewTools;
        historyTools = menuButton(historyPanel, "vcsHistoryTools", "History");
        auto *menu = historyTools->menu();
        copyCommit = action(menu, "vcsCopyCommit", "Copy full commit ID", [this] {
            if (verifyHistoryDraftContext()) copyText(selectedHistoryCommitId());
        });
        copyMessage = action(menu, "vcsCopyMessage", "Copy full commit message", [this] {
            if (verifyHistoryDraftContext() && selectedHistoryIndex() >= 0)
                copyText(commits.at(selectedHistoryIndex()).message);
        });
        filterAuthor = action(menu, "vcsFilterAuthor", "Filter by this author's email", [this] {
            if (!verifyHistoryDraftContext() || selectedHistoryIndex() < 0) return;
            const auto &entry = commits.at(selectedHistoryIndex());
            historyAuthorFilter->setText(entry.email.isEmpty() ? entry.author : QStringLiteral("<%1>").arg(entry.email));
            refresh(true);
        });
        auto *save = action(menu, "vcsExportHistory", "Export loaded history as JSON...", [this] { exportReport(true); });
        QObject::connect(menu, &QMenu::aboutToShow, q, [this, save] { save->setEnabled(!commits.isEmpty()); });
        menu->addSeparator();
        const auto reload = [this] { if (currentMode == History) refresh(false); };
        ignoreCase = action(menu, "vcsHistoryIgnoreCase", "Ignore case in author and message", reload);
        ignoreCase->setCheckable(true);
        mergesOnly = action(menu, "vcsHistoryMerges", "Merge commits only", reload);
        mergesOnly->setCheckable(true);
        firstParent = action(menu, "vcsHistoryFirstParent", "Follow first parent only", reload);
        firstParent->setCheckable(true);
    }

    void changeMode(Mode requestedMode, const HistoryRevisionContext &expected = {})
    {
        if (requestedMode < Head || requestedMode > Staged || currentMode == requestedMode) return;
        currentMode = requestedMode;
        const QSignalBlocker blocker(mode);
        mode->setCurrentIndex(requestedMode);
        configureMode();
        refresh(false, expected);
    }

    void configureMode()
    {
        revisions->setVisible(currentMode == Revisions);
        historyPanel->setVisible(currentMode == History);
        details->setVisible(currentMode == History);
        if (currentMode == History)
            description->setText(QStringLiteral("选择提交查看父提交变更；合并提交默认第一个，可切换；根提交相对空版本。"));
        else if (currentMode == Head) description->setText(QStringLiteral("HEAD → 工作副本 · 只读比较"));
        else if (currentMode == Index) description->setText(QStringLiteral("暂存区（Index）→ 工作副本 · 只读比较"));
        else if (currentMode == Staged) description->setText(QStringLiteral("HEAD → 暂存区（Index） · 只读比较"));
        else description->setText(QStringLiteral("左侧修订 → 右侧修订 · 直接比较两个提交，只读"));
        mainLayout->setWrappedMinimum(currentMode == History);
    }

    void buildUi(const QString &initialPath)
    {
        mainLayout = new HistoryMinimumLayout(q, false);
        auto *layout = mainLayout;
        auto *pathRow = new QHBoxLayout;
        pathRow->addWidget(new QLabel(QStringLiteral("仓库路径"), q));
        path = new QLineEdit(initialPath, q);
        path->setObjectName(QStringLiteral("vcsPath"));
        path->setPlaceholderText(QStringLiteral("Git 仓库内的文件或目录"));
        pathRow->addWidget(path, 1);
        auto *browse = new QPushButton(QStringLiteral("选择目录…"), q);
        pathRow->addWidget(browse);
        refreshButton = new QPushButton(QStringLiteral("刷新"), q);
        refreshButton->setObjectName(QStringLiteral("vcsRefresh"));
        pathRow->addWidget(refreshButton);
        cancelButton = new QPushButton(QStringLiteral("取消"), q);
        cancelButton->setObjectName(QStringLiteral("vcsCancel"));
        pathRow->addWidget(cancelButton);
        layout->addLayout(pathRow);

        auto *modeRow = new QHBoxLayout;
        mode = new QComboBox(q);
        mode->setObjectName(QStringLiteral("vcsMode"));
        mode->addItems({QStringLiteral("与 HEAD 比对"), QStringLiteral("与暂存区比对"),
                        QStringLiteral("比较两个修订"), QStringLiteral("提交日志"),
                        QStringLiteral("审阅已暂存变更（HEAD → 暂存区）")});
        modeRow->addWidget(mode);
        revisions = new QWidget(q);
        auto *revisionRow = new QHBoxLayout(revisions);
        revisionRow->setContentsMargins(0, 0, 0, 0);
        revisionRow->addWidget(new QLabel(QStringLiteral("左修订"), revisions));
        leftRevision = new QLineEdit(QStringLiteral("HEAD~1"), revisions);
        leftRevision->setObjectName(QStringLiteral("vcsLeftRevision"));
        leftRevision->setPlaceholderText(QStringLiteral("提交哈希、分支、标签或 HEAD~2"));
        revisionRow->addWidget(leftRevision, 1);
        browseLeftReference = new QPushButton(QStringLiteral("浏览…"), revisions);
        browseLeftReference->setObjectName(QStringLiteral("vcsBrowseLeftReference"));
        browseLeftReference->setAccessibleName(QStringLiteral("浏览左侧修订引用"));
        browseLeftReference->setToolTip(QStringLiteral("从本地保存的完整引用名称选择左修订；刷新后才应用。"));
        revisionRow->addWidget(browseLeftReference);
        revisionRow->addWidget(new QLabel(QStringLiteral("右修订"), revisions));
        rightRevision = new QLineEdit(QStringLiteral("HEAD"), revisions);
        rightRevision->setObjectName(QStringLiteral("vcsRightRevision"));
        revisionRow->addWidget(rightRevision, 1);
        browseRightReference = new QPushButton(QStringLiteral("浏览…"), revisions);
        browseRightReference->setObjectName(QStringLiteral("vcsBrowseRightReference"));
        browseRightReference->setAccessibleName(QStringLiteral("浏览右侧修订引用"));
        browseRightReference->setToolTip(QStringLiteral("从本地保存的完整引用名称选择右修订；刷新后才应用。"));
        revisionRow->addWidget(browseRightReference);
        auto *swap = new QToolButton(revisions);
        swap->setObjectName(QStringLiteral("vcsSwapRevisions"));
        swap->setText(QStringLiteral("Swap"));
        swap->setToolTip(QStringLiteral("Swap revision drafts. Refresh to apply."));
        revisionRow->addWidget(swap);
        QObject::connect(swap, &QToolButton::clicked, q, [this] {
            const auto saved = leftRevision->text();
            leftRevision->setText(rightRevision->text());
            rightRevision->setText(saved);
        });
        modeRow->addWidget(revisions, 1);
        modeRow->addStretch();
        layout->addLayout(modeRow);
        description = new QLabel(q);
        description->setObjectName(QStringLiteral("vcsDirection"));
        description->setTextFormat(Qt::PlainText);
        description->setWordWrap(true);
        layout->addWidget(description);

        auto *splitter = new QSplitter(Qt::Horizontal, q);
        historyPanel = new QWidget(splitter);
        auto *historyLayout = new HistoryMinimumLayout(historyPanel);
        historyLayout->setContentsMargins(0, 0, 0, 0);
        historyAuthorFilter = new QLineEdit(historyPanel);
        historyAuthorFilter->setObjectName(QStringLiteral("vcsHistoryAuthorFilter"));
        historyAuthorFilter->setAccessibleName(QStringLiteral("提交作者筛选"));
        historyAuthorFilter->setPlaceholderText(QStringLiteral("作者姓名或邮箱"));
        historyAuthorFilter->setClearButtonEnabled(true);
        historyLayout->addWidget(historyAuthorFilter);
        auto *historyFilterRow = new QHBoxLayout;
        historyMessageFilter = new QLineEdit(historyPanel);
        historyMessageFilter->setObjectName(QStringLiteral("vcsHistoryMessageFilter"));
        historyMessageFilter->setAccessibleName(QStringLiteral("完整提交消息筛选"));
        historyMessageFilter->setPlaceholderText(QStringLiteral("完整提交消息包含…"));
        historyMessageFilter->setClearButtonEnabled(true);
        historyFilterRow->addWidget(historyMessageFilter, 1);
        applyHistoryFiltersButton = new QPushButton(QStringLiteral("应用筛选"), historyPanel);
        applyHistoryFiltersButton->setObjectName(QStringLiteral("vcsApplyHistoryFilters"));
        applyHistoryFiltersButton->setToolTip(QStringLiteral("应用作者与消息条件，重新查询当前路径的提交日志。清空两项后应用可恢复全部。"));
        historyFilterRow->addWidget(applyHistoryFiltersButton);
        historyLayout->addLayout(historyFilterRow);
        historyFilterStatus = new QLabel(historyPanel);
        historyFilterStatus->setObjectName(QStringLiteral("vcsHistoryFilterStatus"));
        historyFilterStatus->setTextFormat(Qt::PlainText);
        historyFilterStatus->setWordWrap(true);
        historyLayout->addWidget(historyFilterStatus);
        history = new HistoryTreeWidget(historyPanel);
        history->setObjectName(QStringLiteral("vcsCommits"));
        history->setHeaderLabels({QStringLiteral("修订"), QStringLiteral("作者"), QStringLiteral("日期"), QStringLiteral("消息")});
        history->setRootIsDecorated(false);
        history->setUniformRowHeights(true);
        history->setColumnWidth(0, 110);
        history->setColumnWidth(1, 120);
        history->setColumnWidth(2, 165);
        historyLayout->addWidget(history);
        loadMoreButton = new QPushButton(QStringLiteral("加载更多"), historyPanel);
        loadMoreButton->setObjectName(QStringLiteral("vcsLoadMore"));
        buildHistoryMenu();
        auto *historyActions = new QHBoxLayout;
        historyActions->addWidget(loadMoreButton, 1);
        historyActions->addWidget(historyTools);
        historyLayout->addLayout(historyActions);

        auto *historyRevisionRow = new QHBoxLayout;
        historyUseLeft = new QPushButton(QStringLiteral("设为左修订"), historyPanel);
        historyUseLeft->setObjectName(QStringLiteral("vcsHistoryUseLeftRevision"));
        historyUseLeft->setToolTip(QStringLiteral("将当前日志提交的完整哈希填入左修订草稿，不立即比较。"));
        historyRevisionRow->addWidget(historyUseLeft);
        historyUseRight = new QPushButton(QStringLiteral("设为右修订"), historyPanel);
        historyUseRight->setObjectName(QStringLiteral("vcsHistoryUseRightRevision"));
        historyUseRight->setToolTip(QStringLiteral("将当前日志提交的完整哈希填入右修订草稿，不立即比较。"));
        historyRevisionRow->addWidget(historyUseRight);
        historyCompareRevisions = new QPushButton(QStringLiteral("比较左右修订"), historyPanel);
        historyCompareRevisions->setObjectName(QStringLiteral("vcsHistoryCompareRevisions"));
        historyCompareRevisions->setToolTip(QStringLiteral("在当前日志路径中直接比较下方显示的左右修订草稿。"));
        historyRevisionRow->addWidget(historyCompareRevisions);
        historyLayout->addLayout(historyRevisionRow);
        historyRevisionDraftSummary = new QLabel(historyPanel);
        historyRevisionDraftSummary->setObjectName(QStringLiteral("vcsHistoryRevisionDraftSummary"));
        historyRevisionDraftSummary->setTextFormat(Qt::PlainText);
        historyRevisionDraftSummary->setWordWrap(true);
        historyLayout->addWidget(historyRevisionDraftSummary);

        auto *rightPanel = new QWidget(splitter);
        auto *rightLayout = new QVBoxLayout(rightPanel);
        rightLayout->setContentsMargins(0, 0, 0, 0);
        historyParent = new QComboBox(rightPanel);
        historyParent->setObjectName(QStringLiteral("vcsHistoryParent"));
        historyParent->setAccessibleName(QStringLiteral("合并提交父版本"));
        historyParent->setToolTip(QStringLiteral("选择当前合并提交相对于哪个父提交查看文件变更。"));
        historyParent->setSizeAdjustPolicy(QComboBox::AdjustToContents);
        historyParent->hide();
        rightLayout->addWidget(historyParent);
        details = new QPlainTextEdit(rightPanel);
        details->setObjectName(QStringLiteral("vcsCommitDetails"));
        details->setReadOnly(true);
        details->setMaximumHeight(220);
        rightLayout->addWidget(details);

        auto *changeFilterRow = new QHBoxLayout;
        changePathFilter = new QLineEdit(rightPanel);
        changePathFilter->setObjectName(QStringLiteral("vcsChangePathFilter"));
        changePathFilter->setPlaceholderText(QStringLiteral("筛选旧路径或新路径"));
        changePathFilter->setAccessibleName(QStringLiteral("变更文件路径筛选"));
        changePathFilter->setToolTip(QStringLiteral("按实际旧路径或新路径的字面文本筛选（不区分大小写），不重新查询 Git。"));
        changePathFilter->setClearButtonEnabled(true);
        changeFilterRow->addWidget(changePathFilter, 1);
        changeTypeFilter = new QComboBox(rightPanel);
        changeTypeFilter->setObjectName(QStringLiteral("vcsChangeTypeFilter"));
        changeTypeFilter->setAccessibleName(QStringLiteral("变更类型筛选"));
        changeTypeFilter->setToolTip(QStringLiteral("与路径筛选同时生效。"));
        changeTypeFilter->addItem(QStringLiteral("全部类型"), QString());
        // Use exactly the same status categorization as the change rows.
        for (const QString &state : {QStringLiteral("M"), QStringLiteral("A"), QStringLiteral("D"),
                                    QStringLiteral("R"), QStringLiteral("C"), QStringLiteral("T"),
                                    QStringLiteral("U"), QStringLiteral("??"), QStringLiteral("!!")}) {
            Change example;
            example.status = state;
            example.conflict = state == QStringLiteral("U");
            const QString label = changeLabel(example);
            changeTypeFilter->addItem(label, label);
        }
        changeFilterRow->addWidget(changeTypeFilter);
        changeVisibleCount = new QLabel(QStringLiteral("可见 0 / 共 0"), rightPanel);
        changeVisibleCount->setObjectName(QStringLiteral("vcsChangeVisibleCount"));
        changeVisibleCount->setTextFormat(Qt::PlainText);
        changeVisibleCount->setToolTip(QStringLiteral("当前比较结果中可见的变更文件数 / 全部变更文件数。"));
        changeFilterRow->addWidget(changeVisibleCount);
        rightLayout->addLayout(changeFilterRow);
        files = new QTreeWidget(rightPanel);
        files->setObjectName(QStringLiteral("vcsChanges"));
        files->setHeaderLabels({QStringLiteral("状态"), QStringLiteral("旧路径"), QStringLiteral("路径")});
        files->setRootIsDecorated(false);
        files->setUniformRowHeights(true);
        files->setColumnWidth(0, 90);
        files->setColumnWidth(1, 190);
        files->header()->setStretchLastSection(true);
        rightLayout->addWidget(files, 1);
        compareButton = new QPushButton(QStringLiteral("打开所选文件的只读比较"), rightPanel);
        compareButton->setObjectName(QStringLiteral("vcsCompare"));
        buildReviewMenu(rightPanel);
        auto *fileActions = new QHBoxLayout;
        fileActions->addWidget(compareButton, 1);
        fileActions->addWidget(reviewButton);
        rightLayout->addLayout(fileActions);
        splitter->setStretchFactor(0, 1);
        splitter->setStretchFactor(1, 1);
        layout->addWidget(splitter, 1);

        auto *statusRow = new QHBoxLayout;
        status = new QLabel(q);
        status->setObjectName(QStringLiteral("vcsStatus"));
        status->setTextFormat(Qt::PlainText);
        status->setWordWrap(true);
        status->setTextInteractionFlags(Qt::TextSelectableByMouse);
        statusRow->addWidget(status, 1);
        progress = new QProgressBar(q);
        progress->setRange(0, 0);
        progress->setMaximumWidth(130);
        statusRow->addWidget(progress);
        layout->addLayout(statusRow);

        QObject::connect(refreshButton, &QPushButton::clicked, q, &VcsView::refresh);
        QObject::connect(cancelButton, &QPushButton::clicked, q, &VcsView::cancel);
        QObject::connect(path, &QLineEdit::returnPressed, q, &VcsView::refresh);
        QObject::connect(leftRevision, &QLineEdit::returnPressed, q, &VcsView::refresh);
        QObject::connect(rightRevision, &QLineEdit::returnPressed, q, &VcsView::refresh);
        QObject::connect(browseLeftReference, &QPushButton::clicked, q, [this] { browseReferences(leftRevision); });
        QObject::connect(browseRightReference, &QPushButton::clicked, q, [this] { browseReferences(rightRevision); });
        for (QLineEdit *field : {path, leftRevision, rightRevision})
            QObject::connect(field, &QLineEdit::textChanged, q, [this, field] { invalidateReferenceDraft(field); });
        QObject::connect(browse, &QPushButton::clicked, q, [this] {
            const QString directory = QFileDialog::getExistingDirectory(q, QStringLiteral("选择 Git 仓库内的目录"), path->text());
            if (!directory.isEmpty()) q->setPath(directory);
        });
        QObject::connect(mode, QOverload<int>::of(&QComboBox::currentIndexChanged), q, [this](int index) {
            q->setMode(static_cast<Mode>(index));
        });
        QObject::connect(changePathFilter, &QLineEdit::textChanged, q, [this] { applyChangeFilters(); });
        QObject::connect(changeTypeFilter, QOverload<int>::of(&QComboBox::currentIndexChanged), q,
                         [this](int) { applyChangeFilters(); });
        QObject::connect(files, &QTreeWidget::itemSelectionChanged, q, [this] { updateControls(); });
        QObject::connect(files, &QTreeWidget::itemDoubleClicked, q, [this] { compare(); });
        QObject::connect(compareButton, &QPushButton::clicked, q, [this] { compare(); });
        QObject::connect(historyAuthorFilter, &QLineEdit::textChanged, q, [this] { updateHistoryFilterStatus(); });
        QObject::connect(historyMessageFilter, &QLineEdit::textChanged, q, [this] { updateHistoryFilterStatus(); });
        const auto submitHistoryFilters = [this] {
            if (currentMode == History && available)
                refresh(true); // Reuse the current repository snapshot; global Refresh re-detects it.
        };
        QObject::connect(applyHistoryFiltersButton, &QPushButton::clicked, q, submitHistoryFilters);
        QObject::connect(historyAuthorFilter, &QLineEdit::returnPressed, q, submitHistoryFilters);
        QObject::connect(historyMessageFilter, &QLineEdit::returnPressed, q, submitHistoryFilters);
        QObject::connect(history, &QTreeWidget::itemSelectionChanged, q, [this] {
            selectCommit();
            updateHistoryRevisionControls();
        });
        QObject::connect(history, &QTreeWidget::currentItemChanged, q, [this] { updateHistoryRevisionControls(); });
        QObject::connect(historyParent, QOverload<int>::of(&QComboBox::activated), q,
                         [this](int row) { chooseHistoryParent(row); });
        QObject::connect(historyUseLeft, &QPushButton::clicked, q, [this] { chooseHistoryRevision(leftRevision); });
        QObject::connect(historyUseRight, &QPushButton::clicked, q, [this] { chooseHistoryRevision(rightRevision); });
        QObject::connect(historyCompareRevisions, &QPushButton::clicked, q, [this] { compareHistoryRevisions(); });
        QObject::connect(loadMoreButton, &QPushButton::clicked, q, [this] { loadMore(); });
        QObject::connect(history->verticalScrollBar(), &QScrollBar::valueChanged, q, [this](int value) {
            if (value > 0 && value == history->verticalScrollBar()->maximum()) loadMore();
        });
        configureMode();
        updateControls();
    }
};

VcsView::VcsView(const QString &path, QWidget *parent)
    : VcsView(path, QSharedPointer<Vcs::GitBackend>::create(), parent)
{}

VcsView::VcsView(const QString &path, QSharedPointer<Vcs::Backend> backend, QWidget *parent)
    : QWidget(parent), d(new Private(this, backend ? std::move(backend) : QSharedPointer<Vcs::GitBackend>::create()))
{
    qRegisterMetaType<Vcs::Comparison>();
    d->buildUi(path);
    QTimer::singleShot(0, this, [this] { if (!d->started) refresh(); });
}

VcsView::~VcsView() = default;
VcsView::Mode VcsView::mode() const { return d->currentMode; }
QString VcsView::path() const { return d->path->text(); }
bool VcsView::isBusy() const { return d->busy; }

void VcsView::setMode(Mode mode)
{
    // 普通切模式仍保留探测缓存；只有明确的刷新/已选日志修订比较重新探测。
    d->changeMode(mode);
}

void VcsView::setPath(const QString &path)
{
    if (d->path->text() == path) return;
    d->path->setText(path);
    refresh();
}

void VcsView::refresh()
{
    // 显式「重新查询」= 我不相信上一次的结论。这就是 VCS-001 第 4 条里
    // 「路径变化时失效」的另一半：缓存必须有一条**被用户按下去的**失效路径，
    // 否则用户在刚 `git init` 的目录里点刷新，会一直拿到那条被缓存起来的
    // 「这不是仓库」——而且看不出是缓存，只会以为刷新按钮坏了。
    //
    // 只失效当前路径，不整表清空：同一个视图里换过路径之后，别的路径的结论仍然成立。
    d->cache->invalidate(d->path->text());
    d->refresh(true);
}
void VcsView::cancel() { d->stop(true); }
}
