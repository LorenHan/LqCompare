#include <QtTest>
#include <QComboBox>
#include <QDir>
#include <QElapsedTimer>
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
                                const std::atomic_bool *) const override
    {
        recordThread();
        QMutexLocker lock(&mutex);
        logs.append(query);
        if (query.limit == 1) {
            Commit resolved;
            resolved.id = "resolved:" + query.revision;
            return {{resolved}, {}};
        }
        return {commits.mid(query.skip, query.limit), {}};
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
        content.exists = source.kind != SourceKind::Empty;
        content.bytes = payload(path, source);
        content.label = sourceLabel(source) + ":" + path;
        content.objectId = "fake-object";
        return {content, {}};
    }
    Result<QVector<Reference>> references(const Repository &, const std::atomic_bool *) const override
    { recordThread(); return {}; }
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
    void setCommits(QVector<Commit> value)
    { QMutexLocker lock(&mutex); commits = std::move(value); }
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

private:
    void recordThread() const
    { if (QThread::currentThread() == guiThread) calledOnGui.store(true); }
    QThread *const guiThread;
    mutable QMutex mutex;
    bool hasHead = true;
    QString fixedRoot;
    Error unavailable, detectionError, diffError;
    QVector<Change> changes;
    QVector<Commit> commits;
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
        QTest::mouseClick(more, Qt::LeftButton);
        QTRY_COMPARE(list->topLevelItemCount(), 105);
        QTRY_VERIFY(!view.isBusy());
        QCOMPARE(backend->logCalls().size(), 2);
        QCOMPARE(backend->logCalls().last().skip, 100);
        QCOMPARE(backend->logCalls().last().limit, 100);
        QCOMPARE(list->currentItem(), selected);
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
