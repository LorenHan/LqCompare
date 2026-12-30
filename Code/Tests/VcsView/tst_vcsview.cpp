#include <QtTest>
#include <QComboBox>
#include <QDialog>
#include <QDialogButtonBox>
#include <QDir>
#include <QElapsedTimer>
#include <QFont>
#include <QFile>
#include <QFileInfo>
#include <QInputMethodEvent>
#include <QKeySequence>
#include <QLabel>
#include <QLineEdit>
#include <QMutex>
#include <QMutexLocker>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QProcess>
#include <QProcessEnvironment>
#include <QRegion>
#include <QSemaphore>
#include <QStandardPaths>
#include <QThreadPool>
#include <QScopedPointer>
#include <QThread>
#include <QTemporaryDir>
#include <QTreeWidget>
#include <atomic>
#include "vcsbackend.h"
#include "vcsview.h"

using namespace LqCompare;
using namespace LqCompare::Vcs;

namespace {
struct DiffCall { QString root; Source left, right; };
struct ContentCall { QString path; Source source; };

// Records the actual backend boundary. A blocked diff deliberately returns its
// original result even after cancellation, to exercise the view's stale-result
// protection independently of a cooperative Git process.
class FakeBackend final : public Backend {
public:
    FakeBackend() : guiThread(QCoreApplication::instance()->thread()) {}

    Error availability() const override
    {
        recordThread();
        QMutexLocker lock(&mutex);
        return unavailable;
    }
    Result<Repository> detectRepo(const QString &path, const std::atomic_bool *) const override
    {
        recordThread();
        QMutexLocker lock(&mutex);
        ++detectCount;
        Repository repo;
        repo.root = fixedRoot.isEmpty() ? path : fixedRoot;
        repo.gitDirectory = repo.root + "/.git";
        repo.commonDirectory = repo.gitDirectory;
        repo.hasHead = hasHead;
        repo.head = hasHead ? QString(40, 'a') : QString();
        repo.branch = "main";
        return {repo, detectionError};
    }
    Result<QVector<Change>> status(const Repository &, const std::atomic_bool *) const override
    {
        recordThread();
        QMutexLocker lock(&mutex);
        return {changes, {}};
    }
    Result<QVector<Commit>> log(const Repository &, const LogQuery &query,
                                const std::atomic_bool *cancel) const override
    {
        recordThread();
        QVector<Commit> result;
        {
            QMutexLocker lock(&mutex);
            logs.append(query);
            if (query.limit == 1) {
                Commit resolved;
                resolved.id = "resolved:" + query.revision;
                return {{resolved}, {}};
            }
            // Match the existing literal query fields before pagination.
            // This fake records the actual query; a separate temporary real
            // repository verifies Git's native filtering behavior.
            QVector<Commit> matching;
            for (const Commit &entry : commits) {
                const QString author = entry.author + QStringLiteral(" <") + entry.email + QStringLiteral(">");
                if ((!query.author.isEmpty() && !author.contains(query.author, Qt::CaseSensitive))
                    || (!query.message.isEmpty() && !entry.message.contains(query.message, Qt::CaseSensitive)))
                    continue;
                matching.append(entry);
            }
            result = matching.mid(query.skip, query.limit);
        }
        if (blockNextLog.exchange(false)) {
            blockedLogEntered.store(true);
            // Return the old captured response only when the fixture
            // releases it. The RAII guard releases on every test exit.
            blockedLogRelease.acquire();
            if (cancel && cancel->load()) logCancellationObserved.store(true);
            blockedLogExited.store(true);
        }
        return {result, {}};
    }
    Result<QVector<Change>> diff(const Repository &repo, const Source &left,
                                 const Source &right, const std::atomic_bool *cancel) const override
    {
        recordThread();
        QVector<Change> result;
        Error error;
        {
            QMutexLocker lock(&mutex);
            diffs.append({repo.root, left, right});
            result = changes;
            error = diffError;
        }
        if (blockNextDiff.exchange(false)) {
            blockedEntered.store(true);
            QElapsedTimer timer;
            timer.start();
            while (!releaseBlocked.load() && timer.elapsed() < 5000) {
                if (cancel && cancel->load()) cancellationObserved.store(true);
                QThread::msleep(2);
            }
            blockedExited.store(true);
        }
        return {result, error};
    }
    Result<FileContent> catFile(const Repository &, const QString &path, const Source &source,
                                const std::atomic_bool *) const override
    {
        recordThread();
        QMutexLocker lock(&mutex);
        contents.append({path, source});
        FileContent content;
        content.label = sourceLabel(source) + ":" + path;
        // Opt-in exact fixture absence, never inferred from a D list row.
        if (source.kind == SourceKind::WorkingTree && !absentWorkingTreePath.isEmpty()
            && path == absentWorkingTreePath) return {content, {}};
        content.exists = source.kind != SourceKind::Empty;
        content.bytes = payload(path, source);
        content.objectId = "fake-object";
        return {content, {}};
    }
    Result<QVector<Reference>> references(const Repository &repo, const std::atomic_bool *cancel) const override
    {
        recordThread();
        QVector<Reference> result;
        {
            QMutexLocker lock(&mutex);
            referencePaths.append(repo.root);
            result = refs;
        }
        if (blockNextReference.exchange(false)) {
            blockedReferenceEntered.store(true);
            blockedReferenceRelease.acquire();
            if (cancel && cancel->load()) referenceCancellationObserved.store(true);
            blockedReferenceExited.store(true);
        }
        return {result, {}};
    }
    Result<QVector<BlameLine>> blame(const Repository &, const QString &, const QString &,
                                    const std::atomic_bool *) const override
    { recordThread(); return {}; }

    static QByteArray payload(const QString &path, const Source &source)
    {
        if (source.kind == SourceKind::Empty) return {};
        return QString("kind=%1;revision=%2;path=%3\n")
                .arg(int(source.kind)).arg(source.revision, path).toUtf8();
    }
    void setChanges(QVector<Change> value)
    { QMutexLocker lock(&mutex); changes = std::move(value); }
    void setAbsentWorkingTreePath(const QString &value)
    { QMutexLocker lock(&mutex); absentWorkingTreePath = value; }
    void setCommits(QVector<Commit> value)
    { QMutexLocker lock(&mutex); commits = std::move(value); }
    void setReferences(QVector<Reference> value)
    { QMutexLocker lock(&mutex); refs = std::move(value); }
    QStringList referenceRoots() const
    { QMutexLocker lock(&mutex); return referencePaths; }
    void setHead(bool value)
    { QMutexLocker lock(&mutex); hasHead = value; }
    void setRoot(const QString &value)
    { QMutexLocker lock(&mutex); fixedRoot = value; }
    void setUnavailable(Error value)
    { QMutexLocker lock(&mutex); unavailable = std::move(value); }
    void setDetectionError(Error value)
    { QMutexLocker lock(&mutex); detectionError = std::move(value); }
    QVector<DiffCall> diffCalls() const
    { QMutexLocker lock(&mutex); return diffs; }
    QVector<LogQuery> logCalls() const
    { QMutexLocker lock(&mutex); return logs; }
    QVector<ContentCall> contentCalls() const
    { QMutexLocker lock(&mutex); return contents; }
    int detectCalls() const
    { QMutexLocker lock(&mutex); return detectCount; }

    mutable std::atomic_bool calledOnGui{false};
    mutable std::atomic_bool blockNextDiff{false};
    mutable std::atomic_bool releaseBlocked{false};
    mutable std::atomic_bool blockedEntered{false};
    mutable std::atomic_bool blockedExited{false};
    mutable std::atomic_bool cancellationObserved{false};
    mutable std::atomic_bool blockNextLog{false};
    mutable std::atomic_bool blockedLogEntered{false};
    mutable QSemaphore blockedLogRelease;
    mutable std::atomic_bool blockedLogExited{false};
    mutable std::atomic_bool logCancellationObserved{false};
    mutable std::atomic_bool blockNextReference{false};
    mutable std::atomic_bool blockedReferenceEntered{false};
    mutable QSemaphore blockedReferenceRelease;
    mutable std::atomic_bool blockedReferenceExited{false};
    mutable std::atomic_bool referenceCancellationObserved{false};

private:
    void recordThread() const
    { if (QThread::currentThread() == guiThread) calledOnGui.store(true); }
    QThread *const guiThread;
    mutable QMutex mutex;
    bool hasHead = true;
    QString fixedRoot, absentWorkingTreePath;
    Error unavailable, detectionError, diffError;
    QVector<Change> changes;
    QVector<Commit> commits;
    QVector<Reference> refs;
    mutable QStringList referencePaths;
    mutable int detectCount = 0;
    mutable QVector<DiffCall> diffs;
    mutable QVector<LogQuery> logs;
    mutable QVector<ContentCall> contents;
};

// Hold a completed real Git snapshot just before it is returned to the cache.
// This models a process that finished immediately before its query was cancelled.
class HeldDetectionBackend final : public Backend {
public:
    explicit HeldDetectionBackend(const QString &git) : backend(Options{git}) {}
    Error availability() const override { return backend.availability(); }
    Result<Repository> detectRepo(const QString &path, const std::atomic_bool *cancel) const override
    {
        const int probe = ++probes;
        const auto snapshot = backend.detectRepo(path, cancel);
        if (probe == 1) {
            firstReady.store(true);
            // The completed snapshot is deliberately retained even after cancel.
            release.acquire(); // DetectionCleanup releases this on every test exit.
            firstReturned.store(true);
        }
        return snapshot;
    }
    Result<QVector<Change>> status(const Repository &r, const std::atomic_bool *c) const override
    { return backend.status(r, c); }
    Result<QVector<Commit>> log(const Repository &r, const LogQuery &q, const std::atomic_bool *c) const override
    { return backend.log(r, q, c); }
    Result<QVector<Change>> diff(const Repository &r, const Source &a, const Source &b,
                                 const std::atomic_bool *c) const override
    { return backend.diff(r, a, b, c); }
    Result<FileContent> catFile(const Repository &r, const QString &p, const Source &s,
                                const std::atomic_bool *c) const override
    { return backend.catFile(r, p, s, c); }
    Result<QVector<Reference>> references(const Repository &r, const std::atomic_bool *c) const override
    { return backend.references(r, c); }
    Result<QVector<BlameLine>> blame(const Repository &r, const QString &p, const QString &v,
                                    const std::atomic_bool *c) const override
    { return backend.blame(r, p, v, c); }

    mutable std::atomic_int probes{0};
    mutable std::atomic_bool firstReady{false}, firstReturned{false};
    mutable QSemaphore release;
private:
    GitBackend backend;
};

// Only the synthetic temporary repository is mutated; no user configuration,
// hooks, credentials, or remote is involved.
class ViewGitFixture {
public:
    ViewGitFixture(QString executable, QString root) : git(std::move(executable)), path(std::move(root)) {}
    bool command(const QStringList &arguments, QByteArray *output = nullptr)
    {
        QProcess process;
        auto environment = QProcessEnvironment::systemEnvironment();
        for (const auto &key : environment.keys())
            if (key.startsWith(QStringLiteral("GIT_"), Qt::CaseInsensitive)) environment.remove(key);
        environment.insert("GIT_CONFIG_NOSYSTEM", "1");
        environment.insert("GIT_CONFIG_GLOBAL", QDir(path).filePath(".fixture-no-global-config"));
        process.setProcessEnvironment(environment);
        process.setWorkingDirectory(path);
        process.start(git, arguments);
        const bool finished = process.waitForStarted(5000) && process.waitForFinished(15000);
        if (!finished) { process.kill(); process.waitForFinished(5000); }
        if (output) *output = process.readAllStandardOutput();
        const bool ok = finished && process.exitStatus() == QProcess::NormalExit && process.exitCode() == 0;
        error = QString::fromUtf8(process.readAllStandardError());
        return ok;
    }
    bool init()
    {
        return command({"init", "-q", "--template="})
            && command({"config", "user.name", "VCS View Test"})
            && command({"config", "user.email", "vcs-view@example.invalid"})
            && command({"config", "commit.gpgSign", "false"})
            && command({"config", "core.autocrlf", "false"});
    }
    QString commit(const QByteArray &bytes, const QString &message)
    {
        {
            QFile file(QDir(path).filePath("file.txt"));
            if (!file.open(QIODevice::WriteOnly) || file.write(bytes) != bytes.size()) return {};
        }
        QByteArray head;
        if (!command({"add", "--", "file.txt"}) || !command({"commit", "-q", "-m", message})
                || !command({"rev-parse", "HEAD"}, &head)) return {};
        return QString::fromLatin1(head).trimmed();
    }
    const QString git, path;
    QString error;
};

// Even on an assertion failure the blocked probe must finish before the fixture
// is destroyed, and the previous global thread-pool setting must be restored.
class DetectionCleanup {
public:
    explicit DetectionCleanup(const QSharedPointer<HeldDetectionBackend> &backend)
        : backend(backend), pool(QThreadPool::globalInstance()), threads(pool->maxThreadCount())
    { pool->setMaxThreadCount(qMax(2, threads)); }
    ~DetectionCleanup()
    {
        backend->release.release();
        pool->waitForDone();
        pool->setMaxThreadCount(threads);
    }
private:
    QSharedPointer<HeldDetectionBackend> backend;
    QThreadPool *const pool;
    const int threads;
};

// Open the actual popup and accept one row by keyboard. A just-opened
// QComboBox deliberately suppresses quick mouse releases until real pointer
// movement or its double-click interval; using its native keyboard path
// avoids relying on that timing. Do not change intermediate closed-combo
// values (that would issue separate filters or Git queries).
bool chooseVcsFilterComboItem(QComboBox *combo, int row)
{
    if (!combo || !combo->isVisible() || !combo->isEnabled()
        || row < 0 || row >= combo->count()) return false;
    const int original = combo->currentIndex();
    if (original == row) return true;
    QSignalSpy activated(combo, QOverload<int>::of(&QComboBox::activated));
    QSignalSpy changed(combo, QOverload<int>::of(&QComboBox::currentIndexChanged));
    QTest::mouseClick(combo, Qt::LeftButton);
    auto *popup = combo->view();
    QCoreApplication::processEvents();
    if (!popup || !popup->isVisible() || !popup->hasFocus()) return false;
    const auto pendingSelection = [&]() {
        return popup->isVisible() && popup->hasFocus() && combo->currentIndex() == original
            && activated.isEmpty() && changed.isEmpty();
    };
    QTest::keyClick(popup, Qt::Key_Home);
    if (!pendingSelection() || popup->currentIndex().row() != 0) return false;
    for (int step = 1; step <= row; ++step) {
        QTest::keyClick(popup, Qt::Key_Down);
        if (!pendingSelection() || popup->currentIndex().row() != step) return false;
    }
    QCoreApplication::processEvents();
    const QModelIndex index = combo->model()->index(row, combo->modelColumn(),
                                                    combo->rootModelIndex());
    const QRect visibleRect = popup->visualRect(index).intersected(popup->viewport()->rect());
    const QPoint position = visibleRect.center();
    if (!pendingSelection() || popup->currentIndex() != index
        || visibleRect.isEmpty() || !popup->viewport()->rect().contains(position)
        || popup->indexAt(position) != index) return false;
    QTest::keyClick(popup, Qt::Key_Return);
    return combo->currentIndex() == row && !popup->isVisible()
        && activated.size() == 1 && activated.first().first().toInt() == row
        && changed.size() == 1 && changed.first().first().toInt() == row;
}

QDialog *visibleReferencePicker(QWidget *owner)
{
    for (auto *dialog : owner->findChildren<QDialog *>("vcsReferencePicker"))
        if (dialog->isVisible()) return dialog;
    return nullptr;
}

QTreeWidgetItem *findStoredReference(QTreeWidget *tree, const QString &name)
{
    if (!tree) return nullptr;
    for (int row = 0; row < tree->topLevelItemCount(); ++row) {
        auto *item = tree->topLevelItem(row);
        if (item->text(1) == name) return item;
    }
    return nullptr;
}

int visibleStoredReferences(QTreeWidget *tree)
{
    int visible = 0;
    for (int row = 0; row < tree->topLevelItemCount(); ++row)
        if (!tree->topLevelItem(row)->isHidden()) ++visible;
    return visible;
}

bool chooseStoredReference(QTreeWidget *tree, const QString &name)
{
    auto *item = findStoredReference(tree, name);
    if (!item || item->isHidden() || !tree->isVisible() || !tree->isEnabled()) return false;
    tree->scrollToItem(item, QAbstractItemView::EnsureVisible);
    const QRect rect = tree->visualItemRect(item).intersected(tree->viewport()->rect());
    if (rect.isEmpty() || tree->itemAt(rect.center()) != item) return false;
    QTest::mouseClick(tree->viewport(), Qt::LeftButton, Qt::NoModifier, rect.center());
    return tree->currentItem() == item && item->isSelected() && !item->isHidden();
}

bool chooseHistoryCommit(QTreeWidget *history, const QString &id)
{
    if (!history || !history->isVisible() || !history->isEnabled()) return false;
    for (int row = 0; row < history->topLevelItemCount(); ++row) {
        auto *item = history->topLevelItem(row);
        if (item->toolTip(0) != id || item->isHidden()) continue;
        history->scrollToItem(item, QAbstractItemView::EnsureVisible);
        const QRect hit = history->visualItemRect(item).intersected(history->viewport()->rect());
        if (hit.isEmpty() || history->itemAt(hit.center()) != item) return false;
        QTest::mouseClick(history->viewport(), Qt::LeftButton, Qt::NoModifier, hit.center());
        const auto selected = history->selectedItems();
        return selected.size() == 1 && selected.first() == item && history->currentItem() == item;
    }
    return false;
}

bool typeVcsDraftField(QLineEdit *field, const QString &value)
{
    if (!field || !field->isVisible() || !field->isEnabled()) return false;
    QWidget *owner = field->window();
    if (!owner) return false;
    QTest::mouseClick(field, Qt::LeftButton);
    QApplication::processEvents();
    if (owner->focusWidget() != field) return false;
    if (QApplication::activeWindow() != owner) {
        owner->activateWindow();
        if (!QTest::qWaitForWindowActive(owner)) return false;
    }
    if (!field->hasFocus()) return false;
    QTest::keySequence(field, QKeySequence::SelectAll);
    if (value.isEmpty()) QTest::keyClick(field, Qt::Key_Backspace);
    else QTest::keyClicks(field, value);
    return field->text() == value;
}

bool historyDraftSummaryShows(QLabel *summary, const QString &left, const QString &right)
{
    if (!summary || !summary->isVisible()) return false;
    const QString full = summary->text() + QLatin1Char('\n') + summary->toolTip();
    return summary->text().contains(QStringLiteral("左")) && summary->text().contains(QStringLiteral("右"))
        && full.contains(left) && full.contains(right);
}

QByteArray readFile(const QString &path)
{
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) return "<unreadable fixture>";
    return file.readAll();
}
Change change(const QString &status, const QString &path = "file.txt", const QString &oldPath = {})
{
    Change result;
    result.status = status;
    result.path = path;
    result.oldPath = oldPath;
    return result;
}
Commit commit(const QString &id, const QStringList &parents = {})
{
    Commit result;
    result.id = id;
    result.parents = parents;
    result.author = "Fixture Author";
    result.email = "fixture@example.invalid";
    result.subject = "Fixture subject " + id;
    result.message = result.subject + "\n\nFull commit message.";
    result.date = QDateTime::fromSecsSinceEpoch(1700000000, Qt::UTC);
    return result;
}
}

class VcsViewTests : public QObject {
    Q_OBJECT
private slots:
    void initTestCase()
    { qRegisterMetaType<LqCompare::Vcs::Comparison>(); }

    void headAndIndexUseCorrectSourcesOffGuiThread_data()
    {
        QTest::addColumn<QString>("directoryTemplate");
        QTest::newRow("native-root") << QDir::tempPath() + "/LqCompare-vcs-XXXXXX";
        QTest::newRow("unicode-spaces-root") << QDir::tempPath() + QString::fromUtf8("/LqCompare 仓库-XXXXXX");
    }

    void headAndIndexUseCorrectSourcesOffGuiThread()
    {
        QFETCH(QString, directoryTemplate);
        // 根路径必须是本机完整路径；/virtual 在 Windows 缺少盘符，会与 QFileInfo 的结果不一致。
        QTemporaryDir directory(directoryTemplate);
        QVERIFY(directory.isValid());
        auto backend = QSharedPointer<FakeBackend>::create();
        backend->setChanges({change("M")});
        VcsView view(directory.path(), backend);
        auto *changes = view.findChild<QTreeWidget *>("vcsChanges");
        QVERIFY(changes);
        QTRY_COMPARE(changes->topLevelItemCount(), 1);
        QTRY_VERIFY(!view.isBusy());
        const auto head = backend->diffCalls().last();
        QCOMPARE(int(head.left.kind), int(SourceKind::Revision));
        QCOMPARE(head.left.revision, QString(40, 'a'));
        QCOMPARE(int(head.right.kind), int(SourceKind::WorkingTree));
        QCOMPARE(changes->topLevelItem(0)->text(2), QString("file.txt"));
        const int before = backend->diffCalls().size();
        view.setMode(VcsView::Mode::Index);
        QTRY_VERIFY(backend->diffCalls().size() > before);
        QTRY_VERIFY(!view.isBusy());
        const auto index = backend->diffCalls().last();
        QCOMPARE(int(index.left.kind), int(SourceKind::Index));
        QCOMPARE(int(index.right.kind), int(SourceKind::WorkingTree));
        QVERIFY(!backend->calledOnGui.load());
    }

    void missingGitDisablesVcsControls()
    {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        auto backend = QSharedPointer<FakeBackend>::create();
        backend->setUnavailable({ErrorCode::Unavailable, "未检测到 git 可执行文件", {}});
        VcsView view(directory.path(), backend);
        auto *status = view.findChild<QLabel *>("vcsStatus");
        auto *mode = view.findChild<QComboBox *>("vcsMode");
        auto *compare = view.findChild<QPushButton *>("vcsCompare");
        auto *commits = view.findChild<QTreeWidget *>("vcsCommits");
        QVERIFY(status && mode && compare && commits);
        QTRY_VERIFY(status->text().contains("未检测到 git"));
        QVERIFY(!mode->isEnabled());
        QVERIFY(!compare->isEnabled());
        QVERIFY(!commits->isEnabled());
        QVERIFY(backend->diffCalls().isEmpty());
        QVERIFY(backend->logCalls().isEmpty());
        QCOMPARE(backend->detectCalls(), 0);
        QVERIFY(!backend->calledOnGui.load());
    }

    void unbornHeadReportsErrorButIndexRemainsUsable()
    {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        auto backend = QSharedPointer<FakeBackend>::create();
        backend->setHead(false);
        backend->setChanges({change("??")});
        VcsView view(directory.path(), backend);
        QSignalSpy errors(&view, &VcsView::errorOccurred);
        QTRY_VERIFY(!errors.isEmpty());
        QVERIFY(errors.last().at(0).toString().contains("HEAD"));
        QVERIFY(backend->diffCalls().isEmpty());
        view.setMode(VcsView::Mode::Index);
        QTRY_VERIFY(!backend->diffCalls().isEmpty());
        QTRY_VERIFY(!view.isBusy());
        QCOMPARE(view.findChild<QTreeWidget *>("vcsChanges")->topLevelItemCount(), 1);
    }

    void detectionFailureIsVisible()
    {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        auto backend = QSharedPointer<FakeBackend>::create();
        backend->setDetectionError({ErrorCode::NotRepository, "路径不属于 Git 仓库", "fixture detail"});
        VcsView view(directory.path(), backend);
        QSignalSpy errors(&view, &VcsView::errorOccurred);
        QTRY_VERIFY(!errors.isEmpty());
        QVERIFY(errors.last().at(0).toString().contains("路径不属于 Git 仓库"));
        QVERIFY(!view.findChild<QPushButton *>("vcsCompare")->isEnabled());
        QVERIFY(backend->diffCalls().isEmpty());
    }

    // VCS-001 第 4 条在生产路径上的两半：切模式复用探测结论，显式刷新丢掉它。
    // 两半必须一起测：只测前半句的话，一个「永远不失效」的缓存同样能过，
    // 而它的后果是用户在刚 git init 的目录里点刷新也永远看不到仓库。
    void repositoryDetectionIsCachedAcrossModeSwitchesButNotAcrossExplicitRefresh()
    {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        auto backend = QSharedPointer<FakeBackend>::create();
        backend->setChanges({change("M")});
        VcsView view(directory.path(), backend);
        // 探测计数只说明工作线程已进入后端，首轮 diff 此时可能还没开始。
        // 先等 diff 记账与界面完成回调，再取基线；单独等 isBusy 也可能早于首次排队。
        QTRY_COMPARE(backend->detectCalls(), 1);
        QTRY_COMPARE(backend->diffCalls().size(), 1);
        QTRY_VERIFY(!view.isBusy());
        const int headDiffs = backend->diffCalls().size();

        view.setMode(VcsView::Mode::Index);
        QTRY_VERIFY(!view.isBusy());
        QCOMPARE(backend->diffCalls().size(), headDiffs + 1);
        view.setMode(VcsView::Mode::History);
        QTRY_VERIFY(!view.isBusy());
        QCOMPARE(backend->logCalls().size(), 1);
        view.setMode(VcsView::Mode::Head);
        QTRY_VERIFY(!view.isBusy());
        QCOMPARE(backend->diffCalls().size(), headDiffs + 2);
        // 同一个路径切了三次模式，探测仍然只有开头那一次。
        QCOMPARE(backend->detectCalls(), 1);

        // 显式刷新必须真的重新探测：这是用户唯一的「我不信上一次结论」的入口。
        view.refresh();
        QTRY_VERIFY(!view.isBusy());
        QCOMPARE(backend->detectCalls(), 2);
        QCOMPARE(backend->diffCalls().size(), headDiffs + 3);
        QVERIFY(!backend->calledOnGui.load());
    }

    void refreshCannotBePoisonedByACompletedOlderDetection_data()
    {
        QTest::addColumn<bool>("negative");
        QTest::newRow("previous-HEAD") << false;
        QTest::newRow("previous-not-repository") << true;
    }

    void refreshCannotBePoisonedByACompletedOlderDetection()
    {
        QFETCH(bool, negative);
        const QString git = QStandardPaths::findExecutable(QStringLiteral("git"));
        if (git.isEmpty()) QSKIP("Real Git fixture skipped: git executable unavailable");
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        ViewGitFixture fixture(git, directory.path());
        QString oldHead;
        if (!negative) {
            QVERIFY2(fixture.init(), qPrintable(fixture.error));
            oldHead = fixture.commit("old bytes\n", "old");
            QVERIFY2(!oldHead.isEmpty(), qPrintable(fixture.error));
        }
        auto backend = QSharedPointer<HeldDetectionBackend>::create(git);
        DetectionCleanup cleanup(backend);
        VcsView view(directory.path(), backend);
        view.resize(1100, 600);
        view.show();
        QSignalSpy errors(&view, &VcsView::errorOccurred);
        QTRY_VERIFY_WITH_TIMEOUT(backend->firstReady.load(), 10000);
        QVERIFY(view.isBusy());
        if (negative) QVERIFY2(fixture.init(), qPrintable(fixture.error));
        const QString newHead = fixture.commit("new bytes\n", "fresh");
        QVERIFY2(!newHead.isEmpty() && newHead != oldHead, qPrintable(fixture.error));

        auto *refresh = view.findChild<QPushButton *>(QStringLiteral("vcsRefresh"));
        auto *direction = view.findChild<QLabel *>(QStringLiteral("vcsDirection"));
        auto *changes = view.findChild<QTreeWidget *>(QStringLiteral("vcsChanges"));
        QVERIFY(refresh && direction && changes);
        QTest::mouseClick(refresh, Qt::LeftButton);
        QTRY_VERIFY_WITH_TIMEOUT(!view.isBusy(), 10000);
        QVERIFY2(direction->text().contains(newHead.left(12)), qPrintable(direction->text()));
        QCOMPARE(changes->topLevelItemCount(), 0);
        QCOMPARE(backend->probes.load(), 2);

        // The earlier query returns after the refreshed result has already
        // been accepted. Its queued UI callback and its cache write are
        // separate: neither is allowed to undo the fresh repository result.
        QVERIFY(!backend->firstReturned.load());
        backend->release.release();
        QVERIFY(QThreadPool::globalInstance()->waitForDone(10000));
        QCoreApplication::processEvents();
        QVERIFY(backend->firstReturned.load());
        QVERIFY(direction->text().contains(newHead.left(12)));
        QCOMPARE(changes->topLevelItemCount(), 0);
        QVERIFY(errors.isEmpty());

        view.setMode(VcsView::Index);
        QTRY_VERIFY_WITH_TIMEOUT(!view.isBusy(), 10000);
        QVERIFY(errors.isEmpty());
        QCOMPARE(changes->topLevelItemCount(), 0);
        view.setMode(VcsView::Head);
        QTRY_VERIFY_WITH_TIMEOUT(!view.isBusy(), 10000);
        QVERIFY(errors.isEmpty());
        QVERIFY2(direction->text().contains(newHead.left(12)), qPrintable(direction->text()));
        QCOMPARE(changes->topLevelItemCount(), 0);
        QCOMPARE(backend->probes.load(), 2); // Reuse the new cache, not another probe.
        QCOMPARE(readFile(directory.filePath("file.txt")), QByteArray("new bytes\n"));
        QByteArray porcelain;
        QVERIFY2(fixture.command({"status", "--porcelain"}, &porcelain), qPrintable(fixture.error));
        QVERIFY(porcelain.isEmpty());
        QByteArray head;
        QVERIFY2(fixture.command({"rev-parse", "HEAD"}, &head), qPrintable(fixture.error));
        QCOMPARE(QString::fromLatin1(head).trimmed(), newHead);
    }

    void pathScopeIncludesRenamesAndDeletedFiles()
    {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        QVERIFY(QDir(directory.path()).mkdir("sub"));
        auto backend = QSharedPointer<FakeBackend>::create();
        backend->setRoot(directory.path());
        backend->setChanges({change("M", "sub/file.txt"), change("D", "sub/deleted.txt"),
                             change("M", "sub/trailing space.txt "),
                             change("R100", "elsewhere/moved.txt", "sub/old.txt"),
                             change("M", "sub-other/outside.txt")});
        VcsView view(directory.filePath("sub"), backend);
        auto *changes = view.findChild<QTreeWidget *>("vcsChanges");
        QTRY_COMPARE(changes->topLevelItemCount(), 4);
        QTRY_VERIFY(!view.isBusy());
        QStringList paths;
        for (int i = 0; i < changes->topLevelItemCount(); ++i)
            paths.append(changes->topLevelItem(i)->text(2));
        QVERIFY(paths.contains("sub/file.txt"));
        QVERIFY(paths.contains("sub/deleted.txt"));
        QVERIFY(paths.contains("elsewhere/moved.txt"));
        QVERIFY(!paths.contains("sub-other/outside.txt"));
        view.setPath(directory.filePath("sub/deleted.txt"));
        QTRY_COMPARE(changes->topLevelItemCount(), 1);
        QTRY_VERIFY(!view.isBusy());
        QCOMPARE(changes->topLevelItem(0)->text(2), QString("sub/deleted.txt"));
        QCOMPARE(backend->detectCalls(), 2);
        QCOMPARE(backend->diffCalls().last().root, directory.path());
        view.setPath(directory.filePath("sub/trailing space.txt "));
        QTRY_VERIFY(backend->detectCalls() == 3);
        QTRY_VERIFY(!view.isBusy());
        QCOMPARE(changes->topLevelItemCount(), 1);
        QCOMPARE(changes->topLevelItem(0)->text(2), QString("sub/trailing space.txt "));
        QCOMPARE(view.path(), directory.filePath("sub/trailing space.txt "));
    }

    void revisionsPreserveRenameAndSnapshotLifetime()
    {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        auto backend = QSharedPointer<FakeBackend>::create();
        backend->setChanges({change("R100", "new name.txt", "old name.txt")});
        QScopedPointer<VcsView> view(new VcsView(directory.path(), backend));
        view->setMode(VcsView::Mode::Revisions);
        auto *left = view->findChild<QLineEdit *>("vcsLeftRevision");
        auto *right = view->findChild<QLineEdit *>("vcsRightRevision");
        auto *refresh = view->findChild<QPushButton *>("vcsRefresh");
        auto *compare = view->findChild<QPushButton *>("vcsCompare");
        auto *changes = view->findChild<QTreeWidget *>("vcsChanges");
        QVERIFY(left && right && refresh && compare && changes);
        QTRY_VERIFY(!backend->diffCalls().isEmpty());
        QTRY_VERIFY(!view->isBusy());
        left->setText("release/v1");
        right->setText("feature^2");
        const int before = backend->diffCalls().size();
        QTest::mouseClick(refresh, Qt::LeftButton);
        QTRY_VERIFY(backend->diffCalls().size() > before);
        QTRY_VERIFY(!view->isBusy());
        QCOMPARE(backend->diffCalls().last().left.revision, QString("resolved:release/v1"));
        QCOMPARE(backend->diffCalls().last().right.revision, QString("resolved:feature^2"));
        QCOMPARE(changes->topLevelItemCount(), 1);
        QCOMPARE(changes->topLevelItem(0)->text(1), QString("old name.txt"));
        QCOMPARE(changes->topLevelItem(0)->text(2), QString("new name.txt"));
        changes->setCurrentItem(changes->topLevelItem(0));
        QSignalSpy comparisons(view.data(), &VcsView::compareRequested);
        QTest::mouseClick(compare, Qt::LeftButton);
        QTRY_COMPARE(comparisons.size(), 1);
        Comparison snapshot = qvariant_cast<Comparison>(comparisons.takeFirst().at(0));
        const QString leftPath = snapshot.leftPath, rightPath = snapshot.rightPath;
        QVERIFY(snapshot.lifetime);
        QVERIFY(leftPath != rightPath);
        QCOMPARE(readFile(leftPath), FakeBackend::payload("old name.txt", Source::at("resolved:release/v1")));
        QCOMPARE(readFile(rightPath), FakeBackend::payload("new name.txt", Source::at("resolved:feature^2")));
        const auto calls = backend->contentCalls();
        QCOMPARE(calls.size(), 2);
        QCOMPARE(calls.at(0).path, QString("old name.txt"));
        QCOMPARE(calls.at(1).path, QString("new name.txt"));
        const QFile::Permissions writeBits = QFile::WriteOwner | QFile::WriteGroup | QFile::WriteOther;
        QVERIFY(!(QFileInfo(leftPath).permissions() & writeBits));
        QVERIFY(!(QFileInfo(rightPath).permissions() & writeBits));
        view.reset();
        QVERIFY(QFileInfo::exists(leftPath));
        QVERIFY(QFileInfo::exists(rightPath));
        snapshot = {};
        QTRY_VERIFY(!QFileInfo::exists(leftPath));
        QTRY_VERIFY(!QFileInfo::exists(rightPath));
        QVERIFY(!backend->calledOnGui.load());
    }

    void additionsAndDeletionsUseEmptySide_data()
    {
        QTest::addColumn<QString>("status");
        QTest::addColumn<bool>("emptyLeft");
        QTest::newRow("added") << QString("A") << true;
        QTest::newRow("untracked") << QString("??") << true;
        QTest::newRow("deleted") << QString("D") << false;
    }
    void additionsAndDeletionsUseEmptySide()
    {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        QFETCH(QString, status);
        QFETCH(bool, emptyLeft);
        auto backend = QSharedPointer<FakeBackend>::create();
        backend->setChanges({change(status)});
        if (status == QStringLiteral("D"))
            backend->setAbsentWorkingTreePath(QStringLiteral("file.txt"));
        VcsView view(directory.path(), backend);
        auto *changes = view.findChild<QTreeWidget *>("vcsChanges");
        QTRY_COMPARE(changes->topLevelItemCount(), 1);
        QTRY_VERIFY(!view.isBusy());
        changes->setCurrentItem(changes->topLevelItem(0));
        QSignalSpy comparisons(&view, &VcsView::compareRequested);
        QTest::mouseClick(view.findChild<QPushButton *>("vcsCompare"), Qt::LeftButton);
        QTRY_COMPARE(comparisons.size(), 1);
        const Comparison comparison = qvariant_cast<Comparison>(comparisons.first().at(0));
        QCOMPARE(readFile(emptyLeft ? comparison.leftPath : comparison.rightPath), QByteArray());
        QCOMPARE(readFile(emptyLeft ? comparison.rightPath : comparison.leftPath),
                 FakeBackend::payload("file.txt", emptyLeft ? Source::workingTree() : Source::at(QString(40, 'a'))));
        // Both sources are captured once; D now proves absence of the
        // real WorkingTree source, while A/? keep their synthetic left.
        const auto calls = backend->contentCalls();
        QCOMPARE(calls.size(), 2);
        QCOMPARE(calls.at(0).path, QStringLiteral("file.txt"));
        QCOMPARE(calls.at(1).path, QStringLiteral("file.txt"));
        QVERIFY(calls.at(0).source.kind == (emptyLeft ? SourceKind::Empty : SourceKind::Revision));
        QCOMPARE(calls.at(0).source.revision, emptyLeft ? QString() : QString(40, 'a'));
        QVERIFY(calls.at(1).source.kind == SourceKind::WorkingTree);
        QVERIFY(comparison.leftLabel.endsWith(QStringLiteral("file.txt")));
        QVERIFY(comparison.rightLabel.endsWith(QStringLiteral("file.txt")));
        QVERIFY(comparison.leftLabel.contains(emptyLeft ? QStringLiteral("新增文件") : QStringLiteral("HEAD")));
        QVERIFY(comparison.rightLabel.contains(emptyLeft ? QStringLiteral("工作副本") : QStringLiteral("已删除文件")));
    }

    void historyUsesFirstParentOrEmptyRoot_data()
    {
        QTest::addColumn<QStringList>("parents");
        QTest::newRow("merge-commit") << QStringList({"first-parent", "second-parent"});
        QTest::newRow("root-commit") << QStringList();
    }
    void historyUsesFirstParentOrEmptyRoot()
    {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        QFETCH(QStringList, parents);
        auto backend = QSharedPointer<FakeBackend>::create();
        backend->setChanges({change(parents.isEmpty() ? "A" : "M")});
        backend->setCommits({commit("selected-commit", parents)});
        VcsView view(directory.path(), backend);
        view.setMode(VcsView::Mode::History);
        QTRY_VERIFY(!backend->diffCalls().isEmpty());
        QTRY_VERIFY(!view.isBusy());
        const DiffCall diff = backend->diffCalls().last();
        QCOMPARE(int(diff.left.kind), int(parents.isEmpty() ? SourceKind::Empty : SourceKind::Revision));
        QCOMPARE(diff.left.revision, parents.value(0));
        QCOMPARE(diff.right.revision, QString("selected-commit"));
        QCOMPARE(int(diff.right.kind), int(SourceKind::Revision));
        auto *commits = view.findChild<QTreeWidget *>("vcsCommits");
        auto *details = view.findChild<QPlainTextEdit *>("vcsCommitDetails");
        QVERIFY(commits && details);
        QCOMPARE(commits->topLevelItemCount(), 1);
        QCOMPARE(commits->currentItem(), commits->topLevelItem(0));
        QVERIFY(details->isReadOnly());
        QVERIFY(details->toPlainText().contains("Full commit message."));
        QVERIFY(details->toPlainText().contains("fixture@example.invalid"));
        auto *changes = view.findChild<QTreeWidget *>("vcsChanges");
        changes->setCurrentItem(changes->topLevelItem(0));
        QSignalSpy comparisons(&view, &VcsView::compareRequested);
        QVERIFY(QMetaObject::invokeMethod(changes, "itemDoubleClicked", Qt::DirectConnection,
                                          Q_ARG(QTreeWidgetItem *, changes->topLevelItem(0)), Q_ARG(int, 0)));
        QTRY_COMPARE(comparisons.size(), 1);
        const Comparison comparison = qvariant_cast<Comparison>(comparisons.first().at(0));
        QCOMPARE(readFile(comparison.leftPath), FakeBackend::payload("file.txt", diff.left));
        QCOMPARE(readFile(comparison.rightPath), FakeBackend::payload("file.txt", diff.right));
        QVERIFY(!backend->calledOnGui.load());
    }

    void historyPagesWithoutChangingSelectedCommit()
    {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        auto backend = QSharedPointer<FakeBackend>::create();
        QVector<Commit> commits;
        for (int i = 0; i < 105; ++i)
            commits.append(commit(QString("commit-%1").arg(i), {QString("parent-%1").arg(i)}));
        backend->setCommits(commits);
        backend->setChanges({change("M")});
        VcsView view(directory.path(), backend);
        view.setMode(VcsView::Mode::History);
        view.resize(1250, 750);
        view.show();
        view.activateWindow();
        QVERIFY(QTest::qWaitForWindowActive(&view));
        auto *list = view.findChild<QTreeWidget *>("vcsCommits");
        auto *more = view.findChild<QPushButton *>("vcsLoadMore");
        QVERIFY(list && more);
        QTRY_COMPARE(list->topLevelItemCount(), 100);
        QTRY_VERIFY(!view.isBusy());
        QCOMPARE(backend->logCalls().size(), 1);
        QCOMPARE(backend->logCalls().first().skip, 0);
        QCOMPARE(backend->logCalls().first().limit, 100);
        QCOMPARE(backend->diffCalls().size(), 1);
        QTreeWidgetItem *selected = list->currentItem();
        QVERIFY(selected);
        QVERIFY(more->isEnabled());
        QVERIFY(more->isVisibleTo(&view));
        const QPoint clickPoint = more->rect().center();
        QVERIFY(more->rect().contains(clickPoint));
        QVERIFY(more->visibleRegion().contains(clickPoint));
        QVERIFY(view.childAt(more->mapTo(&view, clickPoint)) == more);
        QSignalSpy clicks(more, &QPushButton::clicked);
        QTest::mouseClick(more, Qt::LeftButton, Qt::NoModifier, clickPoint);
        QCOMPARE(clicks.size(), 1);
        QTRY_COMPARE(list->topLevelItemCount(), 105);
        QTRY_VERIFY(!view.isBusy());
        QCOMPARE(backend->logCalls().size(), 2);
        QCOMPARE(backend->logCalls().last().skip, 100);
        QCOMPARE(backend->logCalls().last().limit, 100);
        QVERIFY(list->currentItem() == selected);
        QCOMPARE(backend->diffCalls().size(), 1);
        QVERIFY(!more->isEnabled());
        const QString screenshot = qEnvironmentVariable("LQCOMPARE_VCS_SCREENSHOT_PATH");
        if (!screenshot.isEmpty()) {
            view.resize(1200, 760);
            view.show();
            QTest::qWait(50);
            QVERIFY(view.grab().save(screenshot));
        }
    }

    void historyCompactLayoutProvidesTwoCompleteRows_data()
    {
        QTest::addColumn<bool>("largerFont");
        QTest::addColumn<bool>("request640x480");
        QTest::newRow("advertised-minimum") << false << false;
        QTest::newRow("compact-640x480-request") << false << true;
        QTest::newRow("advertised-minimum-larger-font") << true << false;
    }

    void historyCompactLayoutProvidesTwoCompleteRows()
    {
        QFETCH(bool, largerFont);
        QFETCH(bool, request640x480);
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        auto backend = QSharedPointer<FakeBackend>::create();
        backend->setRoot(directory.path());
        QVector<Commit> entries;
        for (int i = 0; i < 105; ++i)
            entries.append(commit(QStringLiteral("%1").arg(i + 1, 40, 16, QLatin1Char('0')),
                                  {QString(40, 'f')}));
        backend->setCommits(entries);
        backend->setChanges({change("M")});
        VcsView view(directory.path(), backend);
        if (largerFont) {
            QFont font = view.font();
            if (font.pixelSize() > 0) font.setPixelSize(font.pixelSize() + 4);
            else font.setPointSizeF(qMax(14.0, font.pointSizeF() + 4.0));
            view.setFont(font);
        }
        view.setMode(VcsView::History);
        view.resize(1250, 750);
        view.show();
        view.activateWindow();
        QVERIFY(QTest::qWaitForWindowActive(&view));
        auto *list = view.findChild<QTreeWidget *>("vcsCommits");
        auto *more = view.findChild<QPushButton *>("vcsLoadMore");
        auto *apply = view.findChild<QPushButton *>("vcsApplyHistoryFilters");
        auto *path = view.findChild<QLineEdit *>("vcsPath");
        auto *left = view.findChild<QLineEdit *>("vcsLeftRevision");
        auto *right = view.findChild<QLineEdit *>("vcsRightRevision");
        auto *useLeft = view.findChild<QPushButton *>("vcsHistoryUseLeftRevision");
        auto *useRight = view.findChild<QPushButton *>("vcsHistoryUseRightRevision");
        auto *compare = view.findChild<QPushButton *>("vcsHistoryCompareRevisions");
        auto *summary = view.findChild<QLabel *>("vcsHistoryRevisionDraftSummary");
        QVERIFY(list && more && apply && path && left && right);
        const bool hasPicks = useLeft || useRight || compare || summary;
        if (hasPicks) QVERIFY(useLeft && useRight && compare && summary);
        QTRY_COMPARE(list->topLevelItemCount(), 100);
        QTRY_VERIFY(!view.isBusy());
        QCOMPARE(backend->logCalls().size(), 1);
        QCOMPARE(backend->diffCalls().size(), 1);
        auto *first = list->topLevelItem(0);
        auto *second = list->topLevelItem(1);
        QVERIFY(first && second && list->currentItem() == first && first->isSelected());

        const auto resizeToCompact = [&] {
            QApplication::processEvents();
            const QSize minimum = view.minimumSizeHint().expandedTo(view.minimumSize());
            const QSize requested = request640x480 ? QSize(640, 480) : minimum;
            view.resize(requested);
            QApplication::processEvents();
            qInfo() << "History compact requested/actual/minimum" << requested << view.size()
                    << view.minimumSizeHint() << view.minimumSize()
                    << "rows viewport" << list->viewport()->rect()
                    << "first/second" << list->visualItemRect(first) << list->visualItemRect(second);
            return minimum.isValid() && !minimum.isEmpty()
                && view.size() == requested.expandedTo(view.minimumSize())
                && view.isVisible() && view.isActiveWindow();
        };
        const auto fullyVisible = [&](QWidget *widget, bool actionable) {
            if (!widget || !widget->isVisibleTo(&view) || widget->rect().isEmpty()) return false;
            const QRect mapped(widget->mapTo(&view, QPoint()), widget->size());
            return view.rect().contains(mapped)
                && QRegion(widget->rect()).subtracted(widget->visibleRegion()).isEmpty()
                && (!actionable || (widget->isEnabled() && view.childAt(mapped.center()) == widget));
        };
        const auto summaryFits = [&] {
            return !hasPicks || (fullyVisible(summary, false)
                && summary->height() >= qMax(summary->minimumSizeHint().height(),
                                              summary->heightForWidth(summary->width()))
                && historyDraftSummaryShows(summary, left->text(), right->text()));
        };
        const auto fullRowHit = [&](QTreeWidgetItem *item) {
            const QRect full = list->visualItemRect(item);
            const QRect hit = full.intersected(list->viewport()->rect());
            if (hit.isEmpty() || hit.height() != full.height()
                || list->itemAt(hit.center()) != item
                || view.childAt(list->viewport()->mapTo(&view, hit.center())) != list->viewport()) return QRect();
            return hit;
        };
        const auto twoRowsFit = [&] { return !fullRowHit(first).isEmpty() && !fullRowHit(second).isEmpty(); };
        QVERIFY(resizeToCompact());
        QVERIFY2(twoRowsFit(), "At the compact/minimum window size, two whole History rows must be visible and directly hit-testable");
        QVERIFY(fullyVisible(more, true) && fullyVisible(apply, true));
        if (hasPicks) {
            QVERIFY(fullyVisible(useLeft, true) && fullyVisible(useRight, true)
                    && fullyVisible(compare, true) && summaryFits());
            QSignalSpy picked(useLeft, &QPushButton::clicked);
            QTest::mouseClick(useLeft, Qt::LeftButton, Qt::NoModifier, useLeft->rect().center());
            QCOMPARE(picked.size(), 1);
            QCOMPARE(left->text(), entries[0].id);
            QCOMPARE(backend->logCalls().size(), 1);
            QCOMPARE(backend->diffCalls().size(), 1);
            QVERIFY(resizeToCompact() && twoRowsFit() && summaryFits());
        }
        const QRect target = fullRowHit(second);
        QVERIFY(!target.isEmpty());
        QTest::mouseClick(list->viewport(), Qt::LeftButton, Qt::NoModifier, target.center());
        QTRY_VERIFY(!view.isBusy());
        QVERIFY(list->currentItem() == second);
        QVERIFY(second->isSelected());
        QCOMPARE(backend->diffCalls().size(), 2);
        QCOMPARE(backend->diffCalls().last().right.revision, entries[1].id);
        if (hasPicks) {
            QVERIFY(fullyVisible(useRight, true));
            QSignalSpy picked(useRight, &QPushButton::clicked);
            QTest::mouseClick(useRight, Qt::LeftButton, Qt::NoModifier, useRight->rect().center());
            QCOMPARE(picked.size(), 1);
            QCOMPARE(left->text(), entries[0].id);
            QCOMPARE(right->text(), entries[1].id);
            QCOMPARE(backend->logCalls().size(), 1);
            QCOMPARE(backend->diffCalls().size(), 2);
            QVERIFY(resizeToCompact() && twoRowsFit() && summaryFits());
        }
        QVERIFY(fullyVisible(more, true));
        QSignalSpy clicks(more, &QPushButton::clicked);
        QTest::mouseClick(more, Qt::LeftButton, Qt::NoModifier, more->rect().center());
        QCOMPARE(clicks.size(), 1);
        QTRY_COMPARE(list->topLevelItemCount(), 105);
        QTRY_VERIFY(!view.isBusy());
        QCOMPARE(backend->logCalls().size(), 2);
        QCOMPARE(backend->logCalls().last().skip, 100);
        QCOMPARE(backend->logCalls().last().limit, 100);
        QCOMPARE(backend->diffCalls().size(), 2);
        QVERIFY(list->currentItem() == second);
        QVERIFY(second->isSelected() && !more->isEnabled());
        if (hasPicks) {
            // An ordinary unapplied path adds a third, explanatory summary
            // line; it must fit at the freshly advertised minimum as well.
            QVERIFY(typeVcsDraftField(path, directory.filePath("unapplied draft")));
            QVERIFY(!useLeft->isEnabled() && !useRight->isEnabled() && !compare->isEnabled());
            QVERIFY(resizeToCompact() && twoRowsFit() && summaryFits());
            QVERIFY(summary->text().contains(QStringLiteral("请刷新日志")));
            QVERIFY(typeVcsDraftField(path, directory.path()));
            QVERIFY(resizeToCompact() && twoRowsFit() && summaryFits());
            QVERIFY(fullyVisible(compare, true));
            QCOMPARE(left->text(), entries[0].id);
            QCOMPARE(right->text(), entries[1].id);
            QCOMPARE(backend->logCalls().size(), 2);
            QCOMPARE(backend->diffCalls().size(), 2);
            QVERIFY(list->currentItem() == second);
        }
        QVERIFY(!backend->calledOnGui.load());
    }

    void historyMergeParentUsesActualScopedSnapshots_data()
    {
        QTest::addColumn<int>("mode");
        QTest::newRow("existing-first-parent-single-root-control") << 0;
        QTest::newRow("merge-directory-scope-second-parent-and-back") << 1;
        QTest::newRow("merge-exact-file-scope-second-parent-and-back") << 2;
    }

    void historyMergeParentUsesActualScopedSnapshots()
    {
        QFETCH(int, mode);
        const QString git = QStandardPaths::findExecutable(QStringLiteral("git"));
        QVERIFY2(!git.isEmpty(), "Real Git required for merge-parent fixture");
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        ViewGitFixture fixture(git, directory.path());
        QVERIFY2(fixture.init() && fixture.command({"symbolic-ref", "HEAD", "refs/heads/review-main"}),
                 qPrintable(fixture.error));
        QVERIFY(QDir(directory.path()).mkpath("scope") && QDir(directory.path()).mkpath("outside"));
        const QString shared = QStringLiteral("scope/shared.txt");
        const QString firstFile = QStringLiteral("scope/a.txt"), secondFile = QStringLiteral("scope/b.txt");
        const QString outsideFirst = QStringLiteral("outside/a.txt"), outsideSecond = QStringLiteral("outside/b.txt");
        QByteArray stable;
        for (int i = 0; i < 16; ++i) stable += "unchanged common line " + QByteArray::number(i) + "\n";
        const QByteArray baseShared = "left base\n" + stable + "right base\n";
        const QByteArray firstShared = "left first-parent change\n" + stable + "right base\n";
        const QByteArray secondShared = "left base\n" + stable + "right second-parent change\n";
        const QByteArray mergedShared = "left first-parent change\n" + stable + "right second-parent change\n";
        const auto write = [&](const QString &path, const QByteArray &bytes) {
            QFile file(directory.filePath(path));
            return file.open(QIODevice::WriteOnly | QIODevice::Truncate) && file.write(bytes) == bytes.size();
        };
        const auto headId = [&] {
            QByteArray bytes;
            return fixture.command({"rev-parse", "HEAD"}, &bytes) ? QString::fromLatin1(bytes).trimmed() : QString();
        };
        const auto commitAll = [&](const QString &message) {
            return fixture.command({"add", "-A"}) && fixture.command({"commit", "-q", "-m", message});
        };
        QVERIFY(write(shared, baseShared) && write(firstFile, "a base\n") && write(secondFile, "b base\n")
                && write(outsideFirst, "outside a base\n") && write(outsideSecond, "outside b base\n"));
        QVERIFY2(commitAll("Shared ancestor"), qPrintable(fixture.error));
        const QString base = headId();
        QVERIFY(!base.isEmpty());
        QVERIFY2(fixture.command({"branch", "review-side"}), qPrintable(fixture.error));
        QVERIFY(write(shared, firstShared) && write(firstFile, "a first-parent change\n")
                && write(outsideFirst, "outside first-parent change\n"));
        QVERIFY2(commitAll("First parent changes"), qPrintable(fixture.error));
        const QString first = headId();
        QVERIFY2(fixture.command({"checkout", "-q", "review-side"}), qPrintable(fixture.error));
        QVERIFY(write(shared, secondShared) && write(secondFile, "b second-parent change\n")
                && write(outsideSecond, "outside second-parent change\n"));
        QVERIFY2(commitAll("Second parent changes"), qPrintable(fixture.error));
        const QString second = headId();
        QVERIFY2(fixture.command({"checkout", "-q", "review-main"})
                 && fixture.command({"merge", "-q", "--no-ff", "-m", "Two-parent review merge", "review-side"}),
                 qPrintable(fixture.error));
        const QString merge = headId();
        QByteArray actualParents;
        QVERIFY(!first.isEmpty() && !second.isEmpty() && !merge.isEmpty() && first != second);
        QVERIFY2(fixture.command({"show", "-s", "--format=%P", merge}, &actualParents), qPrintable(fixture.error));
        const QStringList parents = QString::fromLatin1(actualParents).trimmed().split(QLatin1Char(' '), Qt::SkipEmptyParts);
        QVERIFY(parents == (QStringList{first, second}));
        QCOMPARE(readFile(directory.filePath(shared)), mergedShared);
        const auto gitBytes = [&](const QString &id, const QString &file) {
            QByteArray result;
            return fixture.command({"show", id + QLatin1Char(':') + file}, &result) ? result : QByteArray();
        };
        QCOMPARE(gitBytes(first, shared), firstShared);
        QCOMPARE(gitBytes(second, shared), secondShared);
        QCOMPARE(gitBytes(merge, shared), mergedShared);
        QCOMPARE(gitBytes(base, shared), baseShared);
        // Preserve independent staged and working-tree values. Neither is
        // one of the historical snapshots the user is reviewing.
        QVERIFY(write(shared, "independent staged values\n"));
        QVERIFY2(fixture.command({"add", "--", shared}), qPrintable(fixture.error));
        const QByteArray working("independent working values\n");
        QVERIFY(write(shared, working));
        QByteArray head, refs, index, porcelain, remotes;
        QVERIFY2(fixture.command({"rev-parse", "HEAD"}, &head)
                 && fixture.command({"show-ref"}, &refs)
                 && fixture.command({"ls-files", "--stage", "-z"}, &index)
                 && fixture.command({"status", "--porcelain=v1", "-z"}, &porcelain)
                 && fixture.command({"remote"}, &remotes), qPrintable(fixture.error));
        QVERIFY(remotes.trimmed().isEmpty());
        const QByteArray headBytes = readFile(directory.filePath(".git/HEAD"));
        const QByteArray indexBytes = readFile(directory.filePath(".git/index"));
        const QByteArray configBytes = readFile(directory.filePath(".git/config"));
        QVERIFY(!headBytes.isEmpty() && !indexBytes.isEmpty() && !configBytes.isEmpty());
        const auto unchanged = [&] {
            QByteArray after;
            return readFile(directory.filePath(shared)) == working
                && readFile(directory.filePath(firstFile)) == QByteArray("a first-parent change\n")
                && readFile(directory.filePath(secondFile)) == QByteArray("b second-parent change\n")
                && readFile(directory.filePath(outsideFirst)) == QByteArray("outside first-parent change\n")
                && readFile(directory.filePath(outsideSecond)) == QByteArray("outside second-parent change\n")
                && readFile(directory.filePath(".git/HEAD")) == headBytes
                && readFile(directory.filePath(".git/index")) == indexBytes
                && readFile(directory.filePath(".git/config")) == configBytes
                && fixture.command({"rev-parse", "HEAD"}, &after) && after == head
                && fixture.command({"show-ref"}, &after) && after == refs
                && fixture.command({"ls-files", "--stage", "-z"}, &after) && after == index
                && fixture.command({"status", "--porcelain=v1", "-z"}, &after) && after == porcelain;
        };

        const bool directoryScope = mode == 1;
        VcsView view(directory.filePath(directoryScope ? QStringLiteral("scope") : shared));
        view.setMode(VcsView::History);
        view.resize(1250, 750); view.show(); view.activateWindow();
        QVERIFY(QTest::qWaitForWindowActive(&view));
        auto *history = view.findChild<QTreeWidget *>("vcsCommits");
        auto *files = view.findChild<QTreeWidget *>("vcsChanges");
        auto *details = view.findChild<QPlainTextEdit *>("vcsCommitDetails");
        auto *direction = view.findChild<QLabel *>("vcsDirection");
        auto *status = view.findChild<QLabel *>("vcsStatus");
        auto *compare = view.findChild<QPushButton *>("vcsCompare");
        auto *leftDraft = view.findChild<QLineEdit *>("vcsLeftRevision");
        auto *rightDraft = view.findChild<QLineEdit *>("vcsRightRevision");
        QVERIFY(history && files && details && direction && status && compare && leftDraft && rightDraft);
        QTRY_COMPARE_WITH_TIMEOUT(history->topLevelItemCount(), 4, 10000);
        QTRY_VERIFY_WITH_TIMEOUT(!view.isBusy(), 10000);
        QVERIFY(chooseHistoryCommit(history, merge));
        QTRY_VERIFY_WITH_TIMEOUT(!view.isBusy(), 10000);
        const auto exactPaths = [&](QStringList expected) {
            QStringList actual;
            for (int i = 0; i < files->topLevelItemCount(); ++i)
                actual.append(files->topLevelItem(i)->text(2));
            actual.sort(); expected.sort();
            return actual == expected;
        };
        const auto chooseShared = [&] {
            for (int i = 0; i < files->topLevelItemCount(); ++i) {
                auto *item = files->topLevelItem(i);
                if (item->text(2) != shared || item->isHidden()) continue;
                files->scrollToItem(item, QAbstractItemView::EnsureVisible);
                const QRect hit = files->visualItemRect(item).intersected(files->viewport()->rect());
                if (hit.isEmpty() || files->itemAt(hit.center()) != item
                    || view.childAt(files->viewport()->mapTo(&view, hit.center())) != files->viewport()) return false;
                QTest::mouseClick(files->viewport(), Qt::LeftButton, Qt::NoModifier, hit.center());
                return files->currentItem() == item && item->isSelected() && compare->isEnabled();
            }
            return false;
        };
        const auto hitCompare = [&] {
            const QPoint center = compare->rect().center();
            if (!compare->isVisible() || !compare->isEnabled() || !compare->rect().contains(center)
                || view.childAt(compare->mapTo(&view, center)) != compare) return false;
            QTest::mouseClick(compare, Qt::LeftButton, Qt::NoModifier, center);
            return true;
        };
        QSignalSpy comparisons(&view, &VcsView::compareRequested);
        QSignalSpy errors(&view, &VcsView::errorOccurred);
        const auto actualPair = [&](int n, const QString &parent, const QString &chosenCommit,
                                    const QByteArray &oldBytes, const QByteArray &newBytes) {
            const auto snapshot = qvariant_cast<Comparison>(comparisons.at(n).at(0));
            return bool(snapshot.lifetime) && readFile(snapshot.leftPath) == oldBytes
                && readFile(snapshot.rightPath) == newBytes
                && (parent.isEmpty() || snapshot.leftLabel.contains(parent.left(12)))
                && snapshot.rightLabel.contains(chosenCommit.left(12));
        };
        const QString savedLeft = leftDraft->text(), savedRight = rightDraft->text();
        const auto *mergeRow = history->currentItem();
        QVERIFY(mergeRow && mergeRow->toolTip(0) == merge && mergeRow->isSelected());
        QVERIFY(exactPaths(directoryScope ? QStringList{shared, secondFile} : QStringList{shared}));
        QVERIFY(direction->text().contains(first.left(12)) && details->toPlainText().contains(merge));
        // Prove the already supported first-parent comparison before
        // requiring the new native selector on the old executable.
        QVERIFY(chooseShared() && hitCompare());
        QTRY_COMPARE_WITH_TIMEOUT(comparisons.size(), 1, 10000);
        QTRY_VERIFY_WITH_TIMEOUT(!view.isBusy(), 10000);
        QVERIFY(actualPair(0, first, merge, firstShared, mergedShared));
        QVERIFY(unchanged());

        auto *parent = view.findChild<QComboBox *>("vcsHistoryParent");
        if (mode == 0) {
            QVERIFY(chooseHistoryCommit(history, first));
            QTRY_VERIFY_WITH_TIMEOUT(!view.isBusy(), 10000);
            QVERIFY(!parent || !parent->isVisible());
            QVERIFY(direction->text().contains(base.left(12)) && chooseShared() && hitCompare());
            QTRY_COMPARE_WITH_TIMEOUT(comparisons.size(), 2, 10000);
            QTRY_VERIFY_WITH_TIMEOUT(!view.isBusy(), 10000);
            QVERIFY(actualPair(1, base, first, baseShared, firstShared));
            QVERIFY(chooseHistoryCommit(history, base));
            QTRY_VERIFY_WITH_TIMEOUT(!view.isBusy(), 10000);
            QVERIFY(!parent || !parent->isVisible());
            QVERIFY(chooseShared() && hitCompare());
            QTRY_COMPARE_WITH_TIMEOUT(comparisons.size(), 3, 10000);
            QTRY_VERIFY_WITH_TIMEOUT(!view.isBusy(), 10000);
            QVERIFY(actualPair(2, QString(), base, QByteArray(), baseShared));
        } else {
            QVERIFY2(parent && parent->isVisible() && parent->isEnabled(), "Missing actual History merge-parent selector");
            QCOMPARE(parent->count(), 2);
            QCOMPARE(parent->currentIndex(), 0);
            for (int i = 0; i < 2; ++i) {
                QCOMPARE(parent->itemData(i).toString(), parents.at(i));
                QVERIFY(parent->itemData(i, Qt::ToolTipRole).toString().contains(parents.at(i)));
                QVERIFY(parent->itemText(i).contains(QStringLiteral("父提交 %1").arg(i + 1))
                        && parent->itemText(i).contains(parents.at(i).left(12)));
            }
            const auto appliedParent = [&](int row) {
                const QString ordinal = QStringLiteral("父提交 %1").arg(row + 1);
                return parent->currentData().toString() == parents.at(row)
                    && direction->text().contains(ordinal) && direction->text().contains(parents.at(row).left(12))
                    && details->toPlainText().contains(ordinal) && details->toPlainText().contains(parents.at(row))
                    && status->text().contains(ordinal)
                    && history->currentItem() == mergeRow && mergeRow->isSelected();
            };
            // The previous snapshot may replace the status with its ready
            // message; subsequent parent-diff completion names the parent.
            const QPoint comboCenter = parent->rect().center();
            QVERIFY(view.childAt(parent->mapTo(&view, comboCenter)) == parent);
            QVERIFY(chooseVcsFilterComboItem(parent, 1));
            QTRY_VERIFY_WITH_TIMEOUT(!view.isBusy(), 10000);
            QVERIFY(appliedParent(1));
            QVERIFY(exactPaths(directoryScope ? QStringList{shared, firstFile} : QStringList{shared}));
            QCOMPARE(leftDraft->text(), savedLeft); QCOMPARE(rightDraft->text(), savedRight);
            QVERIFY(chooseShared() && hitCompare());
            QTRY_COMPARE_WITH_TIMEOUT(comparisons.size(), 2, 10000);
            QTRY_VERIFY_WITH_TIMEOUT(!view.isBusy(), 10000);
            QVERIFY(actualPair(1, second, merge, secondShared, mergedShared));
            QVERIFY(chooseVcsFilterComboItem(parent, 0));
            QTRY_VERIFY_WITH_TIMEOUT(!view.isBusy(), 10000);
            QVERIFY(appliedParent(0));
            QVERIFY(exactPaths(directoryScope ? QStringList{shared, secondFile} : QStringList{shared}));
            QVERIFY(chooseShared() && hitCompare());
            QTRY_COMPARE_WITH_TIMEOUT(comparisons.size(), 3, 10000);
            QTRY_VERIFY_WITH_TIMEOUT(!view.isBusy(), 10000);
            QVERIFY(actualPair(2, first, merge, firstShared, mergedShared));
        }
        QVERIFY(errors.isEmpty() && unchanged());
    }

    void historyMergeParentSelectionPreservesScopeDraftsAndGeneration_data()
    {
        QTest::addColumn<int>("mode");
        QTest::newRow("ordered-three-parents-pagination-filters-drafts-and-reset") << 0;
        QTest::newRow("merge-selector-at-advertised-minimum") << 1;
        QTest::newRow("merge-selector-at-large-font-advertised-minimum") << 2;
        QTest::newRow("blocked-parent-diff-superseded-by-other-commit") << 3;
        QTest::newRow("blocked-parent-diff-superseded-by-refresh") << 4;
        QTest::newRow("blocked-parent-diff-superseded-by-mode-change") << 5;
    }

    void historyMergeParentSelectionPreservesScopeDraftsAndGeneration()
    {
        QFETCH(int, mode);
        QTemporaryDir directory;
        QVERIFY(directory.isValid() && QDir(directory.path()).mkpath("scope") && QDir(directory.path()).mkpath("outside"));
        const QString requestedPath = directory.filePath("scope");
        const QString merge(40, 'a'), single(40, 'b');
        const QString prefix = QStringLiteral("123456789abc");
        const QStringList parents{prefix + QString(27, '0') + QLatin1Char('1'),
                                  prefix + QString(27, '0') + QLatin1Char('2'),
                                  prefix + QString(27, '0') + QLatin1Char('3')};
        auto mergeEntry = commit(merge, parents);
        mergeEntry.author = QStringLiteral("Merge reviewer");
        QVector<Commit> entries{mergeEntry, commit(single, {QString(40, 'c')})};
        for (int i = 2; i < 105; ++i)
            entries.append(commit(QStringLiteral("%1").arg(i + 1, 40, 16, QLatin1Char('0')),
                                  {QString(40, 'd')}));
        auto backend = QSharedPointer<FakeBackend>::create();
        backend->setRoot(directory.path());
        backend->setCommits(entries);
        backend->setChanges({change("M", "scope/keep-first.txt"), change("M", "scope/other-first.txt"),
                             change("M", "outside/unscoped.txt")});
        VcsView view(requestedPath, backend);
        if (mode == 2) {
            QFont font = view.font();
            if (font.pixelSize() > 0) font.setPixelSize(font.pixelSize() + 4);
            else font.setPointSizeF(qMax(14.0, font.pointSizeF() + 4.0));
            view.setFont(font);
        }
        view.setMode(VcsView::History);
        view.resize(1250, 750); view.show(); view.activateWindow();
        QVERIFY(QTest::qWaitForWindowActive(&view));
        auto *history = view.findChild<QTreeWidget *>("vcsCommits");
        auto *files = view.findChild<QTreeWidget *>("vcsChanges");
        auto *details = view.findChild<QPlainTextEdit *>("vcsCommitDetails");
        auto *direction = view.findChild<QLabel *>("vcsDirection");
        auto *status = view.findChild<QLabel *>("vcsStatus");
        auto *compare = view.findChild<QPushButton *>("vcsCompare");
        auto *loadMore = view.findChild<QPushButton *>("vcsLoadMore");
        auto *refresh = view.findChild<QPushButton *>("vcsRefresh");
        auto *modeCombo = view.findChild<QComboBox *>("vcsMode");
        auto *path = view.findChild<QLineEdit *>("vcsPath");
        auto *author = view.findChild<QLineEdit *>("vcsHistoryAuthorFilter");
        auto *apply = view.findChild<QPushButton *>("vcsApplyHistoryFilters");
        auto *fileFilter = view.findChild<QLineEdit *>("vcsChangePathFilter");
        auto *leftDraft = view.findChild<QLineEdit *>("vcsLeftRevision");
        auto *rightDraft = view.findChild<QLineEdit *>("vcsRightRevision");
        auto *useLeft = view.findChild<QPushButton *>("vcsHistoryUseLeftRevision");
        auto *summary = view.findChild<QLabel *>("vcsHistoryRevisionDraftSummary");
        QVERIFY(history && files && details && direction && status && compare && loadMore && refresh && modeCombo
                && path && author && apply && fileFilter && leftDraft && rightDraft && useLeft && summary);
        QTRY_COMPARE(history->topLevelItemCount(), 100);
        QTRY_VERIFY(!view.isBusy());
        auto *mergeRow = history->currentItem();
        QVERIFY(mergeRow && mergeRow->isSelected() && mergeRow->toolTip(0) == merge);
        QCOMPARE(backend->logCalls().size(), 1);
        QCOMPARE(backend->diffCalls().size(), 1);
        QCOMPARE(backend->diffCalls().last().left.revision, parents.first());
        QCOMPARE(backend->diffCalls().last().right.revision, merge);
        QCOMPARE(files->topLevelItemCount(), 2);
        QSignalSpy comparisons(&view, &VcsView::compareRequested);
        QSignalSpy errors(&view, &VcsView::errorOccurred);
        const auto actualHit = [&](QWidget *widget) {
            if (!widget || !widget->isVisibleTo(&view) || widget->rect().isEmpty()) return false;
            const QPoint center = widget->rect().center();
            return QRegion(widget->rect()).subtracted(widget->visibleRegion()).isEmpty()
                && view.childAt(widget->mapTo(&view, center)) == widget;
        };
        const auto click = [&](QPushButton *button) {
            if (!actualHit(button) || !button->isEnabled()) return false;
            QTest::mouseClick(button, Qt::LeftButton, Qt::NoModifier, button->rect().center());
            return true;
        };
        QVERIFY(click(useLeft));
        QCOMPARE(leftDraft->text(), merge);
        const QString savedRight = rightDraft->text();
        QCOMPARE(backend->logCalls().size(), 1);
        QCOMPARE(backend->diffCalls().size(), 1);

        auto *parent = view.findChild<QComboBox *>("vcsHistoryParent");
        QVERIFY2(parent && parent->isVisible() && parent->isEnabled(), "Missing actual History ordered merge-parent selector");
        QCOMPARE(parent->count(), 3);
        QCOMPARE(parent->currentIndex(), 0);
        for (int i = 0; i < parents.size(); ++i) {
            QCOMPARE(parent->itemData(i).toString(), parents.at(i));
            QVERIFY(parent->itemData(i, Qt::ToolTipRole).toString().contains(parents.at(i)));
            QVERIFY(parent->itemText(i).contains(QStringLiteral("父提交 %1").arg(i + 1))
                    && parent->itemText(i).contains(prefix));
        }
        const auto applied = [&](int row) {
            const QString ordinal = QStringLiteral("父提交 %1").arg(row + 1);
            const auto calls = backend->diffCalls();
            return parent->currentIndex() == row && parent->currentData().toString() == parents.at(row)
                && history->currentItem() == mergeRow && mergeRow->isSelected()
                && !calls.isEmpty() && calls.last().left.revision == parents.at(row)
                && calls.last().right.revision == merge
                && direction->text().contains(ordinal) && details->toPlainText().contains(ordinal)
                && details->toPlainText().contains(parents.at(row)) && status->text().contains(ordinal);
        };
        const auto compact = [&] {
            QApplication::processEvents();
            const QSize requested = view.minimumSizeHint().expandedTo(view.minimumSize());
            view.resize(requested);
            QApplication::processEvents();
            qInfo() << "Merge parent compact requested/actual/min" << requested << view.size()
                    << view.minimumSizeHint() << view.minimumSize()
                    << "history viewport" << history->viewport()->rect() << "parent geometry" << parent->geometry();
            if (!requested.isValid() || requested.isEmpty()
                || view.size() != requested.expandedTo(view.minimumSize())
                || !actualHit(parent) || !actualHit(summary)
                || summary->height() < qMax(summary->minimumSizeHint().height(), summary->heightForWidth(summary->width())))
                return false;
            for (int i = 0; i < 2; ++i) {
                auto *item = history->topLevelItem(i);
                const QRect full = history->visualItemRect(item);
                const QRect hit = full.intersected(history->viewport()->rect());
                if (hit.isEmpty() || full.height() != hit.height()
                    || history->itemAt(hit.center()) != item
                    || view.childAt(history->viewport()->mapTo(&view, hit.center())) != history->viewport()) return false;
            }
            return true;
        };
        QVERIFY(applied(0));
        if (mode == 1 || mode == 2) QVERIFY2(compact(), "Visible History merge selector and two full rows at actual advertised minimum");
        const int detections = backend->detectCalls();
        QVERIFY(actualHit(parent));

        if (mode >= 3) {
            struct Release {
                QSharedPointer<FakeBackend> backend;
                QThreadPool *pool = QThreadPool::globalInstance();
                const int oldThreads = pool->maxThreadCount();
                explicit Release(QSharedPointer<FakeBackend> value) : backend(std::move(value))
                { pool->setMaxThreadCount(qMax(2, oldThreads)); }
                ~Release() {
                    backend->releaseBlocked.store(true);
                    pool->waitForDone();
                    pool->setMaxThreadCount(oldThreads);
                }
            } release(backend);
            backend->setChanges({change("M", "scope/old-delayed-parent.txt")});
            backend->blockNextDiff.store(true);
            QVERIFY(chooseVcsFilterComboItem(parent, 2));
            QTRY_VERIFY(backend->blockedEntered.load());
            QVERIFY(view.isBusy() && !backend->blockedExited.load());
            QCOMPARE(backend->diffCalls().size(), 2);
            QCOMPARE(backend->diffCalls().last().left.revision, parents[2]);
            QCOMPARE(backend->diffCalls().last().right.revision, merge);
            QVERIFY(!parent->isEnabled() && !compare->isEnabled() && files->topLevelItemCount() == 0
                    && comparisons.isEmpty());
            backend->setChanges({change("M", "scope/latest-parent.txt")});
            if (mode == 3) QVERIFY(chooseHistoryCommit(history, single));
            else if (mode == 4) QVERIFY(click(refresh));
            else QVERIFY(chooseVcsFilterComboItem(modeCombo, int(VcsView::Head)));
            QTRY_VERIFY(!view.isBusy());
            QVERIFY(!backend->blockedExited.load());
            QCOMPARE(files->topLevelItemCount(), 1);
            QCOMPARE(files->topLevelItem(0)->text(2), QStringLiteral("scope/latest-parent.txt"));
            if (mode == 3) {
                QVERIFY(history->currentItem() && history->currentItem()->toolTip(0) == single);
                QVERIFY(!parent->isVisible());
                QCOMPARE(backend->diffCalls().last().right.revision, single);
            } else if (mode == 4) {
                QVERIFY(history->currentItem() && history->currentItem()->toolTip(0) == merge);
                QVERIFY(parent->isVisible() && parent->currentIndex() == 0);
                QCOMPARE(backend->diffCalls().last().left.revision, parents[0]);
            } else {
                QCOMPARE(view.mode(), VcsView::Head);
                QVERIFY(!parent->isVisible());
            }
            const QString latestDirection = direction->text(), latestDetails = details->toPlainText();
            backend->releaseBlocked.store(true);
            QTRY_VERIFY(backend->blockedExited.load());
            QThreadPool::globalInstance()->waitForDone();
            QApplication::processEvents();
            QVERIFY(backend->cancellationObserved.load() && !view.isBusy());
            QCOMPARE(files->topLevelItemCount(), 1);
            QCOMPARE(files->topLevelItem(0)->text(2), QStringLiteral("scope/latest-parent.txt"));
            QCOMPARE(direction->text(), latestDirection);
            QCOMPARE(details->toPlainText(), latestDetails);
            QCOMPARE(leftDraft->text(), merge);
            QCOMPARE(rightDraft->text(), savedRight);
            QVERIFY(comparisons.isEmpty() && errors.isEmpty() && !backend->calledOnGui.load());
            return;
        }

        if (mode == 0) {
            // Existing display-only file filter is retained, independently
            // of the applied history query or arbitrary revision drafts.
            QVERIFY(typeVcsDraftField(fileFilter, QStringLiteral("keep")));
            QCOMPARE(backend->diffCalls().size(), 1);
        }
        backend->setChanges({change("M", "scope/keep-third.txt"), change("M", "scope/other-third.txt"),
                             change("M", "outside/unscoped-third.txt")});
        QVERIFY(chooseVcsFilterComboItem(parent, 2));
        QTRY_VERIFY(!view.isBusy());
        QVERIFY(applied(2));
        QCOMPARE(backend->diffCalls().size(), 2);
        QCOMPARE(backend->logCalls().size(), 1);
        QCOMPARE(backend->detectCalls(), detections);
        QCOMPARE(leftDraft->text(), merge); QCOMPARE(rightDraft->text(), savedRight);
        QCOMPARE(files->topLevelItemCount(), 2);
        if (mode == 1 || mode == 2) {
            QVERIFY2(compact(), "Complete selector, summary and two History rows after switching parent");
            QVERIFY(chooseVcsFilterComboItem(parent, 0));
            QTRY_VERIFY(!view.isBusy());
            QVERIFY(applied(0) && compact());
        } else {
            QCOMPARE(fileFilter->text(), QStringLiteral("keep"));
            QVERIFY(files->currentItem() && files->currentItem()->text(2) == QStringLiteral("scope/keep-third.txt"));
            int visible = 0;
            for (int i = 0; i < files->topLevelItemCount(); ++i)
                if (!files->topLevelItem(i)->isHidden()) ++visible;
            QCOMPARE(visible, 1);
            QVERIFY(click(compare));
            QTRY_COMPARE(comparisons.size(), 1);
            QTRY_VERIFY(!view.isBusy());
            const auto snapshot = qvariant_cast<Comparison>(comparisons.first().at(0));
            QVERIFY(snapshot.lifetime);
            QCOMPARE(readFile(snapshot.leftPath), FakeBackend::payload("scope/keep-third.txt", Source::at(parents[2])));
            QCOMPARE(readFile(snapshot.rightPath), FakeBackend::payload("scope/keep-third.txt", Source::at(merge)));
            const int queries = backend->logCalls().size(), diffCalls = backend->diffCalls().size();
            const QString savedDirection = direction->text(), savedDetails = details->toPlainText();
            auto *savedFile = files->currentItem();
            // Ordinary unapplied path edit must not silently retarget a
            // selected merge's parent or launch another comparison.
            QVERIFY(typeVcsDraftField(path, directory.filePath("outside")));
            QVERIFY(!parent->isEnabled() && parent->currentData().toString() == parents[2]);
            QVERIFY(history->currentItem() == mergeRow && files->currentItem() == savedFile);
            QCOMPARE(direction->text(), savedDirection); QCOMPARE(details->toPlainText(), savedDetails);
            QCOMPARE(backend->logCalls().size(), queries); QCOMPARE(backend->diffCalls().size(), diffCalls);
            QVERIFY(typeVcsDraftField(path, requestedPath));
            QVERIFY(parent->isEnabled() && parent->currentData().toString() == parents[2]);
            QVERIFY(click(loadMore));
            QTRY_COMPARE(history->topLevelItemCount(), 105);
            QTRY_VERIFY(!view.isBusy());
            QCOMPARE(backend->logCalls().size(), queries + 1);
            QCOMPARE(backend->logCalls().last().skip, 100);
            QCOMPARE(backend->logCalls().last().limit, 100);
            QCOMPARE(backend->diffCalls().size(), diffCalls);
            QVERIFY(parent->isEnabled() && parent->currentData().toString() == parents[2]
                    && history->currentItem() == mergeRow && files->currentItem() == savedFile);
            QCOMPARE(direction->text(), savedDirection); QCOMPARE(details->toPlainText(), savedDetails);
            QCOMPARE(leftDraft->text(), merge); QCOMPARE(rightDraft->text(), savedRight);
            QVERIFY(chooseHistoryCommit(history, single));
            QTRY_VERIFY(!view.isBusy());
            QVERIFY(!parent->isVisible());
            QVERIFY(chooseHistoryCommit(history, merge));
            QTRY_VERIFY(!view.isBusy());
            QVERIFY(parent->isVisible() && applied(0));
            // A different submitted history query may clear all results;
            // restoring it loads a fresh first-parent context.
            QVERIFY(typeVcsDraftField(author, QStringLiteral("no-fixture-author")) && click(apply));
            QTRY_VERIFY(!view.isBusy());
            QCOMPARE(history->topLevelItemCount(), 0);
            QVERIFY(!parent->isVisible() && !compare->isEnabled());
            QVERIFY(typeVcsDraftField(author, QString()) && click(apply));
            QTRY_COMPARE(history->topLevelItemCount(), 100);
            QTRY_VERIFY(!view.isBusy());
            mergeRow = history->currentItem();
            QVERIFY(mergeRow && parent->isVisible() && applied(0));
            QCOMPARE(comparisons.size(), 1);
        }
        QCOMPARE(leftDraft->text(), merge);
        QCOMPARE(rightDraft->text(), savedRight);
        QVERIFY(errors.isEmpty() && !backend->calledOnGui.load() && backend->referenceRoots().isEmpty());
    }

    void revisionReferenceBrowserUsesExactStoredNames_data()
    {
        QTest::addColumn<int>("mode");
        QTest::newRow("existing-manual-direct-revisions-control") << 0;
        QTest::newRow("same-short-name-branch-tag-left-right") << 1;
        QTest::newRow("annotated-tag-and-local-remote-tracking-ref") << 2;
        QTest::newRow("filter-hidden-selection-cancel-no-draft-change") << 3;
        QTest::newRow("browse-repairs-invalid-typed-revision") << 4;
    }

    void revisionReferenceBrowserUsesExactStoredNames()
    {
        QFETCH(int, mode);
        const QString git = QStandardPaths::findExecutable(QStringLiteral("git"));
        QVERIFY2(!git.isEmpty(), "Real Git required for reference browser fixture");
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        ViewGitFixture fixture(git, directory.path());
        QVERIFY2(fixture.init(), qPrintable(fixture.error));
        QVERIFY(QDir(directory.path()).mkdir("scope"));
        const QString file = QStringLiteral("scope/report.txt");
        const QString outside = QStringLiteral("outside.txt");
        const QByteArray oldBytes("older revision payload\n");
        const QByteArray newBytes("newer revision payload\n");
        const auto write = [&](const QString &path, const QByteArray &bytes) {
            QFile output(directory.filePath(path));
            return output.open(QIODevice::WriteOnly | QIODevice::Truncate) && output.write(bytes) == bytes.size();
        };
        const auto commit = [&](const QByteArray &bytes, const QByteArray &outsideBytes,
                                const QString &message) -> QByteArray {
            if (!write(file, bytes) || !write(outside, outsideBytes)
                || !fixture.command({"add", "--", file, outside})
                || !fixture.command({"commit", "-q", "-m", message})) return {};
            QByteArray hash;
            if (!fixture.command({"rev-parse", "HEAD"}, &hash)) return {};
            return hash.trimmed();
        };
        const QByteArray a = commit(oldBytes, "old outside\n", "Older revision");
        QVERIFY2(!a.isEmpty(), qPrintable(fixture.error));
        const QByteArray b = commit(newBytes, "new outside\n", "Newer revision");
        QVERIFY2(!b.isEmpty() && b != a, qPrintable(fixture.error));
        const QString branch = QStringLiteral("refs/heads/release");
        const QString tag = QStringLiteral("refs/tags/release");
        const QString annotation = QStringLiteral("refs/tags/annotated-release");
        const QString remote = QStringLiteral("refs/remotes/origin/review");
        QVERIFY2(fixture.command({"update-ref", branch, QString::fromLatin1(a)}), qPrintable(fixture.error));
        QVERIFY2(fixture.command({"tag", "release", QString::fromLatin1(b)}), qPrintable(fixture.error));
        QVERIFY2(fixture.command({"tag", "-a", "annotated-release", "-m", "Annotation", QString::fromLatin1(a)}),
                 qPrintable(fixture.error));
        // A local remote-tracking ref fixture, not a fetch or remote request.
        QVERIFY2(fixture.command({"update-ref", remote, QString::fromLatin1(b)}), qPrintable(fixture.error));
        QByteArray annotatedObject, annotatedCommit, exact;
        QVERIFY2(fixture.command({"rev-parse", annotation}, &annotatedObject), qPrintable(fixture.error));
        QVERIFY2(fixture.command({"rev-parse", annotation + "^{commit}"}, &annotatedCommit), qPrintable(fixture.error));
        QVERIFY(!annotatedObject.trimmed().isEmpty() && annotatedObject.trimmed() != a);
        QCOMPARE(annotatedCommit.trimmed(), a);
        QVERIFY2(fixture.command({"rev-parse", branch}, &exact), qPrintable(fixture.error));
        QCOMPARE(exact.trimmed(), a);
        QVERIFY2(fixture.command({"rev-parse", tag}, &exact), qPrintable(fixture.error));
        QCOMPARE(exact.trimmed(), b);
        QVERIFY2(fixture.command({"rev-parse", remote}, &exact), qPrintable(fixture.error));
        QCOMPARE(exact.trimmed(), b);
        // Make overwriting or reading working data visibly wrong.
        const QByteArray working("working bytes, not either selected revision\n");
        QVERIFY(write(file, working));
        QByteArray head, refs, index, porcelain;
        QVERIFY2(fixture.command({"rev-parse", "HEAD"}, &head), qPrintable(fixture.error));
        QVERIFY2(fixture.command({"show-ref"}, &refs), qPrintable(fixture.error));
        QVERIFY2(fixture.command({"ls-files", "--stage", "-z"}, &index), qPrintable(fixture.error));
        QVERIFY2(fixture.command({"status", "--porcelain=v1", "-z"}, &porcelain), qPrintable(fixture.error));
        const QByteArray indexBytes = readFile(directory.filePath(".git/index"));
        const QByteArray configBytes = readFile(directory.filePath(".git/config"));
        QVERIFY(!indexBytes.isEmpty() && !configBytes.isEmpty());

        VcsView view(directory.filePath("scope"));
        view.setMode(VcsView::Revisions);
        view.resize(1200, 680);
        view.show();
        view.activateWindow();
        QVERIFY(QTest::qWaitForWindowActive(&view));
        auto *left = view.findChild<QLineEdit *>("vcsLeftRevision");
        auto *right = view.findChild<QLineEdit *>("vcsRightRevision");
        auto *refresh = view.findChild<QPushButton *>("vcsRefresh");
        auto *compare = view.findChild<QPushButton *>("vcsCompare");
        auto *files = view.findChild<QTreeWidget *>("vcsChanges");
        auto *direction = view.findChild<QLabel *>("vcsDirection");
        QVERIFY(left && right && refresh && compare && files && direction);
        QVERIFY(left->isVisible() && right->isVisible());
        QTRY_VERIFY_WITH_TIMEOUT(!view.isBusy(), 10000);
        QCOMPARE(files->topLevelItemCount(), 1); // path scope excludes outside.txt
        QCOMPARE(files->topLevelItem(0)->text(2), file);
        QVERIFY(direction->text().contains(QString::fromLatin1(a.left(12))));
        QVERIFY(direction->text().contains(QString::fromLatin1(b.left(12))));
        const auto type = [](QLineEdit *edit, const QString &text) {
            QTest::mouseClick(edit, Qt::LeftButton);
            if (!edit->hasFocus()) return false;
            QTest::keySequence(edit, QKeySequence::SelectAll);
            if (text.isEmpty()) QTest::keyClick(edit, Qt::Key_Backspace);
            else QTest::keyClicks(edit, text);
            return edit->text() == text;
        };
        QSignalSpy comparisons(&view, &VcsView::compareRequested);
        QSignalSpy errors(&view, &VcsView::errorOccurred);
        if (mode == 4) {
            QVERIFY(type(left, QStringLiteral("refs/heads/definitely-absent")));
            QTest::mouseClick(refresh, Qt::LeftButton);
            QTRY_VERIFY_WITH_TIMEOUT(!view.isBusy(), 10000);
            QCOMPARE(errors.count(), 1);
            QCOMPARE(files->topLevelItemCount(), 0);
            QVERIFY(!compare->isEnabled());
        }
        const QString originalLeft = left->text(), originalRight = right->text();
        const QString originalDirection = direction->text();
        auto *originalRow = files->currentItem();
        const int originalFileCount = files->topLevelItemCount();

        QString selectedLeft = branch, selectedRight = tag;
        if (mode == 0) {
            // Existing native direct revision entry is the positive control.
            QVERIFY(type(left, branch) && type(right, tag));
        } else {
            auto *browseLeft = view.findChild<QPushButton *>("vcsBrowseLeftReference");
            auto *browseRight = view.findChild<QPushButton *>("vcsBrowseRightReference");
            QVERIFY2(browseLeft && browseRight && browseLeft->isVisible() && browseRight->isVisible(),
                     "Missing actual left/right stored reference browsers");
            QVERIFY(browseLeft->isEnabled() && browseRight->isEnabled());

            const auto open = [&](QPushButton *button) -> QDialog * {
                view.activateWindow();
                if (!QTest::qWaitForWindowActive(&view) || !button->isEnabled()) return nullptr;
                QTest::mouseClick(button, Qt::LeftButton);
                QElapsedTimer elapsed;
                elapsed.start();
                do {
                    if (auto *dialog = visibleReferencePicker(&view)) {
                        return QTest::qWaitForWindowActive(dialog) ? dialog : nullptr;
                    }
                    QTest::qWait(10);
                } while (elapsed.elapsed() < 10000);
                return nullptr;
            };
            const auto dismiss = [&](QDialog *dialog, QDialogButtonBox::StandardButton button) {
                auto *box = dialog->findChild<QDialogButtonBox *>();
                auto *action = box ? box->button(button) : nullptr;
                if (!action || !action->isEnabled()) return false;
                QPointer<QDialog> guard(dialog);
                QTest::mouseClick(action, Qt::LeftButton);
                return !guard || !guard->isVisible();
            };
            const auto filterBy = [&](QDialog *dialog, const QString &query) {
                auto *field = dialog->findChild<QLineEdit *>("vcsReferenceFilter");
                if (!field || !field->isVisible()) return false;
                QTest::mouseClick(field, Qt::LeftButton);
                QApplication::processEvents();
                if (dialog->focusWidget() != field) return false;
                if (QApplication::activeWindow() != dialog) {
                    dialog->activateWindow();
                    if (!QTest::qWaitForWindowActive(dialog)) return false;
                }
                if (!field->hasFocus()) return false;
                QTest::keySequence(field, QKeySequence::SelectAll);
                if (query.isEmpty()) QTest::keyClick(field, Qt::Key_Backspace);
                else QTest::keyClicks(field, query);
                return field->text() == query;
            };
            const auto verifyRef = [&](QTreeWidget *tree, const QString &name,
                                       const QByteArray &object, const QString &kind) {
                auto *item = findStoredReference(tree, name);
                const QString id = QString::fromLatin1(object.trimmed());
                return item && item->text(0).contains(kind) && item->text(1) == name
                    && (item->text(2) == id || item->toolTip(2) == id);
            };

            auto *picker = open(browseLeft);
            QVERIFY2(picker, "Left reference browser failed to open after actual request");
            auto *tree = picker->findChild<QTreeWidget *>("vcsReferenceList");
            auto *box = picker->findChild<QDialogButtonBox *>();
            QVERIFY(tree && tree->isVisible() && box);
            QVERIFY(tree->headerItem()->text(2).contains(QStringLiteral("对象")));
            QVERIFY(verifyRef(tree, branch, a, QStringLiteral("分支")));
            QVERIFY(verifyRef(tree, tag, b, QStringLiteral("标签")));
            QVERIFY(verifyRef(tree, annotation, annotatedObject, QStringLiteral("标签")));
            QVERIFY(verifyRef(tree, remote, b, QStringLiteral("远程")));
            QVERIFY(filterBy(picker, QStringLiteral("ReLeAsE")));
            QCOMPARE(visibleStoredReferences(tree), 3);
            QVERIFY(!findStoredReference(tree, remote) || findStoredReference(tree, remote)->isHidden());

            if (mode == 3) {
                QVERIFY(chooseStoredReference(tree, branch));
                QVERIFY(box->button(QDialogButtonBox::Ok)->isEnabled());
                QVERIFY(filterBy(picker, tag));
                QCOMPARE(visibleStoredReferences(tree), 1);
                QVERIFY(tree->selectedItems().isEmpty() && !box->button(QDialogButtonBox::Ok)->isEnabled());
                QVERIFY(filterBy(picker, QStringLiteral("no-such-reference")));
                QCOMPARE(visibleStoredReferences(tree), 0);
                QVERIFY(!box->button(QDialogButtonBox::Ok)->isEnabled());
                QVERIFY(dismiss(picker, QDialogButtonBox::Cancel));
                QCOMPARE(left->text(), originalLeft);
                QCOMPARE(right->text(), originalRight);
                QCOMPARE(direction->text(), originalDirection);
                QCOMPARE(files->topLevelItemCount(), originalFileCount);
                QVERIFY(files->currentItem() == originalRow);
                QCOMPARE(comparisons.count(), 0);
            } else {
                if (mode == 2) {
                    selectedLeft = annotation;
                    selectedRight = remote;
                } else if (mode == 4) {
                    selectedRight = originalRight; // repair only the bad left side
                }
                QVERIFY(chooseStoredReference(tree, selectedLeft));
                QVERIFY(dismiss(picker, QDialogButtonBox::Ok));
                QCOMPARE(left->text(), selectedLeft);
                QCOMPARE(right->text(), originalRight);
                QCOMPARE(direction->text(), originalDirection);
                QCOMPARE(files->topLevelItemCount(), originalFileCount);
                QVERIFY(files->currentItem() == originalRow);
                QCOMPARE(comparisons.count(), 0);
                if (mode != 4) {
                    picker = open(browseRight);
                    QVERIFY2(picker, "Right reference browser failed to open after actual request");
                    tree = picker->findChild<QTreeWidget *>("vcsReferenceList");
                    QVERIFY(tree);
                    QVERIFY(filterBy(picker, selectedRight));
                    QCOMPARE(visibleStoredReferences(tree), 1);
                    QVERIFY(chooseStoredReference(tree, selectedRight));
                    QVERIFY(dismiss(picker, QDialogButtonBox::Ok));
                    QCOMPARE(left->text(), selectedLeft);
                    QCOMPARE(right->text(), selectedRight);
                    QCOMPARE(direction->text(), originalDirection);
                    QCOMPARE(files->topLevelItemCount(), originalFileCount);
                    QVERIFY(files->currentItem() == originalRow);
                    QCOMPARE(comparisons.count(), 0);
                }
            }
        }
        if (mode != 3) {
            // Browsing is a draft action. Only the existing explicit Refresh
            // applies both revisions and resolves annotated tags to commits.
            QVERIFY(!view.isBusy());
            view.activateWindow();
            QVERIFY(QTest::qWaitForWindowActive(&view));
            QTest::mouseClick(refresh, Qt::LeftButton);
            QTRY_VERIFY_WITH_TIMEOUT(!view.isBusy(), 10000);
            QCOMPARE(files->topLevelItemCount(), 1);
            QCOMPARE(files->topLevelItem(0)->text(2), file);
            QVERIFY(direction->text().contains(selectedLeft) && direction->text().contains(selectedRight));
            QVERIFY(direction->text().contains(QString::fromLatin1(a.left(12))));
            QVERIFY(direction->text().contains(QString::fromLatin1(b.left(12))));
            if (mode == 2)
                QVERIFY(!direction->text().contains(QString::fromLatin1(annotatedObject.trimmed().left(12))));
            QVERIFY(compare->isEnabled());
            QTest::mouseClick(compare, Qt::LeftButton);
            QTRY_COMPARE_WITH_TIMEOUT(comparisons.count(), 1, 10000);
            QTRY_VERIFY_WITH_TIMEOUT(!view.isBusy(), 10000);
            const auto snapshot = qvariant_cast<Comparison>(comparisons.first().at(0));
            QVERIFY(snapshot.lifetime);
            QCOMPARE(readFile(snapshot.leftPath), oldBytes);
            QCOMPARE(readFile(snapshot.rightPath), newBytes);
            QVERIFY(snapshot.leftLabel.contains(QString::fromLatin1(a.left(12))));
            QVERIFY(snapshot.rightLabel.contains(QString::fromLatin1(b.left(12))));
            QVERIFY(snapshot.leftLabel.endsWith(file) && snapshot.rightLabel.endsWith(file));
        }
        QCOMPARE(errors.count(), mode == 4 ? 1 : 0);
        QCOMPARE(readFile(directory.filePath(".git/index")), indexBytes);
        QCOMPARE(readFile(directory.filePath(".git/config")), configBytes);
        QCOMPARE(readFile(directory.filePath(file)), working);
        QCOMPARE(readFile(directory.filePath(outside)), QByteArray("new outside\n"));
        QByteArray after;
        QVERIFY2(fixture.command({"rev-parse", "HEAD"}, &after), qPrintable(fixture.error));
        QCOMPARE(after, head);
        QVERIFY2(fixture.command({"show-ref"}, &after), qPrintable(fixture.error));
        QCOMPARE(after, refs);
        QVERIFY2(fixture.command({"ls-files", "--stage", "-z"}, &after), qPrintable(fixture.error));
        QCOMPARE(after, index);
        QVERIFY2(fixture.command({"status", "--porcelain=v1", "-z"}, &after), qPrintable(fixture.error));
        QCOMPARE(after, porcelain);
    }

    void revisionReferenceBrowserRejectsNonCommitTargets_data()
    {
        QTest::addColumn<int>("mode");
        QTest::newRow("lightweight-blob-after-valid-selection-no-fallback") << 0;
        QTest::newRow("lightweight-tree-filter-and-double-click-blocked") << 1;
        QTest::newRow("nested-annotated-blob-filter-and-double-click-blocked") << 2;
        QTest::newRow("annotated-blob-inspectable-no-accept") << 3;
        QTest::newRow("nested-annotated-commit-and-local-remote-control") << 4;
        QTest::newRow("annotated-commit-and-lightweight-commit-control") << 5;
        QTest::newRow("manual-noncommit-entry-explicit-error-and-repair-control") << 6;
    }

    void revisionReferenceBrowserRejectsNonCommitTargets()
    {
        QFETCH(int, mode);
        const QString git = QStandardPaths::findExecutable(QStringLiteral("git"));
        if (git.isEmpty()) QSKIP("Real Git fixture skipped: git executable unavailable");
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        ViewGitFixture fixture(git, directory.path());
        QVERIFY2(fixture.init(), qPrintable(fixture.error));
        const QByteArray oldBytes("first commit bytes\n"), newBytes("second commit bytes\n");
        const QString a = fixture.commit(oldBytes, QStringLiteral("Initial revision"));
        QVERIFY2(!a.isEmpty(), qPrintable(fixture.error));
        const QString b = fixture.commit(newBytes, QStringLiteral("Second revision"));
        QVERIFY2(!b.isEmpty() && b != a, qPrintable(fixture.error));

        const QString branch = QStringLiteral("refs/heads/release");
        const QString tag = QStringLiteral("refs/tags/release");
        const QString remote = QStringLiteral("refs/remotes/origin/review");
        const QString regular = QStringLiteral("refs/tags/annotated-commit-inner");
        const QString nested = QStringLiteral("refs/tags/annotated-commit-outer");
        const QString blob = QStringLiteral("refs/tags/noncommit-raw-blob");
        const QString treeRef = QStringLiteral("refs/tags/noncommit-raw-tree");
        const QString annotatedBlob = QStringLiteral("refs/tags/noncommit-annotated-blob");
        const QString nestedBlob = QStringLiteral("refs/tags/noncommit-nested-blob");
        QByteArray blobId, treeId;
        QVERIFY2(fixture.command({"rev-parse", a + ":file.txt"}, &blobId), qPrintable(fixture.error));
        QVERIFY2(fixture.command({"rev-parse", a + "^{tree}"}, &treeId), qPrintable(fixture.error));
        blobId = blobId.trimmed();
        treeId = treeId.trimmed();
        QVERIFY(!blobId.isEmpty() && !treeId.isEmpty() && blobId != treeId);
        QByteArray objectType;
        QVERIFY2(fixture.command({"cat-file", "-t", QString::fromLatin1(blobId)}, &objectType), qPrintable(fixture.error));
        QCOMPARE(objectType.trimmed(), QByteArray("blob"));
        QVERIFY2(fixture.command({"cat-file", "-t", QString::fromLatin1(treeId)}, &objectType), qPrintable(fixture.error));
        QCOMPARE(objectType.trimmed(), QByteArray("tree"));

        QVERIFY2(fixture.command({"update-ref", branch, a}), qPrintable(fixture.error));
        QVERIFY2(fixture.command({"tag", "release", b}), qPrintable(fixture.error));
        // Only a local remote-tracking ref; no remote configured or queried.
        QVERIFY2(fixture.command({"update-ref", remote, b}), qPrintable(fixture.error));
        QByteArray configuredRemotes;
        QVERIFY2(fixture.command({"remote"}, &configuredRemotes), qPrintable(fixture.error));
        QVERIFY(configuredRemotes.trimmed().isEmpty());
        QVERIFY2(fixture.command({"tag", "-a", "annotated-commit-inner", "-m", "Inner commit tag", a}), qPrintable(fixture.error));
        QVERIFY2(fixture.command({"tag", "-a", "annotated-commit-outer", "-m", "Outer commit tag", regular}), qPrintable(fixture.error));
        QVERIFY2(fixture.command({"tag", "noncommit-raw-blob", QString::fromLatin1(blobId)}), qPrintable(fixture.error));
        QVERIFY2(fixture.command({"tag", "noncommit-raw-tree", QString::fromLatin1(treeId)}), qPrintable(fixture.error));
        QVERIFY2(fixture.command({"tag", "-a", "noncommit-annotated-blob", "-m", "Inner blob tag",
                                  QString::fromLatin1(blobId)}), qPrintable(fixture.error));
        QVERIFY2(fixture.command({"tag", "-a", "noncommit-nested-blob", "-m", "Outer blob tag", annotatedBlob}),
                 qPrintable(fixture.error));

        QByteArray regularId, nestedId, annotatedBlobId, nestedBlobId;
        QVERIFY2(fixture.command({"rev-parse", regular}, &regularId), qPrintable(fixture.error));
        QVERIFY2(fixture.command({"rev-parse", nested}, &nestedId), qPrintable(fixture.error));
        QVERIFY2(fixture.command({"rev-parse", annotatedBlob}, &annotatedBlobId), qPrintable(fixture.error));
        QVERIFY2(fixture.command({"rev-parse", nestedBlob}, &nestedBlobId), qPrintable(fixture.error));
        regularId = regularId.trimmed();
        nestedId = nestedId.trimmed();
        annotatedBlobId = annotatedBlobId.trimmed();
        nestedBlobId = nestedBlobId.trimmed();
        QVERIFY(regularId != a.toLatin1() && nestedId != regularId && nestedId != a.toLatin1());
        QVERIFY(annotatedBlobId != blobId && nestedBlobId != annotatedBlobId && nestedBlobId != blobId);
        QByteArray tagObject;
        QVERIFY2(fixture.command({"cat-file", "-p", nested}, &tagObject), qPrintable(fixture.error));
        QVERIFY(tagObject.startsWith("object " + regularId + "\ntype tag\n"));
        QVERIFY2(fixture.command({"cat-file", "-p", nestedBlob}, &tagObject), qPrintable(fixture.error));
        QVERIFY(tagObject.startsWith("object " + annotatedBlobId + "\ntype tag\n"));

        const QVector<QPair<QString, QByteArray>> validRefs{
            {branch, a.toLatin1()}, {tag, b.toLatin1()}, {remote, b.toLatin1()},
            {regular, regularId}, {nested, nestedId}
        };
        const QVector<QPair<QString, QByteArray>> invalidRefs{
            {blob, blobId}, {treeRef, treeId}, {nestedBlob, nestedBlobId}, {annotatedBlob, annotatedBlobId}
        };
        for (const auto &ref : validRefs) {
            QByteArray peeled;
            QVERIFY2(fixture.command({"rev-parse", "--verify", "--end-of-options", ref.first + "^{commit}"}, &peeled),
                     qPrintable(fixture.error));
            const QString commit = ref.first == tag || ref.first == remote ? b : a;
            QCOMPARE(peeled.trimmed(), commit.toLatin1());
        }
        for (const auto &ref : invalidRefs) {
            QByteArray exact;
            QVERIFY2(fixture.command({"rev-parse", ref.first}, &exact), qPrintable(fixture.error));
            QCOMPARE(exact.trimmed(), ref.second);
            QVERIFY2(!fixture.command({"rev-parse", "--verify", "--end-of-options", ref.first + "^{commit}"}),
                     "Fixture non-commit ref unexpectedly resolves as a commit");
        }
        const QString path = directory.filePath("file.txt");
        const QByteArray working("unsaved working tree is not either commit\n");
        {
            QFile output(path);
            QVERIFY(output.open(QIODevice::WriteOnly | QIODevice::Truncate));
            QCOMPARE(output.write(working), qint64(working.size()));
        }
        QByteArray head, refs, index, porcelain;
        QVERIFY2(fixture.command({"rev-parse", "HEAD"}, &head), qPrintable(fixture.error));
        QVERIFY2(fixture.command({"show-ref"}, &refs), qPrintable(fixture.error));
        QVERIFY2(fixture.command({"ls-files", "--stage", "-z"}, &index), qPrintable(fixture.error));
        QVERIFY2(fixture.command({"status", "--porcelain=v1", "-z"}, &porcelain), qPrintable(fixture.error));
        const QByteArray headBytes = readFile(directory.filePath(".git/HEAD"));
        const QByteArray indexBytes = readFile(directory.filePath(".git/index"));
        const QByteArray configBytes = readFile(directory.filePath(".git/config"));
        QVERIFY(!headBytes.isEmpty() && !indexBytes.isEmpty() && !configBytes.isEmpty());
        const auto unchanged = [&] {
            QByteArray after;
            return readFile(path) == working && readFile(directory.filePath(".git/HEAD")) == headBytes
                && readFile(directory.filePath(".git/index")) == indexBytes
                && readFile(directory.filePath(".git/config")) == configBytes
                && fixture.command({"rev-parse", "HEAD"}, &after) && after == head
                && fixture.command({"show-ref"}, &after) && after == refs
                && fixture.command({"ls-files", "--stage", "-z"}, &after) && after == index
                && fixture.command({"status", "--porcelain=v1", "-z"}, &after) && after == porcelain;
        };

        // The generic raw ref inventory must still include valid Git refs
        // that point to non-commit objects; only comparison eligibility differs.
        GitBackend backend;
        const auto repo = backend.detectRepo(path);
        QVERIFY2(repo.ok(), qPrintable(repo.error.message));
        const auto stored = backend.references(repo.value);
        QVERIFY2(stored.ok(), qPrintable(stored.error.message));
        for (const auto &ref : validRefs + invalidRefs) {
            bool found = false;
            for (const auto &entry : stored.value)
                if (entry.name == ref.first && entry.objectId.toLatin1() == ref.second) found = true;
            QVERIFY2(found, qPrintable(ref.first));
        }
        QVERIFY(unchanged());

        VcsView view(path);
        view.setMode(VcsView::Revisions);
        view.resize(1200, 680);
        view.show();
        view.activateWindow();
        QVERIFY(QTest::qWaitForWindowActive(&view));
        auto *left = view.findChild<QLineEdit *>("vcsLeftRevision");
        auto *right = view.findChild<QLineEdit *>("vcsRightRevision");
        auto *refresh = view.findChild<QPushButton *>("vcsRefresh");
        auto *compare = view.findChild<QPushButton *>("vcsCompare");
        auto *files = view.findChild<QTreeWidget *>("vcsChanges");
        auto *direction = view.findChild<QLabel *>("vcsDirection");
        auto *browseLeft = view.findChild<QPushButton *>("vcsBrowseLeftReference");
        auto *browseRight = view.findChild<QPushButton *>("vcsBrowseRightReference");
        QVERIFY(left && right && refresh && compare && files && direction && browseLeft && browseRight);
        QTRY_VERIFY_WITH_TIMEOUT(!view.isBusy(), 10000);
        QCOMPARE(files->topLevelItemCount(), 1);
        QCOMPARE(files->topLevelItem(0)->text(2), QStringLiteral("file.txt"));
        QVERIFY(compare->isEnabled() && direction->text().contains(a.left(12)) && direction->text().contains(b.left(12)));
        const QString originalLeft = left->text(), originalRight = right->text();
        const QString appliedDirection = direction->text();
        auto *appliedRow = files->currentItem();
        QVERIFY(appliedRow && appliedRow->isSelected());
        QSignalSpy comparisons(&view, &VcsView::compareRequested);
        QSignalSpy errors(&view, &VcsView::errorOccurred);
        const auto input = [&](QLineEdit *field, const QString &value) {
            QWidget *owner = field->window();
            if (!owner || !field->isVisible() || !field->isEnabled()) return false;
            QTest::mouseClick(field, Qt::LeftButton);
            QApplication::processEvents();
            if (owner->focusWidget() != field) return false;
            if (QApplication::activeWindow() != owner) {
                owner->activateWindow();
                if (!QTest::qWaitForWindowActive(owner)) return false;
            }
            if (!field->hasFocus()) return false;
            QTest::keySequence(field, QKeySequence::SelectAll);
            if (value.isEmpty()) QTest::keyClick(field, Qt::Key_Backspace);
            else QTest::keyClicks(field, value);
            return field->text() == value;
        };
        const auto open = [&](QPushButton *button) -> QDialog * {
            view.activateWindow();
            if (!QTest::qWaitForWindowActive(&view) || !button->isEnabled()) return nullptr;
            QTest::mouseClick(button, Qt::LeftButton);
            QElapsedTimer elapsed;
            elapsed.start();
            do {
                if (auto *dialog = visibleReferencePicker(&view))
                    return QTest::qWaitForWindowActive(dialog) ? dialog : nullptr;
                QTest::qWait(10);
            } while (elapsed.elapsed() < 10000);
            return nullptr;
        };
        const auto rawRows = [&](QTreeWidget *tree) {
            if (!tree) return false;
            for (const auto &ref : validRefs + invalidRefs) {
                auto *item = findStoredReference(tree, ref.first);
                if (!item || item->text(1) != ref.first
                    || (item->text(2).toLatin1() != ref.second && item->toolTip(2).toLatin1() != ref.second))
                    return false;
            }
            return true;
        };
        const auto sameApplied = [&] {
            return files->topLevelItemCount() == 1 && files->currentItem() == appliedRow
                && direction->text() == appliedDirection && comparisons.isEmpty();
        };
        const auto pick = [&](QPushButton *browse, const QString &name) {
            auto *picker = open(browse);
            if (!picker) return false;
            auto *tree = picker->findChild<QTreeWidget *>("vcsReferenceList");
            auto *filter = picker->findChild<QLineEdit *>("vcsReferenceFilter");
            auto *box = picker->findChild<QDialogButtonBox *>();
            if (!tree || !filter || !box || !rawRows(tree) || !input(filter, name)
                || !chooseStoredReference(tree, name)) return false;
            auto *ok = box->button(QDialogButtonBox::Ok);
            if (!ok || !ok->isEnabled()) return false;
            QPointer<QDialog> guard(picker);
            QTest::mouseClick(ok, Qt::LeftButton);
            return !guard || !guard->isVisible();
        };

        if (mode < 4) {
            const auto invalid = invalidRefs.at(mode);
            const bool rightSide = mode == 1 || mode == 3;
            auto *picker = open(rightSide ? browseRight : browseLeft);
            QVERIFY(picker);
            auto *tree = picker->findChild<QTreeWidget *>("vcsReferenceList");
            auto *filter = picker->findChild<QLineEdit *>("vcsReferenceFilter");
            auto *box = picker->findChild<QDialogButtonBox *>();
            QVERIFY(tree && tree->isVisible() && filter && box && rawRows(tree));
            auto *ok = box->button(QDialogButtonBox::Ok);
            auto *cancel = box->button(QDialogButtonBox::Cancel);
            QVERIFY(ok && cancel);
            // First deliberately choose a valid different row. An invalid
            // click must not leave an unrelated prior valid target actionable.
            QVERIFY(chooseStoredReference(tree, nested));
            QVERIFY(ok->isEnabled());
            if (mode != 0) {
                QVERIFY(input(filter, invalid.first));
                QCOMPARE(visibleStoredReferences(tree), 1);
                QVERIFY(tree->selectedItems().isEmpty() && !ok->isEnabled());
            }
            auto *item = findStoredReference(tree, invalid.first);
            QVERIFY(item && !item->isHidden() && item->text(1) == invalid.first);
            QString explanation;
            for (int col = 0; col < 3; ++col)
                explanation += item->text(col) + QLatin1Char(' ') + item->toolTip(col) + QLatin1Char(' ');
            tree->scrollToItem(item, QAbstractItemView::EnsureVisible);
            const QRect hit = tree->visualItemRect(item).intersected(tree->viewport()->rect());
            QVERIFY(!hit.isEmpty() && tree->itemAt(hit.center()) == item);
            QTest::mouseClick(tree->viewport(), Qt::LeftButton, Qt::NoModifier, hit.center());
            const auto selected = tree->selectedItems();
            const bool exactOrNone = selected.isEmpty()
                || (selected.size() == 1 && selected.first() == item && tree->currentItem() == item);
            const bool offered = ok->isEnabled();
            QPointer<QDialog> guard(picker);
            if (mode == 1 || mode == 2) {
                const QRect doubleHit = tree->visualItemRect(item).intersected(tree->viewport()->rect());
                QVERIFY(!doubleHit.isEmpty() && tree->itemAt(doubleHit.center()) == item);
                QTest::mouseDClick(tree->viewport(), Qt::LeftButton, Qt::NoModifier, doubleHit.center());
            } else if (offered) {
                // The old product actually allows a native acceptance;
                // a fixed disabled button cannot be activated by the user.
                QTest::mouseClick(ok, Qt::LeftButton);
            }
            QApplication::processEvents();
            qInfo() << "actual noncommit picker target" << invalid.first << "raw object" << invalid.second
                    << "offered OK" << offered << "exact-or-none selection" << exactOrNone
                    << "dialog still open" << bool(guard && guard->isVisible())
                    << "left draft" << left->text() << "right draft" << right->text();
            QVERIFY(unchanged());
            QVERIFY(sameApplied());
            QCOMPARE(errors.size(), 0);
            QVERIFY2(!offered, "A real ref which does not resolve to a commit is offered as a comparison revision");
            QVERIFY2(exactOrNone, "An ineligible ref click retained a different prior valid selection");
            QVERIFY2(guard && guard->isVisible(), "Ineligible reference double-click accepted/closed the picker");
            QCOMPARE(left->text(), originalLeft);
            QCOMPARE(right->text(), originalRight);
            QVERIFY2(explanation.contains(QStringLiteral("无法在本地解析为提交")), qPrintable(explanation));

            // The same dialog can recover from an ineligible choice without
            // substituting a target on its own.
            QVERIFY(input(filter, nested));
            QCOMPARE(visibleStoredReferences(tree), 1);
            QVERIFY(tree->selectedItems().isEmpty() && !ok->isEnabled());
            QVERIFY(chooseStoredReference(tree, nested));
            QVERIFY(ok->isEnabled());
            QTest::mouseClick(cancel, Qt::LeftButton);
            QTRY_VERIFY(!guard || !guard->isVisible());
            QCOMPARE(left->text(), originalLeft);
            QCOMPARE(right->text(), originalRight);
            QVERIFY(sameApplied());
            QVERIFY(unchanged());
            return;
        }

        QString acceptedLeft, acceptedRight;
        if (mode == 6) {
            // Free-form entry is still available. Only explicit apply rejects
            // a manually chosen non-commit ref, then a valid manual edit repairs it.
            QVERIFY(input(left, blob));
            QCOMPARE(left->text(), blob);
            QVERIFY(sameApplied());
            QTest::mouseClick(refresh, Qt::LeftButton);
            QTRY_VERIFY_WITH_TIMEOUT(!view.isBusy(), 10000);
            QCOMPARE(errors.size(), 1);
            QCOMPARE(files->topLevelItemCount(), 0);
            QVERIFY(!compare->isEnabled() && comparisons.isEmpty());
            acceptedLeft = branch;
            acceptedRight = tag;
            QVERIFY(input(left, acceptedLeft) && input(right, acceptedRight));
        } else {
            acceptedLeft = mode == 4 ? nested : regular;
            acceptedRight = mode == 4 ? remote : tag;
            QVERIFY(pick(browseLeft, acceptedLeft));
            QCOMPARE(left->text(), acceptedLeft);
            QCOMPARE(right->text(), originalRight);
            QVERIFY(sameApplied());
            QVERIFY(pick(browseRight, acceptedRight));
            QCOMPARE(left->text(), acceptedLeft);
            QCOMPARE(right->text(), acceptedRight);
            QVERIFY(sameApplied());
            QCOMPARE(errors.size(), 0);
        }
        view.activateWindow();
        QVERIFY(QTest::qWaitForWindowActive(&view));
        QTest::mouseClick(refresh, Qt::LeftButton);
        QTRY_VERIFY_WITH_TIMEOUT(!view.isBusy(), 10000);
        QCOMPARE(files->topLevelItemCount(), 1);
        QCOMPARE(files->topLevelItem(0)->text(2), QStringLiteral("file.txt"));
        QVERIFY(direction->text().contains(acceptedLeft) && direction->text().contains(acceptedRight));
        QVERIFY(direction->text().contains(a.left(12)) && direction->text().contains(b.left(12)));
        if (mode == 4) QVERIFY(!direction->text().contains(QString::fromLatin1(nestedId.left(12))));
        if (mode == 5) QVERIFY(!direction->text().contains(QString::fromLatin1(regularId.left(12))));
        QVERIFY(compare->isEnabled());
        QTest::mouseClick(compare, Qt::LeftButton);
        QTRY_COMPARE_WITH_TIMEOUT(comparisons.size(), 1, 10000);
        QTRY_VERIFY_WITH_TIMEOUT(!view.isBusy(), 10000);
        const auto snapshot = qvariant_cast<Comparison>(comparisons.first().at(0));
        QVERIFY(snapshot.lifetime);
        QCOMPARE(readFile(snapshot.leftPath), oldBytes);
        QCOMPARE(readFile(snapshot.rightPath), newBytes);
        QVERIFY(snapshot.leftLabel.contains(a.left(12)) && snapshot.rightLabel.contains(b.left(12)));
        QCOMPARE(errors.size(), mode == 6 ? 1 : 0);
        QVERIFY(unchanged());
    }

    void revisionReferenceBrowserPreservesRequestIdentity_data()
    {
        QTest::addColumn<int>("mode");
        QTest::newRow("mode-switch-discards-old-references") << 0;
        QTest::newRow("path-draft-change-discards-old-references") << 1;
        QTest::newRow("target-revision-draft-change-discards-old-references") << 2;
        QTest::newRow("cancel-discards-old-references") << 3;
        QTest::newRow("local-filter-and-draft-no-extra-backend-query") << 4;
    }

    void revisionReferenceBrowserPreservesRequestIdentity()
    {
        QFETCH(int, mode);
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        auto backend = QSharedPointer<FakeBackend>::create();
        backend->setRoot(directory.path());
        backend->setChanges({change("M", "file.txt")});
        const QString branch = QStringLiteral("refs/heads/shared");
        const QString tag = QStringLiteral("refs/tags/shared");
        backend->setReferences({{branch, QString(40, 'b'), QStringLiteral("branch")},
                                {tag, QString(40, 'c'), QStringLiteral("tag")}});
        VcsView view(directory.path(), backend);
        view.setMode(VcsView::Revisions);
        view.resize(1200, 680);
        view.show();
        view.activateWindow();
        QVERIFY(QTest::qWaitForWindowActive(&view));
        auto *left = view.findChild<QLineEdit *>("vcsLeftRevision");
        auto *right = view.findChild<QLineEdit *>("vcsRightRevision");
        auto *path = view.findChild<QLineEdit *>("vcsPath");
        auto *combo = view.findChild<QComboBox *>("vcsMode");
        auto *cancel = view.findChild<QPushButton *>("vcsCancel");
        auto *direction = view.findChild<QLabel *>("vcsDirection");
        auto *files = view.findChild<QTreeWidget *>("vcsChanges");
        QVERIFY(left && right && path && combo && cancel && direction && files);
        QTRY_VERIFY(!view.isBusy());
        QCOMPARE(files->topLevelItemCount(), 1);
        auto *browse = view.findChild<QPushButton *>("vcsBrowseLeftReference");
        QVERIFY2(browse && browse->isVisible() && browse->isEnabled(), "Missing native reference browse control");
        const auto originalLeft = left->text(), originalRight = right->text(), originalPath = path->text();
        const auto originalDirection = direction->text();
        auto *originalRow = files->currentItem();
        const int oldDiffCount = backend->diffCalls().size(), oldLogCount = backend->logCalls().size();
        QSignalSpy comparisons(&view, &VcsView::compareRequested);
        QVERIFY(backend->referenceRoots().isEmpty());
        if (mode == 4) {
            QTest::mouseClick(browse, Qt::LeftButton);
            QTRY_VERIFY(visibleReferencePicker(&view));
            auto *picker = visibleReferencePicker(&view);
            QVERIFY(QTest::qWaitForWindowActive(picker));
            auto *tree = picker->findChild<QTreeWidget *>("vcsReferenceList");
            auto *filter = picker->findChild<QLineEdit *>("vcsReferenceFilter");
            auto *box = picker->findChild<QDialogButtonBox *>();
            QVERIFY(tree && filter && box);
            QCOMPARE(backend->referenceRoots(), QStringList{directory.path()});
            QCOMPARE(visibleStoredReferences(tree), 2);
            QTest::mouseClick(filter, Qt::LeftButton);
            QVERIFY(filter->hasFocus());
            QTest::keyClicks(filter, "refs/tags");
            QCOMPARE(visibleStoredReferences(tree), 1);
            QVERIFY(chooseStoredReference(tree, tag));
            QPointer<QDialog> guard(picker);
            QTest::mouseClick(box->button(QDialogButtonBox::Ok), Qt::LeftButton);
            QTRY_VERIFY(!guard || !guard->isVisible());
            QCOMPARE(left->text(), tag);
            QCOMPARE(right->text(), originalRight);
            QCOMPARE(path->text(), originalPath);
            QCOMPARE(backend->referenceRoots(), QStringList{directory.path()});
            QCOMPARE(backend->diffCalls().size(), oldDiffCount);
            QCOMPARE(backend->logCalls().size(), oldLogCount);
            QCOMPARE(direction->text(), originalDirection);
            QVERIFY(files->currentItem() == originalRow);
            QCOMPARE(comparisons.count(), 0);
            QVERIFY(!backend->calledOnGui.load());
            return;
        }

        // A real blocked worker reply is returned even after cancellation;
        // only the UI's request identity/generation can discard it.
        struct Cleanup {
            QSharedPointer<FakeBackend> backend;
            QThreadPool *pool = QThreadPool::globalInstance();
            int previous;
            explicit Cleanup(QSharedPointer<FakeBackend> backend)
                : backend(std::move(backend)), previous(pool->maxThreadCount())
            { pool->setMaxThreadCount(qMax(2, previous)); }
            ~Cleanup() {
                backend->blockedReferenceRelease.release();
                pool->waitForDone();
                pool->setMaxThreadCount(previous);
            }
        } cleanup(backend);
        backend->blockNextReference.store(true);
        QTest::mouseClick(browse, Qt::LeftButton);
        QTRY_VERIFY(backend->blockedReferenceEntered.load());
        QVERIFY(view.isBusy());
        QCOMPARE(backend->referenceRoots(), QStringList{directory.path()});
        const QString newDraft = QStringLiteral("newly typed draft");
        if (mode == 0) {
            QVERIFY(chooseVcsFilterComboItem(combo, int(VcsView::Head)));
            QTRY_VERIFY(!view.isBusy());
            QCOMPARE(view.mode(), VcsView::Head);
        } else if (mode == 1 || mode == 2) {
            auto *edit = mode == 1 ? path : left;
            QTest::mouseClick(edit, Qt::LeftButton);
            QVERIFY(edit->hasFocus());
            QTest::keySequence(edit, QKeySequence::SelectAll);
            QTest::keyClicks(edit, newDraft);
            QCOMPARE(edit->text(), newDraft);
        } else {
            QVERIFY(cancel->isEnabled());
            QTest::mouseClick(cancel, Qt::LeftButton);
            QTRY_VERIFY(!view.isBusy());
        }
        backend->blockedReferenceRelease.release();
        QTRY_VERIFY(backend->blockedReferenceExited.load());
        QThreadPool::globalInstance()->waitForDone();
        QApplication::processEvents();
        QTRY_VERIFY(!view.isBusy());
        QVERIFY(!visibleReferencePicker(&view));
        QCOMPARE(left->text(), mode == 2 ? newDraft : originalLeft);
        QCOMPARE(right->text(), originalRight);
        QCOMPARE(path->text(), mode == 1 ? newDraft : originalPath);
        QCOMPARE(comparisons.count(), 0);
        QCOMPARE(backend->referenceRoots(), QStringList{directory.path()});
        if (mode == 0 || mode == 3) QVERIFY(backend->referenceCancellationObserved.load());
        if (mode != 0) {
            QCOMPARE(backend->diffCalls().size(), oldDiffCount);
            QCOMPARE(backend->logCalls().size(), oldLogCount);
            QCOMPARE(direction->text(), originalDirection);
            QVERIFY(files->currentItem() == originalRow);
        }
        QVERIFY(!backend->calledOnGui.load());
    }

    void stagedModeUsesExactReadOnlySources_data()
    {
        QTest::addColumn<int>("mode");
        QTest::newRow("head-to-index-stage-zero-and-scoped-rename") << 0;
        QTest::newRow("unresolved-index-conflict-refused") << 1;
        QTest::newRow("unborn-head-no-substitute-and-index-recovery") << 2;
        QTest::newRow("history-draft-and-existing-mode-preserved") << 3;
        QTest::newRow("existing-index-to-working-tree-control") << 4;
    }

    void stagedModeUsesExactReadOnlySources()
    {
        QFETCH(int, mode);
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        QVERIFY(QDir(directory.path()).mkdir("scope"));
        const QString partial = QStringLiteral("scope/partial.txt");
        const QString renamedFrom = QStringLiteral("scope/old-name.txt");
        const QString renamedTo = QStringLiteral("elsewhere/new-name.txt");
        auto backend = QSharedPointer<FakeBackend>::create();
        backend->setRoot(directory.path());
        Change conflict = change("U", QStringLiteral("scope/conflict.txt"));
        conflict.conflict = true;
        const QVector<Change> entries = mode == 1 ? QVector<Change>{conflict}
            : QVector<Change>{change("M", partial), change("R100", renamedTo, renamedFrom),
                              change("M", "unrelated/outside.txt")};
        backend->setChanges(entries);
        backend->setCommits({commit("selected-history", {"parent-history"})});
        if (mode == 2) backend->setHead(false);
        VcsView view(directory.filePath("scope"), backend);
        if (mode == 2) view.setMode(VcsView::Index);
        if (mode == 3) view.setMode(VcsView::History);
        view.resize(1050, 650);
        view.show();
        view.activateWindow();
        QVERIFY(QTest::qWaitForWindowActive(&view));
        auto *combo = view.findChild<QComboBox *>("vcsMode");
        auto *changes = view.findChild<QTreeWidget *>("vcsChanges");
        auto *compare = view.findChild<QPushButton *>("vcsCompare");
        auto *direction = view.findChild<QLabel *>("vcsDirection");
        auto *status = view.findChild<QLabel *>("vcsStatus");
        auto *pathFilter = view.findChild<QLineEdit *>("vcsChangePathFilter");
        auto *visibleCount = view.findChild<QLabel *>("vcsChangeVisibleCount");
        QVERIFY(combo && changes && compare && direction && status && pathFilter && visibleCount);
        QTRY_COMPARE(changes->topLevelItemCount(), mode == 1 ? 1 : 2);
        QTRY_VERIFY(!view.isBusy());
        QVERIFY(compare->isEnabled());
        QVERIFY(!backend->diffCalls().isEmpty());
        QSignalSpy comparisons(&view, &VcsView::compareRequested);
        QSignalSpy errors(&view, &VcsView::errorOccurred);

        if (mode == 4) {
            // Existing real mode selection and read-only source control.
            const auto before = backend->diffCalls().size();
            QVERIFY(chooseVcsFilterComboItem(combo, int(VcsView::Index)));
            QTRY_VERIFY(backend->diffCalls().size() > before);
            QTRY_VERIFY(!view.isBusy());
            QCOMPARE(view.mode(), VcsView::Index);
            QCOMPARE(backend->diffCalls().last().left.kind, SourceKind::Index);
            QCOMPARE(backend->diffCalls().last().right.kind, SourceKind::WorkingTree);
            QTest::mouseClick(compare, Qt::LeftButton);
            QTRY_COMPARE(comparisons.size(), 1);
            const auto snapshot = qvariant_cast<Comparison>(comparisons.first().at(0));
            QCOMPARE(readFile(snapshot.leftPath), FakeBackend::payload(partial, Source::index()));
            QCOMPARE(readFile(snapshot.rightPath), FakeBackend::payload(partial, Source::workingTree()));
            return;
        }

        // No reference to the new enum value in this old-compatible test.
        const int stagedRow = combo->findText(QStringLiteral("审阅已暂存变更（HEAD → 暂存区）"), Qt::MatchExactly);
        QVERIFY2(stagedRow >= 0, "Missing staged-only HEAD-to-Index comparison mode");
        QCOMPARE(stagedRow, 4); // append, do not remap the previous four modes
        QCOMPARE(combo->count(), 5);
        QString priorHistoryMessage;
        if (mode == 3) {
            auto *message = view.findChild<QLineEdit *>("vcsHistoryMessageFilter");
            auto *apply = view.findChild<QPushButton *>("vcsApplyHistoryFilters");
            QVERIFY(message && apply && message->isVisible());
            priorHistoryMessage = QStringLiteral("Fixture subject");
            QTest::mouseClick(message, Qt::LeftButton);
            QVERIFY(message->hasFocus());
            QTest::keyClicks(message, priorHistoryMessage);
            const auto before = backend->logCalls().size();
            QTest::mouseClick(apply, Qt::LeftButton);
            QTRY_VERIFY(backend->logCalls().size() > before);
            QTRY_VERIFY(!view.isBusy());
            QCOMPARE(backend->logCalls().last().message, priorHistoryMessage);
            QTest::mouseClick(message, Qt::LeftButton);
            QTest::keySequence(message, QKeySequence::SelectAll);
            QTest::keyClicks(message, "unapplied draft");
            QCOMPARE(message->text(), QString("unapplied draft"));
        }

        const auto before = backend->diffCalls().size();
        QVERIFY(chooseVcsFilterComboItem(combo, stagedRow));
        if (mode == 2) {
            QTRY_COMPARE(errors.size(), 1);
            QTRY_VERIFY(!view.isBusy());
            QCOMPARE(backend->diffCalls().size(), before);
            QCOMPARE(changes->topLevelItemCount(), 0);
            QVERIFY(!compare->isEnabled());
            QVERIFY2(status->text().contains(QStringLiteral("尚无 HEAD")), qPrintable(status->text()));
            QCOMPARE(comparisons.size(), 0);
            QVERIFY(chooseVcsFilterComboItem(combo, int(VcsView::Index)));
            QTRY_VERIFY(backend->diffCalls().size() > before);
            QTRY_VERIFY(!view.isBusy());
            QCOMPARE(backend->diffCalls().last().left.kind, SourceKind::Index);
            QCOMPARE(backend->diffCalls().last().right.kind, SourceKind::WorkingTree);
            QVERIFY(compare->isEnabled());
            return;
        }
        QTRY_VERIFY(backend->diffCalls().size() > before);
        QTRY_VERIFY(!view.isBusy());
        const auto query = backend->diffCalls().last();
        QCOMPARE(query.root, directory.path());
        QCOMPARE(query.left.kind, SourceKind::Revision);
        QCOMPARE(query.left.revision, QString(40, 'a'));
        QCOMPARE(query.right.kind, SourceKind::Index);
        QCOMPARE(query.right.stage, 0);
        QVERIFY(direction->text().contains(QStringLiteral("HEAD")));
        QVERIFY(direction->text().contains(QStringLiteral("暂存区")));
        QVERIFY(!direction->text().contains(QStringLiteral("工作副本")));
        QCOMPARE(changes->topLevelItemCount(), mode == 1 ? 1 : 2);
        if (mode == 1) {
            QVERIFY(changes->currentItem());
            QCOMPARE(changes->currentItem()->text(2), conflict.path);
            QVERIFY(compare->isEnabled());
            const auto contentBefore = backend->contentCalls().size();
            QTest::mouseClick(compare, Qt::LeftButton);
            QTRY_COMPARE(errors.size(), 1);
            QVERIFY(!view.isBusy());
            QCOMPARE(backend->contentCalls().size(), contentBefore);
            QCOMPARE(comparisons.size(), 0);
            QVERIFY(status->text().contains(QStringLiteral("冲突")));
            QVERIFY(status->text().contains(QStringLiteral("stage 0")));
            return;
        }

        QTest::mouseClick(compare, Qt::LeftButton);
        QTRY_COMPARE(comparisons.size(), 1);
        QTRY_VERIFY(!view.isBusy());
        auto snapshot = qvariant_cast<Comparison>(comparisons.first().at(0));
        QCOMPARE(readFile(snapshot.leftPath), FakeBackend::payload(partial, Source::at(QString(40, 'a'))));
        QCOMPARE(readFile(snapshot.rightPath), FakeBackend::payload(partial, Source::index()));
        QVERIFY(snapshot.lifetime);
        QVERIFY(snapshot.leftLabel.contains(QStringLiteral("HEAD")));
        QVERIFY(snapshot.rightLabel.contains(QStringLiteral("暂存区")));
        QVERIFY(!snapshot.rightLabel.contains(QStringLiteral("工作副本")));
        // Existing VCS-009 path scoping + filter on the rename's OLD path.
        QTest::mouseClick(pathFilter, Qt::LeftButton);
        QVERIFY(pathFilter->hasFocus());
        QTest::keyClicks(pathFilter, "old-name");
        QCOMPARE(visibleCount->text(), QStringLiteral("可见 1 / 共 2"));
        QTreeWidgetItem *renamed = changes->topLevelItem(1);
        QVERIFY(renamed && !renamed->isHidden());
        QCOMPARE(renamed->text(1), renamedFrom);
        QCOMPARE(renamed->text(2), renamedTo);
        changes->scrollToItem(renamed, QAbstractItemView::EnsureVisible);
        const QRect rect = changes->visualItemRect(renamed).intersected(changes->viewport()->rect());
        QVERIFY(!rect.isEmpty() && changes->itemAt(rect.center()) == renamed);
        QTest::mouseClick(changes->viewport(), Qt::LeftButton, Qt::NoModifier, rect.center());
        QVERIFY(compare->isEnabled());
        QTest::mouseClick(compare, Qt::LeftButton);
        QTRY_COMPARE(comparisons.size(), 2);
        QTRY_VERIFY(!view.isBusy());
        snapshot = qvariant_cast<Comparison>(comparisons.last().at(0));
        QCOMPARE(readFile(snapshot.leftPath), FakeBackend::payload(renamedFrom, Source::at(QString(40, 'a'))));
        QCOMPARE(readFile(snapshot.rightPath), FakeBackend::payload(renamedTo, Source::index()));
        if (mode == 3) {
            const auto logCount = backend->logCalls().size();
            QVERIFY(chooseVcsFilterComboItem(combo, int(VcsView::History)));
            QTRY_VERIFY(backend->logCalls().size() > logCount);
            QTRY_VERIFY(!view.isBusy());
            QCOMPARE(backend->logCalls().last().message, priorHistoryMessage);
            QCOMPARE(view.findChild<QLineEdit *>("vcsHistoryMessageFilter")->text(), QString("unapplied draft"));
            QCOMPARE(pathFilter->text(), QString("old-name"));
            QCOMPARE(visibleCount->text(), QStringLiteral("可见 1 / 共 2"));
        }
        QVERIFY(!backend->calledOnGui.load());
    }

    void stagedModePreservesRealGitSources_data()
    {
        QTest::addColumn<bool>("scoped");
        QTest::newRow("repository-root") << false;
        QTest::newRow("path-scoped") << true;
    }

    void stagedModePreservesRealGitSources()
    {
        QFETCH(bool, scoped);
        const QString git = QStandardPaths::findExecutable(QStringLiteral("git"));
        QVERIFY2(!git.isEmpty(), "Real Git required for staged comparison fixture");
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        ViewGitFixture fixture(git, directory.path());
        QVERIFY2(fixture.init(), qPrintable(fixture.error));
        QVERIFY(QDir(directory.path()).mkdir("scope"));
        const QString partial = QStringLiteral("scope/partial.txt");
        const QString added = QStringLiteral("scope/added.txt");
        const QString removed = QStringLiteral("scope/removed.txt");
        const QString oldName = QStringLiteral("scope/老 名称.txt");
        const QString newName = QStringLiteral("scope/新 名称.txt");
        const QString unstaged = QStringLiteral("scope/unstaged.txt");
        const QString untracked = QStringLiteral("scope/untracked.txt");
        const QString outside = QStringLiteral("outside.txt");
        const QByteArray originalRename("Unchanged renamed payload.\nSecond line.\n");
        const auto write = [&](const QString &path, const QByteArray &bytes) {
            QFile file(directory.filePath(path));
            return file.open(QIODevice::WriteOnly | QIODevice::Truncate) && file.write(bytes) == bytes.size();
        };
        QVERIFY(write(partial, "head partial\n"));
        QVERIFY(write(removed, "head removed\n"));
        QVERIFY(write(oldName, originalRename));
        QVERIFY(write(unstaged, "head unstaged\n"));
        QVERIFY(write(outside, "head outside\n"));
        QVERIFY2(fixture.command({"add", "-A"}), qPrintable(fixture.error));
        QVERIFY2(fixture.command({"commit", "-q", "-m", "baseline"}), qPrintable(fixture.error));
        QVERIFY(write(partial, "staged partial\n"));
        QVERIFY(write(added, "staged addition\n"));
        QVERIFY(write(outside, "staged outside\n"));
        QVERIFY2(fixture.command({"add", "--", partial, added, outside}), qPrintable(fixture.error));
        QVERIFY2(fixture.command({"rm", "--", removed}), qPrintable(fixture.error));
        QVERIFY2(fixture.command({"mv", "--", oldName, newName}), qPrintable(fixture.error));
        QVERIFY(write(partial, "working partial, not staged\n"));
        QVERIFY(write(added, "working addition, not staged\n"));
        QVERIFY(write(removed, "recreated working file, absent in index\n"));
        QVERIFY(write(unstaged, "working unstaged only\n"));
        QVERIFY(write(untracked, "untracked only\n"));
        QByteArray head, index, status;
        QVERIFY2(fixture.command({"rev-parse", "HEAD"}, &head), qPrintable(fixture.error));
        QVERIFY2(fixture.command({"ls-files", "--stage", "-z"}, &index), qPrintable(fixture.error));
        QVERIFY2(fixture.command({"status", "--porcelain=v1", "-z"}, &status), qPrintable(fixture.error));

        VcsView view(scoped ? directory.filePath("scope") : directory.path());
        view.resize(1050, 650);
        view.show();
        view.activateWindow();
        QVERIFY(QTest::qWaitForWindowActive(&view));
        auto *combo = view.findChild<QComboBox *>("vcsMode");
        auto *changes = view.findChild<QTreeWidget *>("vcsChanges");
        auto *compare = view.findChild<QPushButton *>("vcsCompare");
        auto *direction = view.findChild<QLabel *>("vcsDirection");
        QVERIFY(combo && changes && compare && direction);
        const auto find = [&](const QString &path) -> QTreeWidgetItem * {
            for (int row = 0; row < changes->topLevelItemCount(); ++row)
                if (changes->topLevelItem(row)->text(2) == path) return changes->topLevelItem(row);
            return nullptr;
        };
        QTRY_VERIFY_WITH_TIMEOUT(find(partial) && find(unstaged) && find(untracked), 10000);
        QTRY_VERIFY_WITH_TIMEOUT(!view.isBusy(), 10000);
        const int stagedRow = combo->findText(QStringLiteral("审阅已暂存变更（HEAD → 暂存区）"), Qt::MatchExactly);
        QVERIFY2(stagedRow >= 0, "Missing real staged-only HEAD-to-Index mode");
        QVERIFY(chooseVcsFilterComboItem(combo, stagedRow));
        QTRY_COMPARE_WITH_TIMEOUT(changes->topLevelItemCount(), scoped ? 4 : 5, 10000);
        QTRY_VERIFY_WITH_TIMEOUT(!view.isBusy(), 10000);
        QVERIFY(find(partial) && find(added) && find(removed) && find(newName));
        QVERIFY(!find(unstaged) && !find(untracked) && !find(oldName));
        QCOMPARE(find(outside) != nullptr, !scoped);
        QCOMPARE(find(newName)->text(1), oldName);
        QVERIFY(direction->text().contains(QString::fromLatin1(head.trimmed().left(12))));
        QVERIFY(direction->text().contains(QStringLiteral("暂存区")));
        QVERIFY(!direction->text().contains(QStringLiteral("工作副本")));

        struct Expected { QString path; QByteArray left; QByteArray right; QString oldPath; };
        QVector<Expected> wanted{
            {partial, "head partial\n", "staged partial\n", {}},
            {added, QByteArray(), "staged addition\n", {}},
            {removed, "head removed\n", QByteArray(), {}},
            {newName, originalRename, originalRename, oldName}};
        if (!scoped) wanted.append({outside, "head outside\n", "staged outside\n", {}});
        QSignalSpy comparisons(&view, &VcsView::compareRequested);
        for (const Expected &entry : wanted) {
            auto *item = find(entry.path);
            QVERIFY(item && !item->isHidden());
            changes->scrollToItem(item, QAbstractItemView::EnsureVisible);
            const QRect rect = changes->visualItemRect(item).intersected(changes->viewport()->rect());
            QVERIFY(!rect.isEmpty() && changes->itemAt(rect.center()) == item);
            QTest::mouseClick(changes->viewport(), Qt::LeftButton, Qt::NoModifier, rect.center());
            QVERIFY(changes->currentItem() == item && item->isSelected() && compare->isEnabled());
            const int count = comparisons.size();
            QTest::mouseClick(compare, Qt::LeftButton);
            QTRY_COMPARE_WITH_TIMEOUT(comparisons.size(), count + 1, 10000);
            QTRY_VERIFY_WITH_TIMEOUT(!view.isBusy(), 10000);
            const auto snapshot = qvariant_cast<Comparison>(comparisons.last().at(0));
            QVERIFY(snapshot.lifetime);
            QCOMPARE(readFile(snapshot.leftPath), entry.left);
            QCOMPARE(readFile(snapshot.rightPath), entry.right);
            const QString oldPath = entry.oldPath.isEmpty() ? entry.path : entry.oldPath;
            QVERIFY(snapshot.leftLabel.endsWith(oldPath));
            QVERIFY(snapshot.rightLabel.endsWith(entry.path));
            if (entry.path != added) QVERIFY(snapshot.leftLabel.contains(QStringLiteral("HEAD")));
            if (entry.path != removed) QVERIFY(snapshot.rightLabel.contains(QStringLiteral("暂存区")));
            QVERIFY(!snapshot.rightLabel.contains(QStringLiteral("工作副本")));
        }
        QCOMPARE(readFile(directory.filePath(partial)), QByteArray("working partial, not staged\n"));
        QCOMPARE(readFile(directory.filePath(added)), QByteArray("working addition, not staged\n"));
        QCOMPARE(readFile(directory.filePath(removed)), QByteArray("recreated working file, absent in index\n"));
        QCOMPARE(readFile(directory.filePath(newName)), originalRename);
        QVERIFY(!QFileInfo::exists(directory.filePath(oldName)));
        QCOMPARE(readFile(directory.filePath(unstaged)), QByteArray("working unstaged only\n"));
        QCOMPARE(readFile(directory.filePath(untracked)), QByteArray("untracked only\n"));
        QCOMPARE(readFile(directory.filePath(outside)), QByteArray("staged outside\n"));
        QByteArray after;
        QVERIFY2(fixture.command({"rev-parse", "HEAD"}, &after), qPrintable(fixture.error));
        QCOMPARE(after, head);
        QVERIFY2(fixture.command({"ls-files", "--stage", "-z"}, &after), qPrintable(fixture.error));
        QCOMPARE(after, index);
        QVERIFY2(fixture.command({"status", "--porcelain=v1", "-z"}, &after), qPrintable(fixture.error));
        QCOMPARE(after, status);
    }

    void stagedDeletionRequiresCurrentIndexAbsence_data()
    {
        QTest::addColumn<int>("mode");
        QTest::newRow("still-deleted-physical-absent-control") << 0;
        QTest::newRow("still-deleted-working-file-recreated-control") << 1;
        QTest::newRow("unstaged-after-list-physical-absent") << 2;
        QTest::newRow("unstaged-after-list-working-file-recreated") << 3;
        QTest::newRow("restaged-real-zero-byte-blob") << 4;
        QTest::newRow("restaged-replacement-different-working-bytes") << 5;
    }

    void stagedDeletionRequiresCurrentIndexAbsence()
    {
        QFETCH(int, mode);
        const QString git = QStandardPaths::findExecutable(QStringLiteral("git"));
        QVERIFY2(!git.isEmpty(), "Real Git required for stale staged-deletion fixture");
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        ViewGitFixture fixture(git, directory.path());
        QVERIFY2(fixture.init(), qPrintable(fixture.error));
        QVERIFY(QDir(directory.path()).mkdir("scope"));
        const QString path = QStringLiteral("scope/removed.txt");
        const QString control = QStringLiteral("scope/unchanged.txt");
        const QByteArray original("committed deletion candidate\n");
        const QByteArray controlBytes("keep this unrelated source unchanged\n");
        const auto write = [&](const QString &name, const QByteArray &bytes) {
            QFile file(directory.filePath(name));
            return file.open(QIODevice::WriteOnly | QIODevice::Truncate) && file.write(bytes) == bytes.size();
        };
        QVERIFY(write(path, original));
        QVERIFY(write(control, controlBytes));
        QVERIFY2(fixture.command({"add", "--", path, control}), qPrintable(fixture.error));
        QVERIFY2(fixture.command({"commit", "-q", "-m", "Baseline"}), qPrintable(fixture.error));
        QByteArray originalHead;
        QVERIFY2(fixture.command({"rev-parse", "HEAD"}, &originalHead), qPrintable(fixture.error));
        QVERIFY2(!originalHead.trimmed().isEmpty(), qPrintable(fixture.error));
        QVERIFY2(fixture.command({"rm", "--", path}), qPrintable(fixture.error));
        QByteArray stagedBeforeList, entryBeforeList;
        QVERIFY2(fixture.command({"diff", "--cached", "--name-status", "--", path}, &stagedBeforeList),
                 qPrintable(fixture.error));
        QVERIFY2(fixture.command({"ls-files", "--stage", "-z", "--", path}, &entryBeforeList),
                 qPrintable(fixture.error));
        QCOMPARE(stagedBeforeList.trimmed(), QByteArray("D\t") + path.toUtf8());
        QVERIFY(entryBeforeList.isEmpty() && !QFileInfo::exists(directory.filePath(path)));

        VcsView view(directory.filePath("scope"));
        view.resize(1050, 650);
        view.show();
        view.activateWindow();
        QVERIFY(QTest::qWaitForWindowActive(&view));
        auto *combo = view.findChild<QComboBox *>("vcsMode");
        auto *files = view.findChild<QTreeWidget *>("vcsChanges");
        auto *compare = view.findChild<QPushButton *>("vcsCompare");
        auto *refresh = view.findChild<QPushButton *>("vcsRefresh");
        auto *direction = view.findChild<QLabel *>("vcsDirection");
        auto *statusLabel = view.findChild<QLabel *>("vcsStatus");
        QVERIFY(combo && files && compare && refresh && direction && statusLabel);
        QTRY_VERIFY_WITH_TIMEOUT(!view.isBusy(), 10000);
        const int stagedRow = combo->findText(QStringLiteral("审阅已暂存变更（HEAD → 暂存区）"), Qt::MatchExactly);
        QVERIFY(stagedRow >= 0 && chooseVcsFilterComboItem(combo, stagedRow));
        QTRY_VERIFY_WITH_TIMEOUT(!view.isBusy(), 10000);
        QCOMPARE(view.mode(), VcsView::Staged);
        QCOMPARE(files->topLevelItemCount(), 1);
        QVERIFY(direction->text().contains(QString::fromLatin1(originalHead.trimmed().left(12))));
        QVERIFY(direction->text().contains(QStringLiteral("暂存区")));
        QVERIFY(!direction->text().contains(QStringLiteral("工作副本")));
        const auto chooseFile = [&](QTreeWidgetItem *item) {
            if (!item || item->isHidden()) return false;
            files->scrollToItem(item, QAbstractItemView::EnsureVisible);
            const QRect rect = files->visualItemRect(item).intersected(files->viewport()->rect());
            if (rect.isEmpty() || files->itemAt(rect.center()) != item) return false;
            QTest::mouseClick(files->viewport(), Qt::LeftButton, Qt::NoModifier, rect.center());
            return files->currentItem() == item && item->isSelected() && compare->isEnabled();
        };
        auto *staleRow = files->topLevelItem(0);
        QVERIFY(staleRow);
        QCOMPARE(staleRow->text(0), QStringLiteral("删除"));
        QCOMPARE(staleRow->text(2), path);
        QVERIFY(chooseFile(staleRow));

        // Deliberate ordinary external Git-client actions occur only on
        // this fixture repository AFTER the real view loaded the D row.
        // The application must not replace them or use working-tree bytes.
        QByteArray expectedWorking, expectedIndex;
        if (mode == 1 || mode == 3) {
            expectedWorking = "working file recreated independently\n";
            QVERIFY(write(path, expectedWorking));
        }
        if (mode == 2 || mode == 3) {
            QVERIFY2(fixture.command({"restore", "--staged", "--", path}), qPrintable(fixture.error));
            expectedIndex = original;
        } else if (mode == 4 || mode == 5) {
            expectedIndex = mode == 4 ? QByteArray() : QByteArray("staged replacement bytes\n");
            QVERIFY(write(path, expectedIndex)); // even a zero-byte file has an actual Index0 entry
            QVERIFY2(fixture.command({"add", "--", path}), qPrintable(fixture.error));
            expectedWorking = expectedIndex;
            if (mode == 5) {
                expectedWorking = "later working bytes, not staged\n";
                QVERIFY(write(path, expectedWorking));
            }
        }
        const bool stale = mode >= 2;
        const bool replacement = mode >= 4;
        const bool workingExists = mode == 1 || mode == 3 || replacement;
        QByteArray cached, targetIndex;
        QVERIFY2(fixture.command({"diff", "--cached", "--name-status", "--", path}, &cached),
                 qPrintable(fixture.error));
        QVERIFY2(fixture.command({"ls-files", "--stage", "-z", "--", path}, &targetIndex),
                 qPrintable(fixture.error));
        if (!stale) {
            QCOMPARE(cached.trimmed(), QByteArray("D\t") + path.toUtf8());
            QVERIFY(targetIndex.isEmpty());
        } else {
            QCOMPARE(cached.trimmed(), replacement ? QByteArray("M\t") + path.toUtf8() : QByteArray());
            QVERIFY(targetIndex.contains(QByteArray(" 0\t") + path.toUtf8() + '\0'));
            QByteArray actualIndex;
            QVERIFY2(fixture.command({"show", QStringLiteral(":0:") + path}, &actualIndex), qPrintable(fixture.error));
            QCOMPARE(actualIndex, expectedIndex);
        }
        QCOMPARE(QFileInfo::exists(directory.filePath(path)), workingExists);
        if (workingExists) QCOMPARE(readFile(directory.filePath(path)), expectedWorking);
        QCOMPARE(readFile(directory.filePath(control)), controlBytes);

        // Snapshot the exact post-fixture repository before the user clicks
        // Compare. Fixture status itself may refresh index stat metadata,
        // so capture the physical index after all setup commands.
        QByteArray head, index, porcelain;
        QVERIFY2(fixture.command({"rev-parse", "HEAD"}, &head), qPrintable(fixture.error));
        QCOMPARE(head, originalHead);
        QVERIFY2(fixture.command({"ls-files", "--stage", "-z"}, &index), qPrintable(fixture.error));
        QVERIFY2(fixture.command({"status", "--porcelain=v1", "-z"}, &porcelain), qPrintable(fixture.error));
        QByteArray indexBytes = readFile(directory.filePath(".git/index"));
        const QByteArray configBytes = readFile(directory.filePath(".git/config"));
        QVERIFY(!indexBytes.isEmpty() && !configBytes.isEmpty());
        const auto verifyRepository = [&]() {
            // Check the physical index BEFORE invoking any more fixture Git.
            QCOMPARE(readFile(directory.filePath(".git/index")), indexBytes);
            QCOMPARE(readFile(directory.filePath(".git/config")), configBytes);
            QCOMPARE(QFileInfo::exists(directory.filePath(path)), workingExists);
            if (workingExists) QCOMPARE(readFile(directory.filePath(path)), expectedWorking);
            QCOMPARE(readFile(directory.filePath(control)), controlBytes);
            QByteArray after;
            QVERIFY2(fixture.command({"rev-parse", "HEAD"}, &after), qPrintable(fixture.error));
            QCOMPARE(after, head);
            QVERIFY2(fixture.command({"ls-files", "--stage", "-z"}, &after), qPrintable(fixture.error));
            QCOMPARE(after, index);
            QVERIFY2(fixture.command({"status", "--porcelain=v1", "-z"}, &after), qPrintable(fixture.error));
            QCOMPARE(after, porcelain);
            QVERIFY2(fixture.command({"diff", "--cached", "--name-status", "--", path}, &after),
                     qPrintable(fixture.error));
            QCOMPARE(after, cached);
            // Subsequent product actions are checked against the physical
            // index left by these deliberate fixture verification commands.
            indexBytes = readFile(directory.filePath(".git/index"));
        };

        // No view refresh has occurred. This is the original visible D
        // row and the actual bound button a user would now operate.
        QCOMPARE(files->topLevelItemCount(), 1);
        QVERIFY(files->currentItem() == staleRow && staleRow->isSelected() && !staleRow->isHidden());
        QCOMPARE(staleRow->text(0), QStringLiteral("删除"));
        QCOMPARE(staleRow->text(2), path);
        QVERIFY(compare->isEnabled() && !view.isBusy());
        QSignalSpy errors(&view, &VcsView::errorOccurred);
        QSignalSpy comparisons(&view, &VcsView::compareRequested);
        QTest::mouseClick(compare, Qt::LeftButton);
        QTRY_VERIFY_WITH_TIMEOUT(!view.isBusy() && (errors.count() || comparisons.count()), 10000);
        verifyRepository();
        if (QTest::currentTestFailed()) return;
        if (!comparisons.isEmpty()) {
            const auto observed = qvariant_cast<Comparison>(comparisons.first().at(0));
            QVERIFY(observed.lifetime);
            qInfo() << "Actual staged D selected snapshot" << "stale" << stale
                    << "left" << readFile(observed.leftPath)
                    << "right" << readFile(observed.rightPath) << "rightLabel" << observed.rightLabel;
        }
        if (!stale) {
            QCOMPARE(errors.count(), 0);
            QCOMPARE(comparisons.count(), 1);
            const auto snapshot = qvariant_cast<Comparison>(comparisons.first().at(0));
            QVERIFY(snapshot.lifetime);
            QCOMPARE(readFile(snapshot.leftPath), original);
            QCOMPARE(readFile(snapshot.rightPath), QByteArray());
            QVERIFY(snapshot.leftLabel.contains(QStringLiteral("HEAD")) && snapshot.leftLabel.endsWith(path));
            QVERIFY(snapshot.rightLabel.contains(QStringLiteral("已删除文件")) && snapshot.rightLabel.endsWith(path));
            QVERIFY(!snapshot.rightLabel.contains(QStringLiteral("工作副本")));
            return;
        }

        // The old behavior silently succeeds with a synthetic empty right
        // side here, even though real Git has a stage-0 entry. A valid
        // zero-byte entry is not the same as an absent index entry.
        QCOMPARE(comparisons.count(), 0);
        QCOMPARE(errors.count(), 1);
        const QString error = errors.first().at(0).toString();
        QVERIFY2(error.contains(QStringLiteral("暂存")) && error.contains(QStringLiteral("刷新")), qPrintable(error));
        QCOMPARE(statusLabel->text(), error);
        QVERIFY(files->currentItem() == staleRow && staleRow->isSelected());
        QCOMPARE(staleRow->text(0), QStringLiteral("删除"));

        // The ordinary explicit Refresh is the recovery boundary, not an
        // unrequested different-file comparison or an app index mutation.
        QVERIFY(refresh->isEnabled());
        QTest::mouseClick(refresh, Qt::LeftButton);
        QTRY_VERIFY_WITH_TIMEOUT(!view.isBusy(), 10000);
        QCOMPARE(view.mode(), VcsView::Staged);
        QCOMPARE(comparisons.count(), 0);
        QCOMPARE(files->topLevelItemCount(), replacement ? 1 : 0);
        if (!replacement) {
            QVERIFY(!compare->isEnabled());
        } else {
            auto *actual = files->topLevelItem(0);
            QVERIFY(actual);
            QCOMPARE(actual->text(0), QStringLiteral("修改"));
            QCOMPARE(actual->text(2), path);
            QVERIFY(chooseFile(actual));
            QTest::mouseClick(compare, Qt::LeftButton);
            QTRY_COMPARE_WITH_TIMEOUT(comparisons.count(), 1, 10000);
            QTRY_VERIFY_WITH_TIMEOUT(!view.isBusy(), 10000);
            const auto snapshot = qvariant_cast<Comparison>(comparisons.first().at(0));
            QVERIFY(snapshot.lifetime);
            QCOMPARE(readFile(snapshot.leftPath), original);
            QCOMPARE(readFile(snapshot.rightPath), expectedIndex);
            QVERIFY(snapshot.leftLabel.contains(QStringLiteral("HEAD")) && snapshot.leftLabel.endsWith(path));
            QVERIFY(snapshot.rightLabel.contains(QStringLiteral("暂存区")) && snapshot.rightLabel.endsWith(path));
            QVERIFY(!snapshot.rightLabel.contains(QStringLiteral("已删除文件")));
            QVERIFY(!snapshot.rightLabel.contains(QStringLiteral("工作副本")));
        }
        QCOMPARE(errors.count(), 1);
        verifyRepository();
    }


    void workingTreeDeletionRequiresCurrentAbsence_data()
    {
        QTest::addColumn<bool>("againstIndex");
        QTest::addColumn<int>("scenario");
        QTest::newRow("head-still-absent") << false << 0;
        QTest::newRow("head-restored-original") << false << 1;
        QTest::newRow("head-recreated-different") << false << 2;
        QTest::newRow("head-recreated-zero-byte") << false << 3;
        QTest::newRow("head-replaced-by-directory") << false << 4;
        QTest::newRow("index-still-absent") << true << 0;
        QTest::newRow("index-restored-original") << true << 1;
        QTest::newRow("index-recreated-different") << true << 2;
        QTest::newRow("index-recreated-zero-byte") << true << 3;
        QTest::newRow("index-replaced-by-directory") << true << 4;
    }

    void workingTreeDeletionRequiresCurrentAbsence()
    {
        QFETCH(bool, againstIndex);
        QFETCH(int, scenario);
        const QString git = QStandardPaths::findExecutable(QStringLiteral("git"));
        QVERIFY2(!git.isEmpty(), "Real Git required for stale working-tree deletion fixture");
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        ViewGitFixture fixture(git, directory.path());
        QVERIFY2(fixture.init(), qPrintable(fixture.error));
        QVERIFY(QDir(directory.path()).mkdir("scope"));
        const QString path = QStringLiteral("scope/deleted.txt");
        const QString control = QStringLiteral("scope/unchanged.txt");
        const QByteArray committed("committed baseline\n");
        const QByteArray staged("distinct index baseline\n");
        const QByteArray original = againstIndex ? staged : committed;
        const QByteArray controlBytes("unrelated exact fixture bytes\n");
        const auto write = [&](const QString &name, const QByteArray &bytes) {
            QFile file(directory.filePath(name));
            return file.open(QIODevice::WriteOnly | QIODevice::Truncate) && file.write(bytes) == bytes.size();
        };
        QVERIFY(write(path, committed));
        QVERIFY(write(control, controlBytes));
        QVERIFY2(fixture.command({"add", "--", path, control}), qPrintable(fixture.error));
        QVERIFY2(fixture.command({"commit", "-q", "-m", "Baseline"}), qPrintable(fixture.error));
        if (againstIndex) {
            QVERIFY(write(path, staged));
            QVERIFY2(fixture.command({"add", "--", path}), qPrintable(fixture.error));
        }
        QVERIFY(QFile::remove(directory.filePath(path)));
        const QStringList diffArguments = againstIndex
            ? QStringList{"diff", "--name-status", "--", path}
            : QStringList{"diff", "--name-status", "HEAD", "--", path};
        QByteArray initialDiff, originalHead, initialIndex, initialIndexContent;
        QVERIFY2(fixture.command(diffArguments, &initialDiff), qPrintable(fixture.error));
        QCOMPARE(initialDiff.trimmed(), QByteArray("D\t") + path.toUtf8());
        QVERIFY2(fixture.command({"rev-parse", "HEAD"}, &originalHead), qPrintable(fixture.error));
        QVERIFY(!originalHead.trimmed().isEmpty());
        QVERIFY2(fixture.command({"ls-files", "--stage", "-z"}, &initialIndex), qPrintable(fixture.error));
        QVERIFY2(fixture.command({"show", QStringLiteral(":0:") + path}, &initialIndexContent), qPrintable(fixture.error));
        QCOMPARE(initialIndexContent, original);
        QVERIFY(!QFileInfo::exists(directory.filePath(path)));

        VcsView view(directory.filePath("scope"));
        view.resize(1050, 650);
        view.show();
        view.activateWindow();
        QVERIFY(QTest::qWaitForWindowActive(&view));
        auto *combo = view.findChild<QComboBox *>("vcsMode");
        auto *files = view.findChild<QTreeWidget *>("vcsChanges");
        auto *compare = view.findChild<QPushButton *>("vcsCompare");
        auto *refresh = view.findChild<QPushButton *>("vcsRefresh");
        auto *direction = view.findChild<QLabel *>("vcsDirection");
        auto *statusLabel = view.findChild<QLabel *>("vcsStatus");
        QVERIFY(combo && files && compare && refresh && direction && statusLabel);
        QTRY_VERIFY_WITH_TIMEOUT(!view.isBusy(), 10000);
        if (againstIndex) {
            QVERIFY(chooseVcsFilterComboItem(combo, int(VcsView::Index)));
            QTRY_VERIFY_WITH_TIMEOUT(!view.isBusy(), 10000);
        }
        const auto expectedMode = againstIndex ? VcsView::Index : VcsView::Head;
        QCOMPARE(view.mode(), expectedMode);
        QCOMPARE(files->topLevelItemCount(), 1);
        const QString sourceName = againstIndex ? QStringLiteral("暂存区") : QStringLiteral("HEAD");
        QVERIFY(direction->text().contains(sourceName));
        QVERIFY(direction->text().contains(QStringLiteral("工作副本")));
        const auto chooseFile = [&](QTreeWidgetItem *item) {
            if (!item || item->isHidden()) return false;
            files->scrollToItem(item, QAbstractItemView::EnsureVisible);
            const QRect rect = files->visualItemRect(item).intersected(files->viewport()->rect());
            if (rect.isEmpty() || files->itemAt(rect.center()) != item) return false;
            QTest::mouseClick(files->viewport(), Qt::LeftButton, Qt::NoModifier, rect.center());
            return files->currentItem() == item && item->isSelected() && compare->isEnabled();
        };
        auto *staleRow = files->topLevelItem(0);
        QVERIFY(staleRow);
        QCOMPARE(staleRow->text(0), QStringLiteral("删除"));
        QCOMPARE(staleRow->text(2), path);
        QVERIFY(chooseFile(staleRow));

        // Deliberate independent worktree edit AFTER the actual D row
        // loaded. A real empty file is present, unlike a deleted file.
        QByteArray expectedWorking;
        bool workingFile = scenario >= 1 && scenario <= 3;
        bool workingDirectory = scenario == 4;
        if (scenario == 1) expectedWorking = original;
        if (scenario == 2) expectedWorking = "recreated replacement bytes\n";
        if (workingFile) QVERIFY(write(path, expectedWorking));
        if (workingDirectory) QVERIFY(QDir(directory.path()).mkdir(path));

        QByteArray actualDiff, head, index, porcelain;
        QVERIFY2(fixture.command(diffArguments, &actualDiff), qPrintable(fixture.error));
        const QByteArray expectedDiff = scenario == 1 ? QByteArray()
            : (workingFile ? QByteArray("M\t") : QByteArray("D\t")) + path.toUtf8();
        QCOMPARE(actualDiff.trimmed(), expectedDiff);
        QVERIFY2(fixture.command({"rev-parse", "HEAD"}, &head), qPrintable(fixture.error));
        QCOMPARE(head, originalHead);
        QVERIFY2(fixture.command({"ls-files", "--stage", "-z"}, &index), qPrintable(fixture.error));
        QCOMPARE(index, initialIndex);
        QVERIFY2(fixture.command({"status", "--porcelain=v1", "-z"}, &porcelain), qPrintable(fixture.error));
        QByteArray indexBytes = readFile(directory.filePath(".git/index"));
        const QByteArray configBytes = readFile(directory.filePath(".git/config"));
        QVERIFY(!indexBytes.isEmpty() && !configBytes.isEmpty());
        QByteArray expectedStatus = porcelain;
        const auto verifyRepository = [&]() {
            // Verify physical index/config BEFORE running any additional
            // fixture Git command, which can itself refresh stat metadata.
            QCOMPARE(readFile(directory.filePath(".git/index")), indexBytes);
            QCOMPARE(readFile(directory.filePath(".git/config")), configBytes);
            const QFileInfo current(directory.filePath(path));
            QCOMPARE(current.exists(), workingFile || workingDirectory);
            QCOMPARE(current.isFile(), workingFile);
            QCOMPARE(current.isDir(), workingDirectory);
            if (workingFile) QCOMPARE(readFile(directory.filePath(path)), expectedWorking);
            if (workingDirectory) QVERIFY(QDir(directory.filePath(path)).entryList(QDir::AllEntries | QDir::NoDotAndDotDot).isEmpty());
            QCOMPARE(readFile(directory.filePath(control)), controlBytes);
            QByteArray after;
            QVERIFY2(fixture.command({"rev-parse", "HEAD"}, &after), qPrintable(fixture.error));
            QCOMPARE(after, head);
            QVERIFY2(fixture.command({"ls-files", "--stage", "-z"}, &after), qPrintable(fixture.error));
            QCOMPARE(after, index);
            QVERIFY2(fixture.command({"status", "--porcelain=v1", "-z"}, &after), qPrintable(fixture.error));
            QCOMPARE(after, expectedStatus);
            indexBytes = readFile(directory.filePath(".git/index"));
        };
        // The visible list is still the actual original D result, not a
        // backend fabricated row. No refresh has been requested.
        QCOMPARE(files->topLevelItemCount(), 1);
        QVERIFY(files->topLevelItem(0) == staleRow && files->currentItem() == staleRow);
        QVERIFY(staleRow->isSelected() && !staleRow->isHidden() && compare->isEnabled());
        QCOMPARE(staleRow->text(0), QStringLiteral("删除"));
        QCOMPARE(staleRow->text(2), path);
        QSignalSpy errors(&view, &VcsView::errorOccurred);
        QSignalSpy comparisons(&view, &VcsView::compareRequested);
        QTest::mouseClick(compare, Qt::LeftButton);
        QTRY_VERIFY_WITH_TIMEOUT(!view.isBusy() && (errors.count() || comparisons.count()), 10000);
        verifyRepository();
        if (QTest::currentTestFailed()) return;
        if (!comparisons.isEmpty()) {
            const auto observed = qvariant_cast<Comparison>(comparisons.first().at(0));
            QVERIFY(observed.lifetime);
            qInfo() << "Actual worktree D selected snapshot"
                    << "index left" << againstIndex << "scenario" << scenario
                    << "actual worktree file" << workingFile << "directory" << workingDirectory
                    << "left" << readFile(observed.leftPath)
                    << "right" << readFile(observed.rightPath) << "rightLabel" << observed.rightLabel;
        }
        const auto verifySnapshot = [&](const QByteArray &rightBytes, bool deleted) {
            QCOMPARE(comparisons.count(), 1);
            const auto snapshot = qvariant_cast<Comparison>(comparisons.first().at(0));
            QVERIFY(snapshot.lifetime);
            QVERIFY(snapshot.leftPath != snapshot.rightPath);
            QVERIFY(snapshot.leftPath != directory.filePath(path) && snapshot.rightPath != directory.filePath(path));
            QCOMPARE(readFile(snapshot.leftPath), original);
            QCOMPARE(readFile(snapshot.rightPath), rightBytes);
            QVERIFY(snapshot.leftLabel.contains(sourceName) && snapshot.leftLabel.endsWith(path));
            QVERIFY(snapshot.rightLabel.endsWith(path));
            if (deleted) QVERIFY(snapshot.rightLabel.contains(QStringLiteral("已删除文件")));
            else {
                QVERIFY(snapshot.rightLabel.contains(QStringLiteral("工作副本")));
                QVERIFY(!snapshot.rightLabel.contains(QStringLiteral("已删除文件")));
            }
            const QFile::Permissions writeBits = QFile::WriteOwner | QFile::WriteGroup | QFile::WriteOther;
            QVERIFY(!(QFileInfo(snapshot.leftPath).permissions() & writeBits));
            QVERIFY(!(QFileInfo(snapshot.rightPath).permissions() & writeBits));
        };
        if (scenario == 0) {
            QCOMPARE(errors.count(), 0);
            verifySnapshot({}, true);
            return;
        }

        // A real present file (including zero bytes) or non-file directory
        // must not silently become a synthetic "deleted" right snapshot.
        QCOMPARE(comparisons.count(), 0);
        QCOMPARE(errors.count(), 1);
        const QString error = errors.first().at(0).toString();
        if (workingDirectory) QVERIFY2(error.contains(QStringLiteral("不是普通文件")), qPrintable(error));
        else QVERIFY2(error.contains(QStringLiteral("工作副本")) && error.contains(QStringLiteral("刷新")), qPrintable(error));
        QCOMPARE(statusLabel->text(), error);
        QCOMPARE(files->topLevelItemCount(), 1);
        QVERIFY(files->topLevelItem(0) == staleRow && files->currentItem() == staleRow);
        QVERIFY(staleRow->isSelected() && !staleRow->isHidden());
        QCOMPARE(staleRow->text(0), QStringLiteral("删除"));
        QCOMPARE(staleRow->text(2), path);

        if (workingDirectory) {
            // Remove only this empty synthetic fixture directory. Real
            // absence is again valid on a subsequent deliberate refresh.
            QVERIFY(QDir(directory.path()).rmdir(path));
            workingDirectory = false;
            QVERIFY2(fixture.command({"status", "--porcelain=v1", "-z"}, &expectedStatus), qPrintable(fixture.error));
            indexBytes = readFile(directory.filePath(".git/index"));
        }
        QVERIFY(refresh->isEnabled());
        QTest::mouseClick(refresh, Qt::LeftButton);
        QTRY_VERIFY_WITH_TIMEOUT(!view.isBusy(), 10000);
        QCOMPARE(view.mode(), expectedMode);
        QCOMPARE(comparisons.count(), 0);
        QCOMPARE(errors.count(), 1);
        verifyRepository();
        if (QTest::currentTestFailed()) return;
        QCOMPARE(files->topLevelItemCount(), scenario == 1 ? 0 : 1);
        if (scenario == 1) {
            QVERIFY(!compare->isEnabled());
            return;
        }
        auto *actual = files->topLevelItem(0);
        QVERIFY(actual);
        QCOMPARE(actual->text(0), scenario == 4 ? QStringLiteral("删除") : QStringLiteral("修改"));
        QCOMPARE(actual->text(2), path);
        QVERIFY(chooseFile(actual));
        QTest::mouseClick(compare, Qt::LeftButton);
        QTRY_COMPARE_WITH_TIMEOUT(comparisons.count(), 1, 10000);
        QTRY_VERIFY_WITH_TIMEOUT(!view.isBusy(), 10000);
        QCOMPARE(errors.count(), 1);
        verifySnapshot(expectedWorking, scenario == 4);
        verifyRepository();
    }

    void stagedModeRejectsRealUnmergedIndex()
    {
        const QString git = QStandardPaths::findExecutable(QStringLiteral("git"));
        QVERIFY2(!git.isEmpty(), "Real Git required for conflict fixture");
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        ViewGitFixture fixture(git, directory.path());
        QVERIFY2(fixture.init(), qPrintable(fixture.error));
        const QString base = fixture.commit("base line\n", "base");
        QVERIFY2(!base.isEmpty(), qPrintable(fixture.error));
        QVERIFY2(fixture.command({"checkout", "-q", "-b", "ours"}), qPrintable(fixture.error));
        const QString ours = fixture.commit("our line\n", "ours");
        QVERIFY2(!ours.isEmpty(), qPrintable(fixture.error));
        QVERIFY2(fixture.command({"checkout", "-q", "-b", "theirs", base}), qPrintable(fixture.error));
        QVERIFY2(!fixture.commit("their line\n", "theirs").isEmpty(), qPrintable(fixture.error));
        QVERIFY2(fixture.command({"checkout", "-q", "ours"}), qPrintable(fixture.error));
        // An ordinary conflicting local merge; the fixture's expected nonzero
        // exit is validated by actual unmerged stage records, not assumed.
        QVERIFY(!fixture.command({"merge", "--no-edit", "theirs"}));
        QByteArray unmerged, head, index, status;
        QVERIFY2(fixture.command({"ls-files", "-u", "-z"}, &unmerged), qPrintable(fixture.error));
        QVERIFY(!unmerged.isEmpty());
        QVERIFY2(fixture.command({"rev-parse", "HEAD"}, &head), qPrintable(fixture.error));
        QVERIFY2(fixture.command({"ls-files", "--stage", "-z"}, &index), qPrintable(fixture.error));
        QVERIFY2(fixture.command({"status", "--porcelain=v1", "-z"}, &status), qPrintable(fixture.error));
        const QByteArray working = readFile(directory.filePath("file.txt"));
        QVERIFY(working.contains("<<<<<<<"));

        VcsView view(directory.path());
        view.setMode(VcsView::Index);
        view.resize(1000, 600);
        view.show();
        view.activateWindow();
        QVERIFY(QTest::qWaitForWindowActive(&view));
        auto *combo = view.findChild<QComboBox *>("vcsMode");
        auto *files = view.findChild<QTreeWidget *>("vcsChanges");
        auto *compare = view.findChild<QPushButton *>("vcsCompare");
        auto *statusLabel = view.findChild<QLabel *>("vcsStatus");
        QVERIFY(combo && files && compare && statusLabel);
        QTRY_COMPARE_WITH_TIMEOUT(files->topLevelItemCount(), 1, 10000);
        QTRY_VERIFY_WITH_TIMEOUT(!view.isBusy(), 10000);
        QCOMPARE(files->topLevelItem(0)->text(2), QString("file.txt"));
        const int staged = combo->findText(QStringLiteral("审阅已暂存变更（HEAD → 暂存区）"), Qt::MatchExactly);
        QVERIFY2(staged >= 0, "Missing real staged mode for unmerged index");
        QVERIFY(chooseVcsFilterComboItem(combo, staged));
        QTRY_VERIFY_WITH_TIMEOUT(!view.isBusy(), 10000);
        QCOMPARE(files->topLevelItemCount(), 1);
        QCOMPARE(files->topLevelItem(0)->text(2), QString("file.txt"));
        QCOMPARE(files->topLevelItem(0)->text(0), QStringLiteral("冲突"));
        QVERIFY(compare->isEnabled());
        QSignalSpy errors(&view, &VcsView::errorOccurred);
        QSignalSpy comparisons(&view, &VcsView::compareRequested);
        QTest::mouseClick(compare, Qt::LeftButton);
        QTRY_COMPARE(errors.size(), 1);
        QCOMPARE(comparisons.size(), 0);
        QVERIFY(statusLabel->text().contains(QStringLiteral("冲突")));
        QVERIFY(statusLabel->text().contains(QStringLiteral("stage 0")));
        QCOMPARE(readFile(directory.filePath("file.txt")), working);
        QByteArray after;
        QVERIFY2(fixture.command({"rev-parse", "HEAD"}, &after), qPrintable(fixture.error));
        QCOMPARE(after, head);
        QVERIFY2(fixture.command({"ls-files", "--stage", "-z"}, &after), qPrintable(fixture.error));
        QCOMPARE(after, index);
        QVERIFY2(fixture.command({"status", "--porcelain=v1", "-z"}, &after), qPrintable(fixture.error));
        QCOMPARE(after, status);
    }

    void historyCommitSelectionsUseExactRevisionDrafts_data()
    {
        QTest::addColumn<int>("mode");
        QTest::newRow("nonadjacent-history-commits-old-to-new") << 0;
        QTest::newRow("explicit-reverse-side-selection-not-chronological-sort") << 1;
        QTest::newRow("same-selected-commit-direct-empty-result") << 2;
        QTest::newRow("unapplied-path-draft-mismatch-and-recovery") << 3;
        QTest::newRow("existing-parent-history-and-manual-direct-control") << 4;
    }

    void historyCommitSelectionsUseExactRevisionDrafts()
    {
        QFETCH(int, mode);
        const QString git = QStandardPaths::findExecutable(QStringLiteral("git"));
        if (git.isEmpty()) QSKIP("Real Git fixture skipped: git executable unavailable");
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        ViewGitFixture fixture(git, directory.path());
        QVERIFY2(fixture.init(), qPrintable(fixture.error));
        QVERIFY(QDir(directory.path()).mkdir("scope"));
        QVERIFY(QDir(directory.path()).mkdir("outside"));
        const QString file = QStringLiteral("scope/report.txt");
        const QString outside = QStringLiteral("outside/other.txt");
        const QByteArray oldBytes("older endpoint bytes\n"), middleBytes("middle parent bytes\n"),
            newBytes("newer endpoint bytes\n");
        const auto write = [&](const QString &name, const QByteArray &bytes) {
            QFile output(directory.filePath(name));
            return output.open(QIODevice::WriteOnly | QIODevice::Truncate) && output.write(bytes) == bytes.size();
        };
        const auto makeCommit = [&](const QByteArray &bytes, const QByteArray &outsideBytes, const QString &message) {
            QByteArray head;
            if (!write(file, bytes) || !write(outside, outsideBytes)
                || !fixture.command({"add", "--", file, outside})
                || !fixture.command({"commit", "-q", "-m", message})
                || !fixture.command({"rev-parse", "HEAD"}, &head)) return QString();
            return QString::fromLatin1(head).trimmed();
        };
        const QString a = makeCommit(oldBytes, "outside old\n", QStringLiteral("Older revision"));
        QVERIFY2(!a.isEmpty(), qPrintable(fixture.error));
        const QString b = makeCommit(middleBytes, "outside middle\n", QStringLiteral("Middle parent"));
        QVERIFY2(!b.isEmpty() && b != a, qPrintable(fixture.error));
        const QString c = makeCommit(newBytes, "outside new\n", QStringLiteral("Newer revision"));
        QVERIFY2(!c.isEmpty() && c != a && c != b, qPrintable(fixture.error));
        const QByteArray working("working tree not a selected revision\n");
        QVERIFY(write(file, working));
        QByteArray head, refs, index, porcelain, remote;
        QVERIFY2(fixture.command({"rev-parse", "HEAD"}, &head), qPrintable(fixture.error));
        QVERIFY2(fixture.command({"show-ref"}, &refs), qPrintable(fixture.error));
        QVERIFY2(fixture.command({"ls-files", "--stage", "-z"}, &index), qPrintable(fixture.error));
        QVERIFY2(fixture.command({"status", "--porcelain=v1", "-z"}, &porcelain), qPrintable(fixture.error));
        QVERIFY2(fixture.command({"remote"}, &remote), qPrintable(fixture.error));
        QVERIFY(remote.trimmed().isEmpty());
        const QByteArray headBytes = readFile(directory.filePath(".git/HEAD"));
        const QByteArray indexBytes = readFile(directory.filePath(".git/index"));
        const QByteArray configBytes = readFile(directory.filePath(".git/config"));
        QVERIFY(!headBytes.isEmpty() && !indexBytes.isEmpty() && !configBytes.isEmpty());
        const auto unchanged = [&] {
            QByteArray after;
            return readFile(directory.filePath(file)) == working
                && readFile(directory.filePath(outside)) == QByteArray("outside new\n")
                && readFile(directory.filePath(".git/HEAD")) == headBytes
                && readFile(directory.filePath(".git/index")) == indexBytes
                && readFile(directory.filePath(".git/config")) == configBytes
                && fixture.command({"rev-parse", "HEAD"}, &after) && after == head
                && fixture.command({"show-ref"}, &after) && after == refs
                && fixture.command({"ls-files", "--stage", "-z"}, &after) && after == index
                && fixture.command({"status", "--porcelain=v1", "-z"}, &after) && after == porcelain;
        };

        const QString requestedPath = directory.filePath("scope");
        VcsView view(requestedPath);
        view.setMode(VcsView::History);
        view.resize(1250, 750);
        view.show();
        view.activateWindow();
        QVERIFY(QTest::qWaitForWindowActive(&view));
        auto *history = view.findChild<QTreeWidget *>("vcsCommits");
        auto *files = view.findChild<QTreeWidget *>("vcsChanges");
        auto *details = view.findChild<QPlainTextEdit *>("vcsCommitDetails");
        auto *direction = view.findChild<QLabel *>("vcsDirection");
        auto *compare = view.findChild<QPushButton *>("vcsCompare");
        auto *refresh = view.findChild<QPushButton *>("vcsRefresh");
        auto *left = view.findChild<QLineEdit *>("vcsLeftRevision");
        auto *right = view.findChild<QLineEdit *>("vcsRightRevision");
        auto *path = view.findChild<QLineEdit *>("vcsPath");
        auto *modeCombo = view.findChild<QComboBox *>("vcsMode");
        QVERIFY(history && files && details && direction && compare && refresh && left && right && path && modeCombo);
        QTRY_COMPARE_WITH_TIMEOUT(history->topLevelItemCount(), 3, 10000);
        QTRY_VERIFY_WITH_TIMEOUT(!view.isBusy(), 10000);
        QVERIFY(chooseHistoryCommit(history, c));
        QTRY_VERIFY_WITH_TIMEOUT(!view.isBusy(), 10000);
        QCOMPARE(files->topLevelItemCount(), 1);
        QCOMPARE(files->topLevelItem(0)->text(2), file);
        QVERIFY(details->toPlainText().contains(c) && direction->text().contains(b.left(12)));
        QSignalSpy comparisons(&view, &VcsView::compareRequested);
        QSignalSpy errors(&view, &VcsView::errorOccurred);
        // Existing actual native single-commit / first-parent workflow must
        // continue to work before any new two-revision control is exercised.
        QVERIFY(compare->isEnabled());
        QTest::mouseClick(compare, Qt::LeftButton);
        QTRY_COMPARE_WITH_TIMEOUT(comparisons.size(), 1, 10000);
        QTRY_VERIFY_WITH_TIMEOUT(!view.isBusy(), 10000);
        const auto parent = qvariant_cast<Comparison>(comparisons.first().at(0));
        QVERIFY(parent.lifetime);
        QCOMPARE(readFile(parent.leftPath), middleBytes);
        QCOMPARE(readFile(parent.rightPath), newBytes);
        QVERIFY(parent.leftLabel.contains(b.left(12)) && parent.rightLabel.contains(c.left(12)));
        QVERIFY(unchanged());

        QString wantedLeft, wantedRight;
        if (mode == 4) {
            // Existing manual entry / direct-revision comparison control.
            QVERIFY(chooseVcsFilterComboItem(modeCombo, int(VcsView::Revisions)));
            QTRY_VERIFY(!view.isBusy());
            wantedLeft = a;
            wantedRight = c;
            QVERIFY(typeVcsDraftField(left, wantedLeft) && typeVcsDraftField(right, wantedRight));
            QTest::mouseClick(refresh, Qt::LeftButton);
        } else {
            auto *useLeft = view.findChild<QPushButton *>("vcsHistoryUseLeftRevision");
            auto *useRight = view.findChild<QPushButton *>("vcsHistoryUseRightRevision");
            auto *compareDraft = view.findChild<QPushButton *>("vcsHistoryCompareRevisions");
            auto *summary = view.findChild<QLabel *>("vcsHistoryRevisionDraftSummary");
            QVERIFY2(useLeft && useRight && compareDraft && summary && useLeft->isVisible() && useRight->isVisible()
                     && compareDraft->isVisible() && summary->isVisible(),
                     "Missing actual History use-left/use-right and explicit compare draft controls");
            QVERIFY(historyDraftSummaryShows(summary, left->text(), right->text()));
            wantedLeft = mode == 1 ? c : mode == 2 ? b : a;
            wantedRight = mode == 1 ? a : mode == 2 ? b : c;
            const QString initialRight = right->text();
            QVERIFY(chooseHistoryCommit(history, wantedLeft));
            QTRY_VERIFY(!view.isBusy());
            QCOMPARE(files->topLevelItemCount(), 1);
            QVERIFY(details->toPlainText().contains(wantedLeft) && useLeft->isEnabled());
            const auto *leftHistorySelection = history->currentItem();
            const auto *leftParentRow = files->currentItem();
            const QString leftParentDirection = direction->text();
            const QString leftParentDetails = details->toPlainText();
            QTest::mouseClick(useLeft, Qt::LeftButton);
            QVERIFY(!view.isBusy() && view.mode() == VcsView::History);
            QCOMPARE(left->text(), wantedLeft);
            QCOMPARE(right->text(), initialRight);
            QVERIFY(historyDraftSummaryShows(summary, wantedLeft, initialRight));
            QVERIFY(history->currentItem() == leftHistorySelection && leftHistorySelection->isSelected()
                     && files->currentItem() == leftParentRow);
            QCOMPARE(direction->text(), leftParentDirection);
            QCOMPARE(details->toPlainText(), leftParentDetails);
            QCOMPARE(comparisons.size(), 1);

            if (mode == 3) {
                // A different existing directory inside the same repository
                // is still a different *unapplied* path scope.
                QVERIFY(typeVcsDraftField(path, directory.filePath("outside")));
                QVERIFY(!view.isBusy() && view.mode() == VcsView::History);
                QVERIFY(!useLeft->isEnabled() && !useRight->isEnabled() && !compareDraft->isEnabled());
                QVERIFY(history->currentItem() == leftHistorySelection && files->currentItem() == leftParentRow);
                QCOMPARE(left->text(), wantedLeft);
                QCOMPARE(right->text(), initialRight);
                QCOMPARE(direction->text(), leftParentDirection);
                QCOMPARE(details->toPlainText(), leftParentDetails);
                QCOMPARE(comparisons.size(), 1);
                QVERIFY(typeVcsDraftField(path, requestedPath));
                QVERIFY(useLeft->isEnabled() && useRight->isEnabled());
                QCOMPARE(left->text(), wantedLeft);
                QCOMPARE(right->text(), initialRight);
            }
            QVERIFY(chooseHistoryCommit(history, wantedRight));
            QTRY_VERIFY(!view.isBusy());
            QCOMPARE(files->topLevelItemCount(), 1);
            QVERIFY(details->toPlainText().contains(wantedRight) && useRight->isEnabled());
            auto *rightHistorySelection = history->currentItem();
            auto *rightParentRow = files->currentItem();
            const QString rightParentDirection = direction->text();
            const QString rightParentDetails = details->toPlainText();
            QTest::mouseClick(useRight, Qt::LeftButton);
            QVERIFY(!view.isBusy() && view.mode() == VcsView::History);
            QCOMPARE(left->text(), wantedLeft);
            QCOMPARE(right->text(), wantedRight);
            QVERIFY(historyDraftSummaryShows(summary, wantedLeft, wantedRight));
            QVERIFY(history->currentItem() == rightHistorySelection && rightHistorySelection->isSelected()
                     && files->currentItem() == rightParentRow);
            QCOMPARE(direction->text(), rightParentDirection);
            QCOMPARE(details->toPlainText(), rightParentDetails);
            QCOMPARE(comparisons.size(), 1);
            QCOMPARE(path->text(), requestedPath);
            QVERIFY(compareDraft->isEnabled());
            QTest::mouseClick(compareDraft, Qt::LeftButton);
            QCOMPARE(view.mode(), VcsView::Revisions);
        }
        QTRY_VERIFY_WITH_TIMEOUT(!view.isBusy(), 10000);
        QCOMPARE(view.mode(), VcsView::Revisions);
        QCOMPARE(left->text(), wantedLeft);
        QCOMPARE(right->text(), wantedRight);
        QCOMPARE(path->text(), requestedPath);
        QVERIFY(direction->text().contains(wantedLeft) && direction->text().contains(wantedRight));
        if (mode == 2) {
            QCOMPARE(files->topLevelItemCount(), 0);
            QVERIFY(!compare->isEnabled());
            QCOMPARE(comparisons.size(), 1);
        } else {
            QCOMPARE(files->topLevelItemCount(), 1);
            QCOMPARE(files->topLevelItem(0)->text(2), file);
            QVERIFY(compare->isEnabled());
            QTest::mouseClick(compare, Qt::LeftButton);
            QTRY_COMPARE_WITH_TIMEOUT(comparisons.size(), 2, 10000);
            QTRY_VERIFY_WITH_TIMEOUT(!view.isBusy(), 10000);
            const auto snapshot = qvariant_cast<Comparison>(comparisons.last().at(0));
            QVERIFY(snapshot.lifetime);
            QCOMPARE(readFile(snapshot.leftPath), mode == 1 ? newBytes : oldBytes);
            QCOMPARE(readFile(snapshot.rightPath), mode == 1 ? oldBytes : newBytes);
            QVERIFY(snapshot.leftLabel.contains(wantedLeft.left(12)) && snapshot.rightLabel.contains(wantedRight.left(12)));
            QVERIFY(snapshot.leftLabel.endsWith(file) && snapshot.rightLabel.endsWith(file));
        }
        QCOMPARE(errors.size(), 0);
        QVERIFY(unchanged());
    }

    void historyRevisionDraftPicksDoNotQueryOrUseStaleRows_data()
    {
        QTest::addColumn<int>("mode");
        QTest::newRow("manual-drafts-and-applied-history-filters-retained") << 0;
        QTest::newRow("parent-diff-in-flight-disables-history-picks") << 1;
        QTest::newRow("pagination-retains-picked-side-and-exact-later-id") << 2;
    }

    void historyRevisionDraftPicksDoNotQueryOrUseStaleRows()
    {
        QFETCH(int, mode);
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        auto backend = QSharedPointer<FakeBackend>::create();
        backend->setRoot(directory.path());
        backend->setChanges({change("M", "file.txt")});
        const QString first(40, 'a'), second(40, 'b'), third(40, 'c');
        QVector<Commit> entries;
        if (mode == 2) {
            for (int i = 0; i < 105; ++i) {
                const QString id = QStringLiteral("%1").arg(i + 1, 40, 16, QLatin1Char('0'));
                entries.append(commit(id, {QString(40, 'f')}));
            }
        } else {
            auto newest = commit(first, {second});
            newest.author = QStringLiteral("Bob");
            auto middle = commit(second, {third});
            middle.author = QStringLiteral("Alice");
            auto oldest = commit(third);
            oldest.author = QStringLiteral("Alice");
            entries = {newest, middle, oldest};
        }
        backend->setCommits(entries);
        VcsView view(directory.path(), backend);
        view.setMode(mode == 0 ? VcsView::Revisions : VcsView::History);
        view.resize(1250, 750);
        view.show();
        view.activateWindow();
        QVERIFY(QTest::qWaitForWindowActive(&view));
        auto *history = view.findChild<QTreeWidget *>("vcsCommits");
        auto *files = view.findChild<QTreeWidget *>("vcsChanges");
        auto *details = view.findChild<QPlainTextEdit *>("vcsCommitDetails");
        auto *direction = view.findChild<QLabel *>("vcsDirection");
        auto *left = view.findChild<QLineEdit *>("vcsLeftRevision");
        auto *right = view.findChild<QLineEdit *>("vcsRightRevision");
        auto *path = view.findChild<QLineEdit *>("vcsPath");
        auto *combo = view.findChild<QComboBox *>("vcsMode");
        auto *author = view.findChild<QLineEdit *>("vcsHistoryAuthorFilter");
        auto *apply = view.findChild<QPushButton *>("vcsApplyHistoryFilters");
        auto *more = view.findChild<QPushButton *>("vcsLoadMore");
        QVERIFY(history && files && details && direction && left && right && path && combo && author && apply && more);
        QTRY_VERIFY(!view.isBusy());
        if (mode == 0) {
            QVERIFY(typeVcsDraftField(left, QStringLiteral("manual-left-draft")));
            QVERIFY(typeVcsDraftField(right, QStringLiteral("manual-right-draft")));
            QVERIFY(chooseVcsFilterComboItem(combo, int(VcsView::History)));
        }
        QTRY_COMPARE(history->topLevelItemCount(), mode == 2 ? 100 : 3);
        QTRY_VERIFY(!view.isBusy());
        QCOMPARE(files->topLevelItemCount(), 1);
        auto *useLeft = view.findChild<QPushButton *>("vcsHistoryUseLeftRevision");
        auto *useRight = view.findChild<QPushButton *>("vcsHistoryUseRightRevision");
        auto *compareDraft = view.findChild<QPushButton *>("vcsHistoryCompareRevisions");
        auto *summary = view.findChild<QLabel *>("vcsHistoryRevisionDraftSummary");
        QVERIFY2(useLeft && useRight && compareDraft && summary && useLeft->isVisible() && useRight->isVisible()
                 && compareDraft->isVisible() && summary->isVisible(),
                 "Missing actual History revision draft pick controls");
        QVERIFY(historyDraftSummaryShows(summary, left->text(), right->text()));
        QSignalSpy comparisons(&view, &VcsView::compareRequested);
        QSignalSpy errors(&view, &VcsView::errorOccurred);
        const auto pick = [&](QPushButton *button, const QString &id, bool pickingLeft) {
            const auto *historyRow = history->currentItem();
            if (!historyRow || !historyRow->isSelected() || historyRow->toolTip(0) != id || !button->isEnabled()) return false;
            const auto *fileRow = files->currentItem();
            const QString oldDetails = details->toPlainText(), oldDirection = direction->text();
            const QString other = (pickingLeft ? right : left)->text();
            const int logs = backend->logCalls().size(), diff = backend->diffCalls().size();
            const int reads = backend->contentCalls().size(), detections = backend->detectCalls();
            QTest::mouseClick(button, Qt::LeftButton);
            return !view.isBusy() && view.mode() == VcsView::History
                && (pickingLeft ? left : right)->text() == id
                && (pickingLeft ? right : left)->text() == other
                && historyDraftSummaryShows(summary, left->text(), right->text())
                && history->currentItem() == historyRow && historyRow->isSelected()
                && files->currentItem() == fileRow && details->toPlainText() == oldDetails
                && direction->text() == oldDirection && backend->logCalls().size() == logs
                && backend->diffCalls().size() == diff && backend->contentCalls().size() == reads
                && backend->detectCalls() == detections && comparisons.isEmpty();
        };

        if (mode == 0) {
            QCOMPARE(left->text(), QStringLiteral("manual-left-draft"));
            QCOMPARE(right->text(), QStringLiteral("manual-right-draft"));
            QVERIFY(chooseHistoryCommit(history, third));
            QTRY_VERIFY(!view.isBusy());
            QVERIFY(pick(useLeft, third, true));
            QCOMPARE(right->text(), QStringLiteral("manual-right-draft"));

            // A submitted no-hit query leaves no loaded row to pick; the
            // previously chosen left draft remains available for later use.
            QVERIFY(typeVcsDraftField(author, QStringLiteral("no-such-fixture-author")));
            QTest::mouseClick(apply, Qt::LeftButton);
            QTRY_VERIFY(!view.isBusy());
            QCOMPARE(history->topLevelItemCount(), 0);
            QVERIFY(history->selectedItems().isEmpty() && !useLeft->isEnabled() && !useRight->isEnabled());
            QCOMPARE(left->text(), third);
            QCOMPARE(right->text(), QStringLiteral("manual-right-draft"));
            QVERIFY(historyDraftSummaryShows(summary, left->text(), right->text()));
            QVERIFY(typeVcsDraftField(author, QStringLiteral("Bob")));
            QTest::mouseClick(apply, Qt::LeftButton);
            QTRY_COMPARE(history->topLevelItemCount(), 1);
            QTRY_VERIFY(!view.isBusy());
            QVERIFY(chooseHistoryCommit(history, first));
            QVERIFY(pick(useRight, first, false));
            QCOMPARE(left->text(), third);
            QCOMPARE(right->text(), first);
        } else if (mode == 1) {
            struct Release {
                QSharedPointer<FakeBackend> backend;
                ~Release() { backend->releaseBlocked.store(true); QThreadPool::globalInstance()->waitForDone(); }
            } release{backend};
            const QString originalLeft = left->text(), originalRight = right->text();
            backend->blockNextDiff.store(true);
            QVERIFY(chooseHistoryCommit(history, second));
            QTRY_VERIFY(backend->blockedEntered.load());
            QVERIFY(view.isBusy());
            QVERIFY(!useLeft->isEnabled() && !useRight->isEnabled() && !compareDraft->isEnabled());
            QCOMPARE(left->text(), originalLeft);
            QCOMPARE(right->text(), originalRight);
            backend->releaseBlocked.store(true);
            QTRY_VERIFY(!view.isBusy());
            QVERIFY(backend->blockedExited.load());
            QVERIFY(pick(useLeft, second, true));
            QVERIFY(typeVcsDraftField(path, directory.filePath("different unsubmitted path")));
            QVERIFY(!useLeft->isEnabled() && !useRight->isEnabled() && !compareDraft->isEnabled());
            QCOMPARE(left->text(), second);
            QCOMPARE(right->text(), originalRight);
            QVERIFY(typeVcsDraftField(path, directory.path()));
            QVERIFY(useLeft->isEnabled() && useRight->isEnabled());
            QVERIFY(pick(useRight, second, false));
        } else {
            const QString leftId = entries.first().id, rightId = entries.last().id;
            QVERIFY(chooseHistoryCommit(history, leftId));
            QTRY_VERIFY(!view.isBusy());
            QVERIFY(pick(useLeft, leftId, true));
            QVERIFY(more->isEnabled());
            QTest::mouseClick(more, Qt::LeftButton);
            QTRY_COMPARE(history->topLevelItemCount(), 105);
            QTRY_VERIFY(!view.isBusy());
            QCOMPARE(left->text(), leftId);
            QVERIFY(chooseHistoryCommit(history, rightId));
            QTRY_VERIFY(!view.isBusy());
            QVERIFY(pick(useRight, rightId, false));
            QCOMPARE(left->text(), leftId);
            QCOMPARE(right->text(), rightId);
            QCOMPARE(backend->logCalls().last().skip, 100);
        }
        QCOMPARE(view.mode(), VcsView::History);
        QVERIFY(comparisons.isEmpty() && errors.isEmpty());
        QVERIFY(!backend->calledOnGui.load());
        QVERIFY(backend->referenceRoots().isEmpty());
    }

    void historyFiltersUseAppliedQueryAndPagination_data()
    {
        QTest::addColumn<int>("mode");
        QTest::newRow("literal-author-and-full-message-and-clear") << 0;
        QTest::newRow("pagination-ignores-unapplied-draft-and-keeps-detail") << 1;
        QTest::newRow("new-query-zero-match-and-recovery") << 2;
        QTest::newRow("mode-switch-and-independent-view") << 3;
        QTest::newRow("existing-unfiltered-pagination-control") << 4;
        QTest::newRow("superseded-filter-result-cannot-return") << 5;
    }

    void historyFiltersUseAppliedQueryAndPagination()
    {
        QFETCH(int, mode);
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        QVERIFY(QDir(directory.path()).mkdir("scope"));
        const QString author = QStringLiteral("Engineer [QA]");
        const QString email = QStringLiteral("qa@example.invalid");
        const QString message = QStringLiteral("fault.[7]");
        const QString alternateAuthor = QStringLiteral("Other Author");
        const QString alternateMessage = QStringLiteral("alternate target");
        QVector<Commit> entries;
        const auto makeEntry = [](const QString &id, const QString &name, const QString &mail,
                                  const QString &body) {
            Commit result = commit(id, {QStringLiteral("parent-") + id});
            result.author = name;
            result.email = mail;
            result.subject = QStringLiteral("Ordinary subject ") + id;
            result.message = result.subject + QStringLiteral("\n\n") + body + QStringLiteral("\n");
            return result;
        };
        entries.append(makeEntry("wrong-author", alternateAuthor, "other@example.invalid", message));
        entries.append(makeEntry("wrong-message", author, email, QStringLiteral("faultX7")));
        entries.append(makeEntry("wrong-case", author, email, QStringLiteral("FAULT.[7]")));
        entries.append(makeEntry("alternate", alternateAuthor, "other@example.invalid", alternateMessage));
        for (int i = 0; i < 125; ++i)
            entries.append(makeEntry(QStringLiteral("match-%1").arg(i, 3, 10, QLatin1Char('0')),
                                     author, email, QStringLiteral("Body contains ") + message));
        auto backend = QSharedPointer<FakeBackend>::create();
        backend->setRoot(directory.path());
        backend->setCommits(entries);
        backend->setChanges({change("M", "scope/target.txt"), change("M", "scope/other.txt")});
        VcsView view(directory.filePath("scope"), backend);
        view.setMode(VcsView::History);
        view.resize(1100, 660);
        view.show();
        view.activateWindow();
        QVERIFY(QTest::qWaitForWindowActive(&view));
        auto *history = view.findChild<QTreeWidget *>("vcsCommits");
        auto *files = view.findChild<QTreeWidget *>("vcsChanges");
        auto *more = view.findChild<QPushButton *>("vcsLoadMore");
        auto *details = view.findChild<QPlainTextEdit *>("vcsCommitDetails");
        auto *compare = view.findChild<QPushButton *>("vcsCompare");
        auto *status = view.findChild<QLabel *>("vcsStatus");
        auto *direction = view.findChild<QLabel *>("vcsDirection");
        auto *filePathFilter = view.findChild<QLineEdit *>("vcsChangePathFilter");
        auto *fileCount = view.findChild<QLabel *>("vcsChangeVisibleCount");
        QVERIFY(history && files && more && details && compare && status && direction && filePathFilter && fileCount);
        QTRY_COMPARE(history->topLevelItemCount(), 100);
        QTRY_COMPARE(files->topLevelItemCount(), 2);
        QTRY_VERIFY(!view.isBusy());
        QVERIFY(history->currentItem());
        QCOMPARE(history->currentItem()->toolTip(0), entries.first().id);
        QVERIFY(details->toPlainText().contains(entries.first().id));
        QCOMPARE(backend->logCalls().size(), 1);
        const LogQuery original = backend->logCalls().first();
        QCOMPARE(original.revision, QString(40, 'a'));
        QCOMPARE(original.path, QString("scope"));
        QCOMPARE(original.skip, 0);
        QCOMPARE(original.limit, 100);
        QVERIFY(original.author.isEmpty() && original.message.isEmpty());
        QVERIFY(more->isEnabled() && compare->isEnabled());

        if (mode == 4) {
            auto *selected = history->currentItem();
            const auto selectedDetails = details->toPlainText();
            const auto diffCount = backend->diffCalls().size();
            QTest::mouseClick(more, Qt::LeftButton);
            QTRY_COMPARE(history->topLevelItemCount(), entries.size());
            QTRY_VERIFY(!view.isBusy());
            QCOMPARE(backend->logCalls().size(), 2);
            QCOMPARE(backend->logCalls().last().skip, 100);
            QCOMPARE(backend->logCalls().last().path, original.path);
            QCOMPARE(backend->logCalls().last().revision, original.revision);
            QCOMPARE(history->currentItem(), selected);
            QCOMPARE(details->toPlainText(), selectedDetails);
            QCOMPARE(backend->diffCalls().size(), diffCount);
            QVERIFY(!more->isEnabled());
            return;
        }

        auto *authorEdit = view.findChild<QLineEdit *>("vcsHistoryAuthorFilter");
        auto *messageEdit = view.findChild<QLineEdit *>("vcsHistoryMessageFilter");
        auto *apply = view.findChild<QPushButton *>("vcsApplyHistoryFilters");
        auto *summary = view.findChild<QLabel *>("vcsHistoryFilterStatus");
        QVERIFY2(authorEdit && messageEdit && apply && summary, "Missing history query author/message/Apply controls");
        QVERIFY(authorEdit->isVisible() && messageEdit->isVisible() && apply->isVisible() && summary->isVisible());
        QCOMPARE(authorEdit->text(), QString());
        QCOMPARE(messageEdit->text(), QString());
        const auto enter = [](QLineEdit *edit, const QString &text) {
            if (!edit || !edit->isVisible() || !edit->isEnabled()) return false;
            QTest::mouseClick(edit, Qt::LeftButton);
            if (!edit->hasFocus()) return false;
            QTest::keySequence(edit, QKeySequence::SelectAll);
            QTest::keyClick(edit, Qt::Key_Backspace);
            if (!text.isEmpty()) QTest::keyClicks(edit, text);
            return edit->text() == text;
        };
        const auto verifyQuery = [&](const QString &expectedAuthor, const QString &expectedMessage, int skip) {
            const auto queried = backend->logCalls().last();
            QCOMPARE(queried.revision, original.revision);
            QCOMPARE(queried.path, original.path);
            QCOMPARE(queried.author, expectedAuthor);
            QCOMPARE(queried.message, expectedMessage);
            QCOMPARE(queried.skip, skip);
            QCOMPARE(queried.limit, 100);
        };
        const auto verifyLoaded = [&](int count, bool mayHaveMore) {
            QCOMPARE(history->topLevelItemCount(), count);
            QVERIFY2(summary->text().contains(QStringLiteral("已加载 %1 条").arg(count)), qPrintable(summary->text()));
            QCOMPARE(more->isEnabled(), mayHaveMore);
            if (mayHaveMore)
                QVERIFY2(summary->text().contains(QStringLiteral("可能还有更多")), qPrintable(summary->text()));
        };
        auto *prior = history->currentItem();
        const auto priorDetails = details->toPlainText();
        const QString initialAuthor = mode == 1 ? email : author;
        QVERIFY(enter(authorEdit, initialAuthor));
        QVERIFY(enter(messageEdit, message));
        QCOMPARE(backend->logCalls().size(), 1);
        QCOMPARE(history->currentItem(), prior);
        QCOMPARE(details->toPlainText(), priorDetails);
        QVERIFY(summary->text().contains(QStringLiteral("未应用")));
        QVERIFY(apply->isEnabled());
        QTest::mouseClick(apply, Qt::LeftButton);
        QTRY_COMPARE(backend->logCalls().size(), 2);
        QTRY_VERIFY(!view.isBusy());
        verifyQuery(initialAuthor, message, 0);
        QTRY_VERIFY(history->currentItem() && history->currentItem()->toolTip(0) == QString("match-000"));
        verifyLoaded(100, true);
        QVERIFY(!summary->text().contains(QStringLiteral("未应用")));
        QVERIFY(history->topLevelItem(99));
        QCOMPARE(history->topLevelItem(99)->toolTip(0), QString("match-099"));
        QVERIFY(details->toPlainText().contains(message));
        QVERIFY(compare->isEnabled());

        if (mode == 0) {
            QVERIFY(enter(authorEdit, QString()));
            QVERIFY(enter(messageEdit, QString()));
            QCOMPARE(backend->logCalls().size(), 2);
            QVERIFY(history->currentItem());
            QCOMPARE(history->currentItem()->toolTip(0), QString("match-000"));
            QVERIFY(summary->text().contains(QStringLiteral("未应用")));
            QTest::keyClick(messageEdit, Qt::Key_Return);
            QTRY_COMPARE(backend->logCalls().size(), 3);
            QTRY_VERIFY(!view.isBusy());
            verifyQuery(QString(), QString(), 0);
            QVERIFY(history->currentItem());
            QCOMPARE(history->currentItem()->toolTip(0), entries.first().id);
            verifyLoaded(100, true);
        } else if (mode == 1) {
            // Independent VCS-009 change-list filter must continue to apply
            // to the selected commit during ordinary history pagination.
            QVERIFY(enter(filePathFilter, "target"));
            QCOMPARE(fileCount->text(), QStringLiteral("可见 1 / 共 2"));
            auto *selected = history->currentItem();
            const auto selectedDetails = details->toPlainText();
            const auto selectedDirection = direction->text();
            const auto diffCount = backend->diffCalls().size();
            QVERIFY(enter(authorEdit, alternateAuthor));
            QVERIFY(enter(messageEdit, alternateMessage));
            QCOMPARE(backend->logCalls().size(), 2);
            QVERIFY(summary->text().contains(QStringLiteral("未应用")));
            QTest::mouseClick(more, Qt::LeftButton);
            QTRY_COMPARE(backend->logCalls().size(), 3);
            QTRY_VERIFY(!view.isBusy());
            verifyQuery(initialAuthor, message, 100);
            verifyLoaded(125, false);
            QVERIFY(history->topLevelItem(124));
            QCOMPARE(history->topLevelItem(124)->toolTip(0), QString("match-124"));
            QCOMPARE(history->currentItem(), selected);
            QCOMPARE(details->toPlainText(), selectedDetails);
            QCOMPARE(direction->text(), selectedDirection);
            QCOMPARE(backend->diffCalls().size(), diffCount);
            QCOMPARE(filePathFilter->text(), QString("target"));
            QCOMPARE(fileCount->text(), QStringLiteral("可见 1 / 共 2"));
            QVERIFY(summary->text().contains(QStringLiteral("未应用")));
            // Submit the pending pair by the other real entrypoint.
            QTest::mouseClick(messageEdit, Qt::LeftButton);
            QVERIFY(messageEdit->hasFocus());
            QTest::keyClick(messageEdit, Qt::Key_Return);
            QTRY_COMPARE(backend->logCalls().size(), 4);
            QTRY_VERIFY(!view.isBusy());
            verifyQuery(alternateAuthor, alternateMessage, 0);
            verifyLoaded(1, false);
            QVERIFY(history->currentItem());
            QCOMPARE(history->currentItem()->toolTip(0), QString("alternate"));
            QVERIFY(details->toPlainText().contains(alternateMessage));
            QCOMPARE(fileCount->text(), QStringLiteral("可见 1 / 共 2"));
            QVERIFY(!summary->text().contains(QStringLiteral("未应用")));
        } else if (mode == 2) {
            QVERIFY(history->currentItem());
            const QString selected = history->currentItem()->toolTip(0);
            QVERIFY(enter(messageEdit, QStringLiteral("not present at all")));
            QVERIFY(summary->text().contains(QStringLiteral("未应用")));
            QVERIFY(history->currentItem());
            QCOMPARE(history->currentItem()->toolTip(0), selected);
            QTest::mouseClick(apply, Qt::LeftButton);
            QTRY_COMPARE(backend->logCalls().size(), 3);
            QTRY_VERIFY(!view.isBusy());
            verifyQuery(initialAuthor, QStringLiteral("not present at all"), 0);
            verifyLoaded(0, false);
            QVERIFY(!history->currentItem() && history->selectedItems().isEmpty());
            QVERIFY(details->toPlainText().isEmpty());
            QCOMPARE(files->topLevelItemCount(), 0);
            QVERIFY(!compare->isEnabled());
            QVERIFY2(status->text().contains(QStringLiteral("没有匹配")), qPrintable(status->text()));
            QVERIFY(!direction->text().contains(selected.left(12)));
            const auto diffCount = backend->diffCalls().size();
            QSignalSpy comparisons(&view, &VcsView::compareRequested);
            QTest::mouseClick(compare, Qt::LeftButton);
            QCOMPARE(comparisons.size(), 0);
            QCOMPARE(backend->diffCalls().size(), diffCount);
            QVERIFY(enter(authorEdit, alternateAuthor));
            QVERIFY(enter(messageEdit, alternateMessage));
            QTest::mouseClick(apply, Qt::LeftButton);
            QTRY_COMPARE(backend->logCalls().size(), 4);
            QTRY_VERIFY(!view.isBusy());
            verifyQuery(alternateAuthor, alternateMessage, 0);
            verifyLoaded(1, false);
            QVERIFY(history->currentItem());
            QCOMPARE(history->currentItem()->toolTip(0), QString("alternate"));
            QVERIFY(compare->isEnabled());
        } else if (mode == 3) {
            QVERIFY(enter(messageEdit, alternateMessage)); // not applied
            QCOMPARE(backend->logCalls().size(), 2);
            const auto *modeCombo = view.findChild<QComboBox *>("vcsMode");
            QVERIFY(modeCombo);
            QVERIFY(chooseVcsFilterComboItem(view.findChild<QComboBox *>("vcsMode"), int(VcsView::Index)));
            QTRY_COMPARE(view.mode(), VcsView::Index);
            QTRY_VERIFY(!view.isBusy());
            QVERIFY(!authorEdit->isVisible() && !messageEdit->isVisible() && !apply->isVisible());
            QCOMPARE(backend->logCalls().size(), 2);
            QVERIFY(chooseVcsFilterComboItem(view.findChild<QComboBox *>("vcsMode"), int(VcsView::History)));
            QTRY_COMPARE(backend->logCalls().size(), 3);
            QTRY_VERIFY(!view.isBusy());
            verifyQuery(initialAuthor, message, 0);
            verifyLoaded(100, true);
            QCOMPARE(messageEdit->text(), alternateMessage);
            QVERIFY(summary->text().contains(QStringLiteral("未应用")));
            auto independent = QSharedPointer<FakeBackend>::create();
            independent->setCommits(entries);
            independent->setChanges({change("M", "another.txt")});
            VcsView other(directory.path(), independent);
            other.setMode(VcsView::History);
            other.resize(1000, 600);
            other.show();
            auto *otherHistory = other.findChild<QTreeWidget *>("vcsCommits");
            QTRY_COMPARE(otherHistory->topLevelItemCount(), 100);
            QTRY_VERIFY(!other.isBusy());
            QCOMPARE(independent->logCalls().first().author, QString());
            QCOMPARE(independent->logCalls().first().message, QString());
            QCOMPARE(other.findChild<QLineEdit *>("vcsHistoryAuthorFilter")->text(), QString());
            QCOMPARE(other.findChild<QLineEdit *>("vcsHistoryMessageFilter")->text(), QString());
            QVERIFY(history->currentItem());
            QCOMPARE(history->currentItem()->toolTip(0), QString("match-000"));
        } else if (mode == 5) {
            // A slow submitted query can finish after another submitted
            // query. Both are ordinary history reads in the same view.
            auto *pool = QThreadPool::globalInstance();
            struct ReleaseLog {
                QSharedPointer<FakeBackend> backend;
                QThreadPool *pool;
                int previousThreads;
                ~ReleaseLog() {
                    backend->blockedLogRelease.release();
                    pool->waitForDone();
                    pool->setMaxThreadCount(previousThreads);
                }
            } release{backend, pool, pool->maxThreadCount()};
            pool->setMaxThreadCount(qMax(2, release.previousThreads));
            backend->blockNextLog.store(true);
            QVERIFY(enter(authorEdit, alternateAuthor));
            QVERIFY(enter(messageEdit, alternateMessage));
            QTest::mouseClick(apply, Qt::LeftButton);
            QTRY_VERIFY(backend->blockedLogEntered.load());
            QVERIFY(view.isBusy());
            verifyQuery(alternateAuthor, alternateMessage, 0);

            // Latest explicit Apply wins even if the older worker ignores
            // cancellation after it has already captured its result.
            QVERIFY(enter(authorEdit, QString()));
            QVERIFY(enter(messageEdit, QString()));
            QVERIFY(apply->isEnabled());
            QTest::mouseClick(apply, Qt::LeftButton);
            QTRY_COMPARE(backend->logCalls().size(), 4);
            QTRY_VERIFY(!view.isBusy());
            verifyQuery(QString(), QString(), 0);
            verifyLoaded(100, true);
            QVERIFY(history->currentItem());
            QCOMPARE(history->currentItem()->toolTip(0), entries.first().id);
            const QString newestDetails = details->toPlainText();
            const auto newestDiffCount = backend->diffCalls().size();
            QVERIFY(!backend->blockedLogExited.load());
            backend->blockedLogRelease.release();
            QTRY_VERIFY(backend->blockedLogExited.load());
            QVERIFY(pool->waitForDone(10000));
            QCoreApplication::processEvents();
            QVERIFY(backend->logCancellationObserved.load());
            QCOMPARE(history->topLevelItemCount(), 100);
            QVERIFY(history->currentItem());
            QCOMPARE(history->currentItem()->toolTip(0), entries.first().id);
            QCOMPARE(details->toPlainText(), newestDetails);
            QCOMPARE(backend->diffCalls().size(), newestDiffCount);
            QVERIFY(!summary->text().contains(QStringLiteral("未应用")));
        }
        QVERIFY(!backend->calledOnGui.load());
    }

    void historyFiltersSearchRealGitCommitBodies_data()
    {
        QTest::addColumn<bool>("byEmail");
        QTest::newRow("literal-author-name") << false;
        QTest::newRow("literal-author-email") << true;
    }

    void historyFiltersSearchRealGitCommitBodies()
    {
        QFETCH(bool, byEmail);
        const QString git = QStandardPaths::findExecutable(QStringLiteral("git"));
        QVERIFY2(!git.isEmpty(), "Real Git required for history filter fixture");
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        ViewGitFixture fixture(git, directory.path());
        QVERIFY2(fixture.init(), qPrintable(fixture.error));
        QVERIFY(QDir(directory.path()).mkdir("scope"));
        const QString path = QStringLiteral("scope/report.txt");
        const QString outside = QStringLiteral("outside.txt");
        const QString author = QStringLiteral("Engineer [QA]");
        const QString email = QStringLiteral("qa@example.invalid");
        const QString literal = QStringLiteral("fault.[7]");
        const auto write = [&](const QString &name, const QByteArray &bytes) {
            QFile file(directory.filePath(name));
            return file.open(QIODevice::WriteOnly | QIODevice::Truncate)
                && file.write(bytes) == bytes.size();
        };
        const auto makeCommit = [&](const QString &name, const QString &mail, const QString &body,
                                    const QString &file, const QByteArray &content) -> QByteArray {
            if (!write(file, content) || !fixture.command({"add", "--", file})
                || !fixture.command({"-c", "user.name=" + name, "-c", "user.email=" + mail,
                                     "commit", "-q", "-m", "Ordinary summary", "-m", body})) return {};
            QByteArray sha;
            if (!fixture.command({"rev-parse", "HEAD"}, &sha)) return {};
            return sha.trimmed();
        };
        const QByteArray parent = makeCommit("Seed Author", "seed@example.invalid", "Baseline", path, "base bytes\n");
        QVERIFY2(!parent.isEmpty(), qPrintable(fixture.error));
        const QByteArray matched = makeCommit(author, email, "Full body has " + literal, path, "matched bytes\n");
        QVERIFY2(!matched.isEmpty(), qPrintable(fixture.error));
        QVERIFY2(!makeCommit(author, email, "Full body has faultX7", path, "regex-like bytes\n").isEmpty(),
                 qPrintable(fixture.error));
        QVERIFY2(!makeCommit("Other Author", "other@example.invalid", "Full body has " + literal,
                             path, "wrong author bytes\n").isEmpty(), qPrintable(fixture.error));
        QVERIFY2(!makeCommit(author, email, "Full body has FAULT.[7]", path, "wrong case bytes\n").isEmpty(),
                 qPrintable(fixture.error));
        QVERIFY2(!makeCommit(author, email, "Full body has " + literal, outside, "outside scope bytes\n").isEmpty(),
                 qPrintable(fixture.error));
        QByteArray head, index, statusBefore;
        QVERIFY2(fixture.command({"rev-parse", "HEAD"}, &head), qPrintable(fixture.error));
        QVERIFY2(fixture.command({"ls-files", "--stage", "-z"}, &index), qPrintable(fixture.error));
        QVERIFY2(fixture.command({"status", "--porcelain=v1", "-z"}, &statusBefore), qPrintable(fixture.error));

        VcsView view(directory.filePath("scope"));
        view.setMode(VcsView::History);
        view.resize(1050, 650);
        view.show();
        view.activateWindow();
        QVERIFY(QTest::qWaitForWindowActive(&view));
        auto *history = view.findChild<QTreeWidget *>("vcsCommits");
        auto *files = view.findChild<QTreeWidget *>("vcsChanges");
        auto *details = view.findChild<QPlainTextEdit *>("vcsCommitDetails");
        auto *compare = view.findChild<QPushButton *>("vcsCompare");
        auto *more = view.findChild<QPushButton *>("vcsLoadMore");
        QVERIFY(history && files && details && compare && more);
        QTRY_COMPARE_WITH_TIMEOUT(history->topLevelItemCount(), 5, 10000);
        QTRY_COMPARE_WITH_TIMEOUT(files->topLevelItemCount(), 1, 10000);
        QTRY_VERIFY_WITH_TIMEOUT(!view.isBusy(), 10000);
        auto *authorEdit = view.findChild<QLineEdit *>("vcsHistoryAuthorFilter");
        auto *messageEdit = view.findChild<QLineEdit *>("vcsHistoryMessageFilter");
        auto *apply = view.findChild<QPushButton *>("vcsApplyHistoryFilters");
        auto *summary = view.findChild<QLabel *>("vcsHistoryFilterStatus");
        QVERIFY2(authorEdit && messageEdit && apply && summary, "Missing real Git history query controls");
        QTest::mouseClick(authorEdit, Qt::LeftButton);
        QVERIFY(authorEdit->hasFocus());
        QTest::keyClicks(authorEdit, byEmail ? email : author);
        QTest::mouseClick(messageEdit, Qt::LeftButton);
        QVERIFY(messageEdit->hasFocus());
        QTest::keyClicks(messageEdit, literal);
        QCOMPARE(authorEdit->text(), byEmail ? email : author);
        QCOMPARE(messageEdit->text(), literal);
        QCOMPARE(history->topLevelItemCount(), 5); // not applied yet
        QVERIFY(summary->text().contains(QStringLiteral("未应用")));
        QTest::mouseClick(apply, Qt::LeftButton);
        QTRY_COMPARE_WITH_TIMEOUT(history->topLevelItemCount(), 1, 10000);
        QTRY_COMPARE_WITH_TIMEOUT(files->topLevelItemCount(), 1, 10000);
        QTRY_VERIFY_WITH_TIMEOUT(!view.isBusy(), 10000);
        QVERIFY(history->currentItem());
        QCOMPARE(history->currentItem()->toolTip(0), QString::fromLatin1(matched));
        QVERIFY(details->toPlainText().contains(literal));
        QVERIFY(details->toPlainText().contains(QString::fromLatin1(parent)));
        QCOMPARE(files->topLevelItem(0)->text(2), path);
        QVERIFY(compare->isEnabled() && !more->isEnabled());
        QVERIFY(summary->text().contains(QStringLiteral("已加载 1 条")));
        QVERIFY(!summary->text().contains(QStringLiteral("未应用")));
        QSignalSpy comparisons(&view, &VcsView::compareRequested);
        QTest::mouseClick(compare, Qt::LeftButton);
        QTRY_COMPARE_WITH_TIMEOUT(comparisons.size(), 1, 10000);
        const auto snapshot = qvariant_cast<Comparison>(comparisons.first().at(0));
        QVERIFY(snapshot.lifetime);
        QCOMPARE(readFile(snapshot.leftPath), QByteArray("base bytes\n"));
        QCOMPARE(readFile(snapshot.rightPath), QByteArray("matched bytes\n"));
        QVERIFY(snapshot.leftLabel.contains(QString::fromLatin1(parent.left(12))));
        QVERIFY(snapshot.rightLabel.contains(QString::fromLatin1(matched.left(12))));
        QCOMPARE(readFile(directory.filePath(path)), QByteArray("wrong case bytes\n"));
        QCOMPARE(readFile(directory.filePath(outside)), QByteArray("outside scope bytes\n"));
        QByteArray after;
        QVERIFY2(fixture.command({"rev-parse", "HEAD"}, &after), qPrintable(fixture.error));
        QCOMPARE(after, head);
        QVERIFY2(fixture.command({"ls-files", "--stage", "-z"}, &after), qPrintable(fixture.error));
        QCOMPARE(after, index);
        QVERIFY2(fixture.command({"status", "--porcelain=v1", "-z"}, &after), qPrintable(fixture.error));
        QCOMPARE(after, statusBefore);
    }

    void historyAuthorFilterMatchesDisplayedRawIdentity_data()
    {
        QTest::addColumn<bool>("mailmapEnabled");
        QTest::addColumn<bool>("byEmail");
        QTest::newRow("mailmap-enabled-name") << true << false;
        QTest::newRow("mailmap-enabled-email") << true << true;
        QTest::newRow("mailmap-disabled-name-control") << false << false;
        QTest::newRow("mailmap-disabled-email-control") << false << true;
    }

    void historyAuthorFilterMatchesDisplayedRawIdentity()
    {
        QFETCH(bool, mailmapEnabled);
        QFETCH(bool, byEmail);
        const QString git = QStandardPaths::findExecutable(QStringLiteral("git"));
        QVERIFY2(!git.isEmpty(), "Real Git required for mailmap fixture");
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        ViewGitFixture fixture(git, directory.path());
        QVERIFY2(fixture.init(), qPrintable(fixture.error));
        QVERIFY(QDir(directory.path()).mkdir("scope"));
        const QString path = QStringLiteral("scope/report.txt");
        const QString outside = QStringLiteral("outside.txt");
        const QString oldName = QStringLiteral("Old Engineer");
        const QString oldEmail = QStringLiteral("old@example.invalid");
        const QString newName = QStringLiteral("New Engineer");
        const QString newEmail = QStringLiteral("new@example.invalid");
        const QString otherName = QStringLiteral("Unmapped Engineer");
        const QString otherEmail = QStringLiteral("unmapped@example.invalid");
        const QString literal = QStringLiteral("review.[7]");
        const QByteArray mailmap = "New Engineer <new@example.invalid> Old Engineer <old@example.invalid>\n";
        const auto write = [&](const QString &name, const QByteArray &bytes) {
            QFile file(directory.filePath(name));
            return file.open(QIODevice::WriteOnly | QIODevice::Truncate) && file.write(bytes) == bytes.size();
        };
        const auto makeCommit = [&](const QString &name, const QString &email, const QString &body,
                                    const QString &file, const QByteArray &bytes) -> QByteArray {
            if (!write(file, bytes) || !fixture.command({"add", "--", file})
                || !fixture.command({"commit", "-q", "--author=" + name + " <" + email + ">",
                                     "-m", "Ordinary summary", "-m", body})) return {};
            QByteArray head;
            if (!fixture.command({"rev-parse", "HEAD"}, &head)) return {};
            return head.trimmed();
        };
        QVERIFY2(!makeCommit("Seed Author", "seed@example.invalid", "Baseline",
                             path, "base bytes\n").isEmpty(), qPrintable(fixture.error));
        const QByteArray a = makeCommit(oldName, oldEmail, "Body " + literal, path, "alias A\n");
        QVERIFY2(!a.isEmpty(), qPrintable(fixture.error));
        const QByteArray b = makeCommit(oldName, oldEmail, "Body " + literal, path, "alias B\n");
        QVERIFY2(!b.isEmpty(), qPrintable(fixture.error));
        QVERIFY2(!makeCommit(oldName, oldEmail, "Body reviewX7", path, "wrong body\n").isEmpty(),
                 qPrintable(fixture.error));
        QVERIFY2(!makeCommit(oldName, oldEmail, "Body " + literal, outside, "outside scope\n").isEmpty(),
                 qPrintable(fixture.error));
        const QByteArray unmapped = makeCommit(otherName, otherEmail, "Body " + literal, path, "unmapped bytes\n");
        QVERIFY2(!unmapped.isEmpty(), qPrintable(fixture.error));
        QVERIFY(write(".mailmap", mailmap));
        QVERIFY2(fixture.command({"config", "mailmap.file", directory.filePath(".mailmap")}), qPrintable(fixture.error));
        QVERIFY2(fixture.command({"config", "log.mailmap", mailmapEnabled ? "true" : "false"}), qPrintable(fixture.error));
        QByteArray mapped;
        QVERIFY2(fixture.command({"check-mailmap", oldName + " <" + oldEmail + ">"}, &mapped), qPrintable(fixture.error));
        QCOMPARE(mapped.trimmed(), (newName + " <" + newEmail + ">").toUtf8());
        QByteArray rawCli, mappedCli, configCli;
        const auto cliQuery = [&](const QString &option, const QString &author, QByteArray *output) {
            QStringList args{"log", "--fixed-strings", "--format=%H"};
            if (!option.isEmpty()) args << option;
            args << "--author=" + author << "--grep=" + literal << QString::fromLatin1(unmapped) << "--" << "scope";
            return fixture.command(args, output);
        };
        QVERIFY2(cliQuery("--no-mailmap", oldName, &rawCli), qPrintable(fixture.error));
        QCOMPARE(rawCli.trimmed(), b + '\n' + a);
        QVERIFY2(cliQuery("--use-mailmap", newName, &mappedCli), qPrintable(fixture.error));
        QCOMPARE(mappedCli.trimmed(), b + '\n' + a);
        QVERIFY2(cliQuery(QString(), oldName, &configCli), qPrintable(fixture.error));
        QCOMPARE(configCli.trimmed(), mailmapEnabled ? QByteArray() : b + '\n' + a);
        QByteArray head, index, statusBefore;
        QVERIFY2(fixture.command({"rev-parse", "HEAD"}, &head), qPrintable(fixture.error));
        QVERIFY2(fixture.command({"ls-files", "--stage", "-z"}, &index), qPrintable(fixture.error));
        QVERIFY2(fixture.command({"status", "--porcelain=v1", "-z"}, &statusBefore), qPrintable(fixture.error));
        const QByteArray indexBytes = readFile(directory.filePath(".git/index"));
        const QByteArray configBytes = readFile(directory.filePath(".git/config"));
        QVERIFY(!indexBytes.isEmpty() && !configBytes.isEmpty());

        VcsView view(directory.filePath("scope"));
        view.setMode(VcsView::History);
        view.resize(1050, 650);
        view.show();
        view.activateWindow();
        QVERIFY(QTest::qWaitForWindowActive(&view));
        auto *history = view.findChild<QTreeWidget *>("vcsCommits");
        auto *files = view.findChild<QTreeWidget *>("vcsChanges");
        auto *details = view.findChild<QPlainTextEdit *>("vcsCommitDetails");
        auto *compare = view.findChild<QPushButton *>("vcsCompare");
        auto *more = view.findChild<QPushButton *>("vcsLoadMore");
        auto *authorEdit = view.findChild<QLineEdit *>("vcsHistoryAuthorFilter");
        auto *messageEdit = view.findChild<QLineEdit *>("vcsHistoryMessageFilter");
        auto *apply = view.findChild<QPushButton *>("vcsApplyHistoryFilters");
        auto *summary = view.findChild<QLabel *>("vcsHistoryFilterStatus");
        auto *statusLabel = view.findChild<QLabel *>("vcsStatus");
        QVERIFY(history && files && details && compare && more && authorEdit
                && messageEdit && apply && summary && statusLabel);
        QTRY_COMPARE_WITH_TIMEOUT(history->topLevelItemCount(), 5, 10000);
        QTRY_VERIFY_WITH_TIMEOUT(!view.isBusy(), 10000);
        const auto findCommit = [&](const QByteArray &sha) {
            for (int row = 0; row < history->topLevelItemCount(); ++row)
                if (history->topLevelItem(row)->toolTip(0) == QString::fromLatin1(sha))
                    return history->topLevelItem(row);
            return static_cast<QTreeWidgetItem *>(nullptr);
        };
        const auto chooseCommit = [&](QTreeWidgetItem *item) {
            if (!item) return false;
            history->scrollToItem(item, QAbstractItemView::EnsureVisible);
            const QRect rect = history->visualItemRect(item).intersected(history->viewport()->rect());
            if (rect.isEmpty() || history->itemAt(rect.center()) != item) return false;
            QTest::mouseClick(history->viewport(), Qt::LeftButton, Qt::NoModifier, rect.center());
            return history->currentItem() == item && item->isSelected();
        };
        auto *original = findCommit(b);
        QVERIFY(original && chooseCommit(original));
        QTRY_VERIFY_WITH_TIMEOUT(!view.isBusy(), 10000);
        QTRY_COMPARE_WITH_TIMEOUT(files->topLevelItemCount(), 1, 10000);
        QCOMPARE(original->text(1), oldName);
        QCOMPARE(original->toolTip(1), oldName + " <" + oldEmail + ">");
        QVERIFY(details->toPlainText().contains(original->toolTip(1)));
        QVERIFY(details->toPlainText().contains(literal));
        QVERIFY(details->toPlainText().contains(QString::fromLatin1(b)));
        const QString displayedName = original->text(1);
        const QString displayedEmail = original->toolTip(1).section('<', 1, 1).section('>', 0, 0);
        QCOMPARE(displayedEmail, oldEmail);
        const auto edit = [](QLineEdit *field, const QString &text) {
            QTest::mouseClick(field, Qt::LeftButton);
            if (!field->hasFocus()) return false;
            QTest::keySequence(field, QKeySequence::SelectAll);
            if (text.isEmpty()) QTest::keyClick(field, Qt::Key_Backspace);
            else QTest::keyClicks(field, text);
            return field->text() == text;
        };

        // Exactly the author actually displayed to the user must be a
        // usable literal author query under either Git configuration.
        QVERIFY(edit(authorEdit, byEmail ? displayedEmail : displayedName));
        QVERIFY(edit(messageEdit, literal));
        QCOMPARE(history->topLevelItemCount(), 5);
        QVERIFY(history->currentItem() == original && summary->text().contains(QStringLiteral("未应用")));
        QTest::mouseClick(apply, Qt::LeftButton);
        QTRY_VERIFY_WITH_TIMEOUT(!view.isBusy(), 10000);
        QCOMPARE(history->topLevelItemCount(), 2);
        QVERIFY(findCommit(b) && findCommit(a));
        QCOMPARE(history->topLevelItem(0)->toolTip(0), QString::fromLatin1(b));
        QCOMPARE(history->topLevelItem(1)->toolTip(0), QString::fromLatin1(a));
        QVERIFY(chooseCommit(findCommit(b)));
        QTRY_VERIFY_WITH_TIMEOUT(!view.isBusy(), 10000);
        QCOMPARE(history->currentItem()->text(1), displayedName);
        QCOMPARE(history->currentItem()->toolTip(1), displayedName + " <" + displayedEmail + ">");
        QVERIFY(details->toPlainText().contains(QString::fromLatin1(b)));
        QVERIFY(details->toPlainText().contains(QString::fromLatin1(a)));
        QVERIFY(details->toPlainText().contains(literal));
        QCOMPARE(files->topLevelItemCount(), 1);
        QCOMPARE(files->topLevelItem(0)->text(2), path);
        QVERIFY(compare->isEnabled() && !more->isEnabled());
        QVERIFY(summary->text().contains(QStringLiteral("已加载 2 条")));
        QVERIFY(!summary->text().contains(QStringLiteral("未应用")));
        QSignalSpy comparisons(&view, &VcsView::compareRequested);
        QTest::mouseClick(compare, Qt::LeftButton);
        QTRY_COMPARE_WITH_TIMEOUT(comparisons.size(), 1, 10000);
        QTRY_VERIFY_WITH_TIMEOUT(!view.isBusy(), 10000);
        const auto snapshot = qvariant_cast<Comparison>(comparisons.first().at(0));
        QVERIFY(snapshot.lifetime);
        QCOMPARE(readFile(snapshot.leftPath), QByteArray("alias A\n"));
        QCOMPARE(readFile(snapshot.rightPath), QByteArray("alias B\n"));
        QVERIFY(snapshot.leftLabel.contains(QString::fromLatin1(a.left(12))));
        QVERIFY(snapshot.rightLabel.contains(QString::fromLatin1(b.left(12))));

        // The canonical but undisplayed alias is not a raw identity match;
        // stale commit details or comparison targets must not survive.
        QVERIFY(edit(authorEdit, byEmail ? newEmail : newName));
        QTest::mouseClick(apply, Qt::LeftButton);
        QTRY_VERIFY_WITH_TIMEOUT(!view.isBusy(), 10000);
        QCOMPARE(history->topLevelItemCount(), 0);
        QCOMPARE(files->topLevelItemCount(), 0);
        QVERIFY(details->toPlainText().isEmpty());
        QVERIFY(!compare->isEnabled() && !more->isEnabled());
        QVERIFY(statusLabel->text().contains(QStringLiteral("没有匹配")));
        QCOMPARE(comparisons.size(), 1);
        QVERIFY(edit(authorEdit, otherEmail));
        QTest::mouseClick(apply, Qt::LeftButton);
        QTRY_VERIFY_WITH_TIMEOUT(!view.isBusy(), 10000);
        QCOMPARE(history->topLevelItemCount(), 1);
        QCOMPARE(history->currentItem()->toolTip(0), QString::fromLatin1(unmapped));
        QCOMPARE(history->currentItem()->text(1), otherName);
        QVERIFY(details->toPlainText().contains(otherEmail));
        QVERIFY(compare->isEnabled());
        QVERIFY(edit(authorEdit, QString()) && edit(messageEdit, QString()));
        QTest::mouseClick(apply, Qt::LeftButton);
        QTRY_VERIFY_WITH_TIMEOUT(!view.isBusy(), 10000);
        QCOMPARE(history->topLevelItemCount(), 5);
        QVERIFY(findCommit(b) && findCommit(a));
        QCOMPARE(comparisons.size(), 1);

        QCOMPARE(readFile(directory.filePath(path)), QByteArray("unmapped bytes\n"));
        QCOMPARE(readFile(directory.filePath(outside)), QByteArray("outside scope\n"));
        QCOMPARE(readFile(directory.filePath(".mailmap")), mailmap);
        QCOMPARE(readFile(directory.filePath(".git/config")), configBytes);
        QCOMPARE(readFile(directory.filePath(".git/index")), indexBytes);
        QByteArray after;
        QVERIFY2(fixture.command({"rev-parse", "HEAD"}, &after), qPrintable(fixture.error));
        QCOMPARE(after, head);
        QVERIFY2(fixture.command({"ls-files", "--stage", "-z"}, &after), qPrintable(fixture.error));
        QCOMPARE(after, index);
        QVERIFY2(fixture.command({"status", "--porcelain=v1", "-z"}, &after), qPrintable(fixture.error));
        QCOMPARE(after, statusBefore);
    }

    void changeListFiltersAppliedResults_data()
    {
        QTest::addColumn<int>("mode");
        QTest::newRow("literal-path-rename-old-and-new") << 0;
        QTest::newRow("existing-change-type-categories") << 1;
        QTest::newRow("combined-filter-retains-or-clears-selection") << 2;
        QTest::newRow("refresh-and-mode-reapply-filter") << 3;
        QTest::newRow("history-commit-reapplies-filter") << 4;
        QTest::newRow("scope-and-independent-view") << 5;
        QTest::newRow("existing-unfiltered-readonly-compare-control") << 6;
    }

    void changeListFiltersAppliedResults()
    {
        QFETCH(int, mode);
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        const QString alpha = QStringLiteral("docs/Alpha [1].TXT");
        const QString renamedFrom = QStringLiteral("docs/测量 old.txt");
        const QString renamedTo = QStringLiteral("archive/新名字.txt");
        const QString added = QStringLiteral("docs/Alpha 2.csv");
        const QString deleted = QStringLiteral("docs/omit.txt");
        const QString copied = QStringLiteral("docs/copied.txt");
        const QString untracked = QStringLiteral("docs/notes.txt");
        const QString typed = QStringLiteral("docs/type.txt");
        const QString conflict = QStringLiteral("docs/conflict.txt");
        const QString ignored = QStringLiteral("docs/ignored.txt");
        Change conflictChange = change("U", conflict);
        conflictChange.conflict = true;
        const QVector<Change> initial{
            change("M", alpha), change("R100", renamedTo, renamedFrom),
            change("A", added), change("D", deleted), change("C100", copied, "source.txt"),
            change("??", untracked), change("T", typed), conflictChange, change("!!", ignored)
        };
        auto backend = QSharedPointer<FakeBackend>::create();
        backend->setChanges(initial);
        backend->setCommits({commit("selected-commit", {"first-parent"}),
                             commit("other-commit", {"other-parent"})});
        QString root = directory.path();
        if (mode == 5) {
            QVERIFY(QDir(root).mkdir("docs"));
            backend->setRoot(root);
            // Rename whose OLD path is in scope must remain in the applied
            // result. An unrelated out-of-scope file must never reappear.
            auto scoped = initial;
            scoped.append(change("M", "unrelated/outside.txt"));
            backend->setChanges(scoped);
            root = directory.filePath("docs");
        }
        VcsView view(root, backend);
        if (mode == 4) view.setMode(VcsView::History);
        view.resize(1050, 600);
        view.show();
        view.activateWindow();
        QVERIFY(QTest::qWaitForWindowActive(&view));
        auto *changes = view.findChild<QTreeWidget *>("vcsChanges");
        auto *compare = view.findChild<QPushButton *>("vcsCompare");
        auto *direction = view.findChild<QLabel *>("vcsDirection");
        QVERIFY(changes && compare && direction);
        QTRY_COMPARE(changes->topLevelItemCount(), initial.size());
        QTRY_VERIFY(!view.isBusy());
        QVERIFY(compare->isEnabled());
        QVERIFY(!backend->diffCalls().isEmpty());
        const QString originalDirection = direction->text();
        QStringList allPaths;
        for (int i = 0; i < initial.size(); ++i) {
            QCOMPARE(changes->topLevelItem(i)->data(0, Qt::UserRole).toInt(), i);
            QCOMPARE(changes->topLevelItem(i)->text(2), initial.at(i).path);
            QCOMPARE(changes->topLevelItem(i)->text(1), initial.at(i).oldPath);
            QCOMPARE(changes->topLevelItem(i)->text(0), changeLabel(initial.at(i)));
            allPaths.append(initial.at(i).path);
        }

        QSignalSpy comparisons(&view, &VcsView::compareRequested);
        auto clickItem = [](QTreeWidget *tree, QTreeWidgetItem *item) {
            if (!tree || !item || item->isHidden()) return false;
            tree->scrollToItem(item, QAbstractItemView::EnsureVisible);
            const QRect rect = tree->visualItemRect(item);
            if (!tree->viewport()->rect().contains(rect.center())
                || tree->itemAt(rect.center()) != item) return false;
            QTest::mouseClick(tree->viewport(), Qt::LeftButton, Qt::NoModifier, rect.center());
            return tree->currentItem() == item && item->isSelected();
        };
        if (mode == 6) {
            // Old feature control: the actual visible renamed row opens
            // the original read-only old/new byte snapshots.
            QVERIFY(clickItem(changes, changes->topLevelItem(1)));
            QTest::mouseClick(compare, Qt::LeftButton);
            QTRY_COMPARE(comparisons.size(), 1);
            const auto result = qvariant_cast<Comparison>(comparisons.first().at(0));
            QCOMPARE(readFile(result.leftPath), FakeBackend::payload(renamedFrom, Source::at(QString(40, 'a'))));
            QCOMPARE(readFile(result.rightPath), FakeBackend::payload(renamedTo, Source::workingTree()));
            QVERIFY(result.lifetime);
            auto calls = backend->contentCalls();
            QCOMPARE(calls.size(), 2);
            QCOMPARE(calls.at(0).path, renamedFrom);
            QCOMPARE(calls.at(1).path, renamedTo);
            return;
        }

        auto *pathFilter = view.findChild<QLineEdit *>("vcsChangePathFilter");
        auto *typeFilter = view.findChild<QComboBox *>("vcsChangeTypeFilter");
        auto *count = view.findChild<QLabel *>("vcsChangeVisibleCount");
        QVERIFY2(pathFilter && typeFilter && count, "Missing change-list path/type/visible-count controls");
        QVERIFY(pathFilter->isVisible() && typeFilter->isVisible() && count->isVisible());
        QVERIFY(pathFilter->isEnabled() && typeFilter->isEnabled());
        QCOMPARE(pathFilter->text(), QString());
        QCOMPARE(typeFilter->currentIndex(), 0);
        const QString allTypes = typeFilter->itemText(0);
        QVERIFY(!allTypes.isEmpty());
        auto visiblePaths = [](QTreeWidget *tree) {
            QStringList result;
            for (int i = 0; i < tree->topLevelItemCount(); ++i) {
                auto *item = tree->topLevelItem(i);
                if (!item->isHidden()) result.append(item->text(2));
            }
            return result;
        };
        auto verifyCount = [&](int visible, int total) {
            // This is a dedicated scope count, not a misleading new Git
            // query count or a replacement for the operation/error status.
            QCOMPARE(count->text(), QStringLiteral("可见 %1 / 共 %2").arg(visible).arg(total));
            QCOMPARE(visiblePaths(changes).size(), visible);
        };
        QCOMPARE(visiblePaths(changes), allPaths);
        verifyCount(allPaths.size(), allPaths.size());
        const auto setPath = [&](const QString &query) {
            QTest::mouseClick(pathFilter, Qt::LeftButton);
            if (!pathFilter->hasFocus()) return false;
            QTest::keySequence(pathFilter, QKeySequence::SelectAll);
            QTest::keyClick(pathFilter, Qt::Key_Backspace);
            if (!query.isEmpty()) {
                bool ascii = true;
                for (QChar ch : query) if (ch.unicode() > 127) ascii = false;
                if (ascii) {
                    QTest::keyClicks(pathFilter, query);
                } else {
                    // Native text entry for an IME-committed Unicode path,
                    // not direct production setter or display transliteration.
                    QInputMethodEvent input;
                    input.setCommitString(query);
                    QCoreApplication::sendEvent(pathFilter, &input);
                }
            }
            return pathFilter->text() == query;
        };
        const auto chooseCombo = [](QComboBox *combo, int index) {
            return chooseVcsFilterComboItem(combo, index);
        };
        const auto setType = [&](const QString &label) {
            return chooseCombo(typeFilter, typeFilter->findText(label, Qt::MatchExactly));
        };
        const int detectsBefore = backend->detectCalls();
        const auto diffsBefore = backend->diffCalls().size();
        const auto logsBefore = backend->logCalls().size();
        const auto contentsBefore = backend->contentCalls().size();

        if (mode == 0) {
            QVERIFY(setPath("ALPHA [1].txt"));
            QCOMPARE(visiblePaths(changes), QStringList({alpha}));
            verifyCount(1, initial.size());
            QVERIFY(setPath(QStringLiteral("测量 old")));
            QCOMPARE(visiblePaths(changes), QStringList({renamedTo}));
            verifyCount(1, initial.size());
            QVERIFY(setPath(QStringLiteral("新名字")));
            QCOMPARE(visiblePaths(changes), QStringList({renamedTo}));
            QVERIFY(setPath(QStringLiteral(" old.txt")));
            QCOMPARE(visiblePaths(changes), QStringList({renamedTo}));
            QVERIFY(setPath(QStringLiteral(" old.txt ")));
            QVERIFY(visiblePaths(changes).isEmpty()); // no trim, no wildcard
            verifyCount(0, initial.size());
            QVERIFY(!compare->isEnabled());
            QVERIFY(setPath(QString()));
            QCOMPARE(visiblePaths(changes), allPaths);
            verifyCount(initial.size(), initial.size());
        } else if (mode == 1) {
            for (const auto &entry : initial) {
                QVERIFY2(setType(changeLabel(entry)), qPrintable(changeLabel(entry)));
                QCOMPARE(visiblePaths(changes), QStringList({entry.path}));
                verifyCount(1, initial.size());
            }
            QVERIFY(setType(allTypes));
            QCOMPARE(visiblePaths(changes), allPaths);
            verifyCount(initial.size(), initial.size());
        } else if (mode == 2) {
            auto *renamed = changes->topLevelItem(1);
            QVERIFY(clickItem(changes, renamed));
            QVERIFY(setPath("old.txt"));
            QCOMPARE(changes->currentItem(), renamed);
            QVERIFY(renamed->isSelected() && !renamed->isHidden());
            QVERIFY(compare->isEnabled());
            QVERIFY(setType(changeLabel(initial.at(1))));
            QCOMPARE(visiblePaths(changes), QStringList({renamedTo}));
            QCOMPARE(changes->currentItem(), renamed);
            QVERIFY(compare->isEnabled());
            verifyCount(1, initial.size());
            QVERIFY(setType(changeLabel(initial.at(0))));
            verifyCount(0, initial.size());
            QVERIFY(changes->currentItem() == nullptr && changes->selectedItems().isEmpty());
            QVERIFY(!compare->isEnabled());
            QTest::mouseClick(compare, Qt::LeftButton);
            QCOMPARE(comparisons.size(), 0);
            QCOMPARE(backend->contentCalls().size(), contentsBefore);
            QVERIFY(setType(allTypes));
            QVERIFY(setPath(QString()));
            QCOMPARE(visiblePaths(changes), allPaths);
            QVERIFY(!compare->isEnabled());
            QVERIFY(changes->currentItem() == nullptr && changes->selectedItems().isEmpty());
            QVERIFY(clickItem(changes, renamed));
            QVERIFY(compare->isEnabled());
            QTest::mouseClick(compare, Qt::LeftButton);
            QTRY_COMPARE(comparisons.size(), 1);
            const auto snapshot = qvariant_cast<Comparison>(comparisons.first().at(0));
            QCOMPARE(readFile(snapshot.leftPath), FakeBackend::payload(renamedFrom, Source::at(QString(40, 'a'))));
            QCOMPARE(readFile(snapshot.rightPath), FakeBackend::payload(renamedTo, Source::workingTree()));
            QVERIFY(snapshot.lifetime);
            QCOMPARE(backend->contentCalls().size(), contentsBefore + 2);
        } else if (mode == 3) {
            QVERIFY(setPath("fresh"));
            QVERIFY(setType(changeLabel(initial.at(0))));
            verifyCount(0, initial.size());
            QVERIFY(!compare->isEnabled());
            const QVector<Change> refreshed{change("M", "fresh-A.txt"), change("A", "fresh-B.txt"),
                                             change("M", "irrelevant.txt")};
            backend->setChanges(refreshed);
            QTest::mouseClick(view.findChild<QPushButton *>("vcsRefresh"), Qt::LeftButton);
            QTRY_VERIFY(backend->diffCalls().size() > diffsBefore);
            QTRY_VERIFY(!view.isBusy());
            QCOMPARE(visiblePaths(changes), QStringList({"fresh-A.txt"}));
            verifyCount(1, refreshed.size());
            QCOMPARE(pathFilter->text(), QString("fresh"));
            QCOMPARE(typeFilter->currentText(), changeLabel(initial.at(0)));
            backend->setChanges({change("M", "other.txt"), change("A", "fresh-only-add.txt")});
            const auto beforeMode = backend->diffCalls().size();
            QVERIFY(chooseCombo(view.findChild<QComboBox *>("vcsMode"), int(VcsView::Index)));
            QTRY_VERIFY(backend->diffCalls().size() > beforeMode);
            QTRY_VERIFY(!view.isBusy());
            QCOMPARE(view.mode(), VcsView::Index);
            QCOMPARE(backend->diffCalls().last().left.kind, SourceKind::Index);
            verifyCount(0, 2);
            QVERIFY(!compare->isEnabled());
            QVERIFY(setType(allTypes));
            QCOMPARE(visiblePaths(changes), QStringList({"fresh-only-add.txt"}));
            verifyCount(1, 2);
        } else if (mode == 4) {
            auto *history = view.findChild<QTreeWidget *>("vcsCommits");
            QVERIFY(history && history->topLevelItemCount() == 2);
            auto *selectedCommit = history->currentItem();
            QVERIFY(selectedCommit);
            QVERIFY(setPath(QStringLiteral("old.txt")));
            QCOMPARE(history->currentItem(), selectedCommit);
            QCOMPARE(visiblePaths(changes), QStringList({renamedTo}));
            QCOMPARE(backend->logCalls().size(), logsBefore);
            QCOMPARE(backend->diffCalls().size(), diffsBefore);
            backend->setChanges({change("M", "next.txt"), change("R100", "moved.txt", "new-old.txt")});
            QVERIFY(clickItem(history, history->topLevelItem(1)));
            QTRY_VERIFY(backend->diffCalls().size() > diffsBefore);
            QTRY_VERIFY(!view.isBusy());
            QCOMPARE(backend->diffCalls().last().left.revision, QString("other-parent"));
            QCOMPARE(backend->diffCalls().last().right.revision, QString("other-commit"));
            QCOMPARE(visiblePaths(changes), QStringList({"moved.txt"}));
            verifyCount(1, 2);
            QCOMPARE(pathFilter->text(), QString("old.txt"));
            QCOMPARE(history->currentItem(), history->topLevelItem(1));
        } else if (mode == 5) {
            QVERIFY(setPath(QStringLiteral("outside")));
            verifyCount(0, initial.size());
            QVERIFY(!compare->isEnabled());
            QVERIFY(setPath(QStringLiteral("old.txt")));
            QCOMPARE(visiblePaths(changes), QStringList({renamedTo}));
            verifyCount(1, initial.size());
            auto otherBackend = QSharedPointer<FakeBackend>::create();
            otherBackend->setChanges(initial);
            VcsView other(directory.path(), otherBackend);
            other.resize(950, 550);
            other.show();
            QTRY_VERIFY(!other.isBusy());
            auto *otherFiles = other.findChild<QTreeWidget *>("vcsChanges");
            QVERIFY(otherFiles);
            QTRY_COMPARE(otherFiles->topLevelItemCount(), initial.size());
            auto *otherPath = other.findChild<QLineEdit *>("vcsChangePathFilter");
            auto *otherType = other.findChild<QComboBox *>("vcsChangeTypeFilter");
            auto *otherCount = other.findChild<QLabel *>("vcsChangeVisibleCount");
            QVERIFY(otherPath && otherType && otherCount);
            QCOMPARE(otherPath->text(), QString());
            QCOMPARE(otherType->currentIndex(), 0);
            QCOMPARE(visiblePaths(otherFiles), allPaths);
            QCOMPARE(otherCount->text(), QStringLiteral("可见 %1 / 共 %2").arg(initial.size()).arg(initial.size()));
            QCOMPARE(pathFilter->text(), QString("old.txt"));
            QCOMPARE(visiblePaths(changes), QStringList({renamedTo}));
        }
        if (mode != 3 && mode != 4) {
            QCOMPARE(backend->detectCalls(), detectsBefore);
            QCOMPARE(backend->diffCalls().size(), diffsBefore);
            QCOMPARE(backend->logCalls().size(), logsBefore);
            QCOMPARE(direction->text(), originalDirection);
            QCOMPARE(changes->topLevelItemCount(), initial.size());
            for (int i = 0; i < initial.size(); ++i) {
                QCOMPARE(changes->topLevelItem(i)->data(0, Qt::UserRole).toInt(), i);
                QCOMPARE(changes->topLevelItem(i)->text(2), initial.at(i).path);
            }
        }
        if (mode != 2) {
            QCOMPARE(backend->contentCalls().size(), contentsBefore);
            QCOMPARE(comparisons.size(), 0);
        }
        QVERIFY(!backend->calledOnGui.load());
    }

    void changeListFilterPreservesRealGitSources_data()
    {
        QTest::addColumn<bool>("history");
        QTest::newRow("head-working-tree") << false;
        QTest::newRow("commit-history") << true;
    }

    void changeListFilterPreservesRealGitSources()
    {
        QFETCH(bool, history);
        const QString git = QStandardPaths::findExecutable(QStringLiteral("git"));
        QVERIFY2(!git.isEmpty(), "Real Git executable is required for this integration fixture");
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        ViewGitFixture fixture(git, directory.path());
        QVERIFY2(fixture.init(), qPrintable(fixture.error));
        const QString oldName = QStringLiteral("老 名称.txt");
        const QString newName = QStringLiteral("新 名称.txt");
        const QString modified = QStringLiteral("modified.txt");
        const QString deleted = QStringLiteral("deleted.txt");
        const QString added = QStringLiteral("added.txt");
        const QByteArray renameBytes("Unchanged original rename content\nLine number two.\n");
        const auto write = [&](const QString &name, const QByteArray &bytes) {
            QFile file(directory.filePath(name));
            return file.open(QIODevice::WriteOnly | QIODevice::Truncate)
                && file.write(bytes) == bytes.size();
        };
        QVERIFY(write(oldName, renameBytes));
        QVERIFY(write(modified, "old modification\n"));
        QVERIFY(write(deleted, "deleted body\n"));
        QVERIFY2(fixture.command({"add", "-A"}), qPrintable(fixture.error));
        QVERIFY2(fixture.command({"commit", "-q", "-m", "first fixture"}), qPrintable(fixture.error));
        QByteArray firstHead;
        QVERIFY2(fixture.command({"rev-parse", "HEAD"}, &firstHead), qPrintable(fixture.error));
        QVERIFY2(fixture.command({"mv", "--", oldName, newName}), qPrintable(fixture.error));
        QVERIFY(write(modified, "new modification\n"));
        QVERIFY(QFile::remove(directory.filePath(deleted)));
        QVERIFY(write(added, "new body\n"));
        if (history) {
            QVERIFY2(fixture.command({"add", "-A"}), qPrintable(fixture.error));
            QVERIFY2(fixture.command({"commit", "-q", "-m", "second fixture"}), qPrintable(fixture.error));
        }
        QByteArray head, index, status;
        QVERIFY2(fixture.command({"rev-parse", "HEAD"}, &head), qPrintable(fixture.error));
        QVERIFY2(fixture.command({"ls-files", "--stage", "-z"}, &index), qPrintable(fixture.error));
        QVERIFY2(fixture.command({"status", "--porcelain=v1", "-z"}, &status), qPrintable(fixture.error));
        VcsView view(directory.path());
        if (history) view.setMode(VcsView::History);
        view.resize(1050, 600);
        view.show();
        view.activateWindow();
        QVERIFY(QTest::qWaitForWindowActive(&view));
        auto *changes = view.findChild<QTreeWidget *>("vcsChanges");
        auto *compare = view.findChild<QPushButton *>("vcsCompare");
        QVERIFY(changes && compare);
        QTRY_COMPARE_WITH_TIMEOUT(changes->topLevelItemCount(), 4, 10000);
        QTRY_VERIFY_WITH_TIMEOUT(!view.isBusy(), 10000);
        auto *renamed = static_cast<QTreeWidgetItem *>(nullptr);
        for (int i = 0; i < changes->topLevelItemCount(); ++i) {
            auto *item = changes->topLevelItem(i);
            if (item->text(2) == newName) renamed = item;
        }
        QVERIFY(renamed);
        QCOMPARE(renamed->text(1), oldName);
        QCOMPARE(renamed->text(0), changeLabel(change("R100")));
        auto *pathFilter = view.findChild<QLineEdit *>("vcsChangePathFilter");
        auto *typeFilter = view.findChild<QComboBox *>("vcsChangeTypeFilter");
        auto *count = view.findChild<QLabel *>("vcsChangeVisibleCount");
        QVERIFY2(pathFilter && typeFilter && count, "Missing real Git change-list filters");
        QTest::mouseClick(pathFilter, Qt::LeftButton);
        QVERIFY(pathFilter->hasFocus());
        QInputMethodEvent input;
        input.setCommitString(oldName);
        QCoreApplication::sendEvent(pathFilter, &input);
        QCOMPARE(pathFilter->text(), oldName);
        const int renameType = typeFilter->findText(changeLabel(change("R100")), Qt::MatchExactly);
        QVERIFY(renameType > 0);
        QVERIFY(chooseVcsFilterComboItem(typeFilter, renameType));
        QCOMPARE(count->text(), QStringLiteral("可见 1 / 共 4"));
        for (int i = 0; i < changes->topLevelItemCount(); ++i)
            QCOMPARE(changes->topLevelItem(i)->isHidden(), changes->topLevelItem(i) != renamed);
        changes->scrollToItem(renamed, QAbstractItemView::EnsureVisible);
        const auto position = changes->visualItemRect(renamed).center();
        QVERIFY(changes->viewport()->rect().contains(position));
        QVERIFY(changes->itemAt(position) == renamed);
        QTest::mouseClick(changes->viewport(), Qt::LeftButton, Qt::NoModifier, position);
        QVERIFY(changes->currentItem() == renamed && renamed->isSelected());
        QVERIFY(compare->isEnabled());
        QSignalSpy comparisons(&view, &VcsView::compareRequested);
        QTest::mouseClick(compare, Qt::LeftButton);
        QTRY_COMPARE_WITH_TIMEOUT(comparisons.size(), 1, 10000);
        const auto snapshot = qvariant_cast<Comparison>(comparisons.first().at(0));
        QVERIFY(snapshot.lifetime);
        QCOMPARE(readFile(snapshot.leftPath), renameBytes);
        QCOMPARE(readFile(snapshot.rightPath), renameBytes);
        QVERIFY(snapshot.leftLabel.contains(QString::fromLatin1(firstHead.trimmed().left(12))));
        QVERIFY(snapshot.leftLabel.endsWith(oldName));
        QVERIFY(snapshot.rightLabel.endsWith(newName));
        if (history) QVERIFY(snapshot.rightLabel.contains(QString::fromLatin1(head.trimmed().left(12))));
        else QVERIFY(snapshot.rightLabel.contains(QStringLiteral("工作副本")));
        QVERIFY(!QFileInfo::exists(directory.filePath(oldName)));
        QVERIFY(!QFileInfo::exists(directory.filePath(deleted)));
        QCOMPARE(readFile(directory.filePath(newName)), renameBytes);
        QCOMPARE(readFile(directory.filePath(modified)), QByteArray("new modification\n"));
        QCOMPARE(readFile(directory.filePath(added)), QByteArray("new body\n"));
        QByteArray after;
        QVERIFY2(fixture.command({"rev-parse", "HEAD"}, &after), qPrintable(fixture.error));
        QCOMPARE(after, head);
        QVERIFY2(fixture.command({"ls-files", "--stage", "-z"}, &after), qPrintable(fixture.error));
        QCOMPARE(after, index);
        QVERIFY2(fixture.command({"status", "--porcelain=v1", "-z"}, &after), qPrintable(fixture.error));
        QCOMPARE(after, status);
    }

    void cancelAndRefreshIgnoreLateResults()
    {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        auto backend = QSharedPointer<FakeBackend>::create();
        backend->setChanges({change("M", "stale.txt")});
        backend->blockNextDiff.store(true);
        VcsView view(directory.path(), backend);
        QSignalSpy errors(&view, &VcsView::errorOccurred);
        QTRY_VERIFY(backend->blockedEntered.load());
        QVERIFY(view.isBusy());
        view.cancel();
        QVERIFY(!view.isBusy());
        QTRY_VERIFY(backend->cancellationObserved.load());
        backend->setChanges({change("M", "fresh.txt")});
        QTemporaryDir replacement;
        QVERIFY(replacement.isValid());
        view.setPath(replacement.path());
        auto *changes = view.findChild<QTreeWidget *>("vcsChanges");
        QTRY_COMPARE(changes->topLevelItemCount(), 1);
        QTRY_COMPARE(changes->topLevelItem(0)->text(2), QString("fresh.txt"));
        QTRY_VERIFY(!view.isBusy());
        QCOMPARE(backend->diffCalls().last().root, replacement.path());
        backend->releaseBlocked.store(true);
        QTRY_VERIFY(backend->blockedExited.load());
        QTest::qWait(50); // Allow the old worker's queued completion to be delivered.
        QCOMPARE(changes->topLevelItemCount(), 1);
        QCOMPARE(changes->topLevelItem(0)->text(2), QString("fresh.txt"));
        QVERIFY(errors.isEmpty());
    }

    void destroyingViewCancelsOutstandingWorker()
    {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        auto backend = QSharedPointer<FakeBackend>::create();
        backend->setChanges({change("M")});
        backend->blockNextDiff.store(true);
        QScopedPointer<VcsView> view(new VcsView(directory.path(), backend));
        QTRY_VERIFY(backend->blockedEntered.load());
        view.reset();
        QTRY_VERIFY(backend->cancellationObserved.load());
        backend->releaseBlocked.store(true);
        QTRY_VERIFY(backend->blockedExited.load());
        QTest::qWait(50); // A queued completion must not dereference the deleted widget.
    }
};

QTEST_MAIN(VcsViewTests)
#include "tst_vcsview.moc"
