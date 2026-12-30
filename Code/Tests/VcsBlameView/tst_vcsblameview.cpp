#include <QtTest>
#include <QAbstractItemModel>
#include <QApplication>
#include <QBrush>
#include <QCheckBox>
#include <QComboBox>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QItemSelectionModel>
#include <QKeySequence>
#include <QLabel>
#include <QLineEdit>
#include <QMutex>
#include <QMutexLocker>
#include <QPlainTextEdit>
#include <QProcess>
#include <QProcessEnvironment>
#include <QPushButton>
#include <QScopedPointer>
#include <QStandardPaths>
#include <QStyle>
#include <QStyleOptionButton>
#include <QTableView>
#include <QTemporaryDir>
#include <QThread>
#include <QWindow>
#include <atomic>
#include <cmath>
#include "blameview.h"

using namespace LqCompare;
using namespace LqCompare::Vcs;

namespace {
const QString Snapshot = QString(40, 'f');
const QString Origin = QString(40, 'a');
const QString Parent = QString(40, 'b');
const QString Other = QString(40, 'c');
const QString Topic = QString(40, 'd');

struct BlameCall { QString path, revision; };
struct ContentCall { QString path; Source source; };
struct DiffCall { Source left, right; };

Commit commit(const QString &id, const QStringList &parents = {})
{
    Commit value;
    value.id = id;
    value.parents = parents;
    value.author = QStringLiteral("Alice");
    value.email = QStringLiteral("alice@example.invalid");
    value.subject = QStringLiteral("Fixture subject");
    value.message = QStringLiteral("Fixture subject\n\nFull fixture message.");
    value.date = QDateTime::fromSecsSinceEpoch(1700000000, Qt::UTC);
    return value;
}

BlameLine line(const QString &id, const QString &author, int finalLine, const QString &path = QStringLiteral("src/original.cpp"))
{
    BlameLine value;
    value.commit = id;
    value.author = author;
    value.text = QStringLiteral("text at line %1").arg(finalLine);
    value.originalLine = finalLine + 10;
    value.finalLine = finalLine;
    value.date = QDateTime::fromSecsSinceEpoch(1700000000 - finalLine * 86400, Qt::UTC);
    value.originalPath = path;
    value.email = author.toLower() + QStringLiteral("@example.invalid");
    value.summary = QStringLiteral("Summary for line %1").arg(finalLine);
    return value;
}

QVector<BlameLine> exampleLines()
{
    return {line(Origin, "Alice", 1), line(Origin, "Alice", 2),
            line(Origin, "Alice", 3, "src/other.cpp"),
            line(Other, "Bob", 4, "src/current.cpp"), line(Other, "Bob", 5, "src/current.cpp"),
            line(Origin, "Alice", 6), line(Parent, "Carol", 7, "src/current.cpp")};
}

// Each backend call is recorded at its actual boundary, including availability.
// A deliberately uncooperative blocked blame returns obsolete rows after cancel.
class FakeBackend final : public Backend {
public:
    explicit FakeBackend(QString root) : root(std::move(root)), guiThread(QCoreApplication::instance()->thread())
    {
        revisionCommits.insert("HEAD", commit(Snapshot, {Parent}));
        revisionCommits.insert("topic", commit(Topic, {Parent}));
        revisionCommits.insert(Origin, commit(Origin, {Parent}));
        revisionCommits.insert(Other, commit(Other, {Parent}));
        revisionCommits.insert(Parent, commit(Parent));
        currentContent.exists = true;
        currentContent.bytes = "one\ntwo\nthree\nfour\nfive\nsix\nseven\n";
        lines = exampleLines();
        changes.append({QStringLiteral("src/original.cpp"), {}, QStringLiteral("M"), false});
    }

    Error availability() const override
    { recordThread(); QMutexLocker lock(&mutex); return unavailable; }

    Result<Repository> detectRepo(const QString &path, const std::atomic_bool *) const override
    {
        recordThread();
        QMutexLocker lock(&mutex);
        detectedPaths.append(path);
        Repository repository;
        repository.root = root;
        repository.gitDirectory = root + "/.git";
        repository.commonDirectory = repository.gitDirectory;
        repository.hasHead = hasHead;
        repository.head = hasHead ? Snapshot : QString();
        repository.branch = "main";
        return {repository, detectionError};
    }

    Result<QVector<Change>> status(const Repository &, const std::atomic_bool *) const override
    { recordThread(); return {}; }

    Result<QVector<Commit>> log(const Repository &, const LogQuery &query, const std::atomic_bool *) const override
    {
        recordThread();
        QMutexLocker lock(&mutex);
        logQueries.append(query);
        if (logError.isError()) return {{}, logError};
        if (!hasHead && query.revision == QStringLiteral("HEAD"))
            return {{}, {ErrorCode::NoHead, QStringLiteral("仓库尚无 HEAD"), {}}};
        if (revisionCommits.contains(query.revision)) return {{revisionCommits.value(query.revision)}, {}};
        if (query.revision == Snapshot || query.revision == Topic) return {{commit(query.revision, {Parent})}, {}};
        return {{}, {ErrorCode::InvalidRevision, QStringLiteral("修订不存在"), query.revision}};
    }

    Result<QVector<Change>> diff(const Repository &, const Source &left, const Source &right,
                                const std::atomic_bool *) const override
    {
        recordThread();
        QMutexLocker lock(&mutex);
        diffRequests.append({left, right});
        return {changes, diffError};
    }

    Result<FileContent> catFile(const Repository &, const QString &path, const Source &source,
                                const std::atomic_bool *) const override
    {
        recordThread();
        QMutexLocker lock(&mutex);
        contentRequests.append({path, source});
        if (contentError.isError()) return {{}, contentError};
        if (source.kind == SourceKind::Empty) return {};
        FileContent content = currentContent;
        content.label = sourceLabel(source) + ':' + path;
        content.objectId = source.revision;
        if (source.revision != Snapshot && source.revision != Topic)
            content.bytes = payload(path, source);
        return {content, {}};
    }

    Result<QVector<Reference>> references(const Repository &, const std::atomic_bool *) const override
    { recordThread(); return {}; }

    Result<QVector<BlameLine>> blame(const Repository &, const QString &path, const QString &revision,
                                    const std::atomic_bool *cancel) const override
    {
        recordThread();
        Result<QVector<BlameLine>> result;
        {
            QMutexLocker lock(&mutex);
            blameRequests.append({path, revision});
            result = {lines, blameError};
        }
        if (blockNextBlame.exchange(false)) {
            blockedEntered.store(true);
            QElapsedTimer timer;
            timer.start();
            while (!releaseBlocked.load() && timer.elapsed() < 5000) {
                if (cancel && cancel->load()) cancellationObserved.store(true);
                QThread::msleep(2);
            }
            blockedExited.store(true);
        }
        return result;
    }

    static QByteArray payload(const QString &path, const Source &source)
    { return (path + QStringLiteral(" @ ") + source.revision + '\n').toUtf8(); }

    void setLines(QVector<BlameLine> value) { QMutexLocker lock(&mutex); lines = std::move(value); }
    void setChanges(QVector<Change> value) { QMutexLocker lock(&mutex); changes = std::move(value); }
    void setCommit(const Commit &value) { QMutexLocker lock(&mutex); revisionCommits.insert(value.id, value); }
    void setHead(bool value) { QMutexLocker lock(&mutex); hasHead = value; }
    void setUnavailable(const Error &value) { QMutexLocker lock(&mutex); unavailable = value; }
    void setDetectionError(const Error &value) { QMutexLocker lock(&mutex); detectionError = value; }
    void setLogError(const Error &value) { QMutexLocker lock(&mutex); logError = value; }
    void setBlameError(const Error &value) { QMutexLocker lock(&mutex); blameError = value; }
    void setContent(const FileContent &value) { QMutexLocker lock(&mutex); currentContent = value; }
    void setContentError(const Error &value) { QMutexLocker lock(&mutex); contentError = value; }
    QVector<BlameCall> blameCalls() const { QMutexLocker lock(&mutex); return blameRequests; }
    QVector<ContentCall> contentCalls() const { QMutexLocker lock(&mutex); return contentRequests; }
    QVector<DiffCall> diffCalls() const { QMutexLocker lock(&mutex); return diffRequests; }
    QVector<LogQuery> logCalls() const { QMutexLocker lock(&mutex); return logQueries; }
    QStringList detectCalls() const { QMutexLocker lock(&mutex); return detectedPaths; }

    mutable std::atomic_bool calledOnGui{false}, blockNextBlame{false}, releaseBlocked{false},
        blockedEntered{false}, blockedExited{false}, cancellationObserved{false};

private:
    void recordThread() const { if (QThread::currentThread() == guiThread) calledOnGui.store(true); }
    QString root;
    QThread *const guiThread;
    mutable QMutex mutex;
    bool hasHead = true;
    QVector<BlameLine> lines;
    QVector<Change> changes;
    FileContent currentContent;
    QHash<QString, Commit> revisionCommits;
    Error unavailable, detectionError, logError, contentError, blameError, diffError;
    mutable QStringList detectedPaths;
    mutable QVector<BlameCall> blameRequests;
    mutable QVector<ContentCall> contentRequests;
    mutable QVector<DiffCall> diffRequests;
    mutable QVector<LogQuery> logQueries;
};

struct Fixture {
    QTemporaryDir directory;
    QSharedPointer<FakeBackend> backend;
    QString path;
    Fixture()
    {
        if (!directory.isValid()) qFatal("temporary fixture directory failed");
        QDir().mkpath(directory.filePath("src"));
        path = directory.filePath("src/current.cpp");
        QFile file(path);
        if (!file.open(QIODevice::WriteOnly) || file.write("one\ntwo\nthree\nfour\nfive\nsix\nseven\n") < 0)
            qFatal("fixture write failed");
        backend = QSharedPointer<FakeBackend>::create(QFileInfo(directory.path()).canonicalFilePath());
    }
};

QTableView *table(BlameView &view) { return view.findChild<QTableView *>("blameLines"); }
QLabel *status(BlameView &view) { return view.findChild<QLabel *>("blameStatus"); }
void unfold(BlameView &view) { view.findChild<QCheckBox *>("blameFoldBlocks")->setChecked(false); }
void selectRow(BlameView &view, int row)
{
    table(view)->setCurrentIndex(table(view)->model()->index(row, 0));
    table(view)->selectRow(row);
}
// Drive actual native view input, rather than setting the model/current
// index or combo values. The selected row must be under the viewport hit.
bool clickBlameLine(BlameView &view, int finalLine)
{
    auto *grid = table(view);
    for (int row = 0; row < grid->model()->rowCount(); ++row) {
        const auto index = grid->model()->index(row, 1);
        if (index.data(Qt::UserRole).toInt() != finalLine) continue;
        grid->scrollTo(index, QAbstractItemView::EnsureVisible);
        const QRect hit = grid->visualRect(index).intersected(grid->viewport()->rect());
        if (hit.isEmpty() || grid->indexAt(hit.center()) != index) return false;
        QTest::mouseClick(grid->viewport(), Qt::LeftButton, Qt::NoModifier, hit.center());
        return grid->currentIndex().row() == row && grid->selectionModel()->isSelected(index);
    }
    return false;
}

int selectedBlameSpanStart(BlameView &view)
{
    auto *grid = table(view);
    const QModelIndex index = grid->currentIndex();
    return index.isValid() && grid->selectionModel()->isSelected(index)
        ? index.data(Qt::UserRole).toInt() : -1;
}

bool chooseBlameCombo(BlameView &view, QComboBox *combo, int row)
{
    // Diagnostic only: capture native states in memory at the same event
    // boundaries and print after the original outcome is known. Do not
    // insert settling, activation, focus changes or a second gesture.
    struct Trace {
        QStringList lines;
        bool ok = false;
        ~Trace() {
            qInfo() << "BLAME-COMBO outcome" << ok;
            for (const auto &line : lines) qInfo().noquote() << "BLAME-COMBO" << line;
        }
    } trace;
    const auto capture = [&](const QString &stage, QAbstractItemView *popup = nullptr,
                             QSignalSpy *activated = nullptr, QSignalSpy *changed = nullptr) {
        QString data;
        {
            QDebug log(&data);
            log.noquote() << stage << "requested row=" << row << "owner rect=" << view.rect()
                << "owner active=" << view.isActiveWindow()
                << "app active/focus/popup=" << QApplication::activeWindow() << QApplication::focusWidget()
                << QApplication::activePopupWidget() << "native focus window=" << QGuiApplication::focusWindow()
                << "owner native active=" << (view.windowHandle() && view.windowHandle()->isActive());
            if (combo) {
                const QPoint center = combo->mapTo(&view, combo->rect().center());
                log << "combo=" << combo->objectName() << "index/count/data=" << combo->currentIndex()
                    << combo->count() << combo->itemData(row) << "visible/enabled/focus=" << combo->isVisible()
                    << combo->isEnabled() << combo->hasFocus() << "owner hit=" << view.childAt(center)
                    << "combo rect/visible=" << combo->rect() << combo->visibleRegion().boundingRect();
            }
            if (popup) {
                log << "popup visible/focus=" << popup->isVisible() << popup->hasFocus()
                    << "popup index=" << popup->currentIndex()
                    << "popup window/active=" << popup->window()
                    << (popup->window()->windowHandle() && popup->window()->windowHandle()->isActive())
                    << "popup viewport=" << popup->viewport()->rect();
            }
            if (activated && changed)
                log << "activated/changed=" << activated->size() << changed->size()
                    << (activated->isEmpty() ? QVariantList() : activated->first())
                    << (changed->isEmpty() ? QVariantList() : changed->first());
        }
        trace.lines.append(data);
    };
    const bool validCombo = combo && row >= 0 && row < combo->count() && combo->isVisible() && combo->isEnabled();
    const bool alreadySelected = validCombo && combo->currentIndex() == row;
    capture(validCombo ? QStringLiteral("preconditions satisfied") : QStringLiteral("preconditions failed"));
    if (!validCombo) return false;
    if (alreadySelected) { trace.ok = true; return true; }
    view.activateWindow();
    const bool ownerActive = QTest::qWaitForWindowActive(&view);
    const int original = ownerActive ? combo->currentIndex() : -1;
    capture(ownerActive ? QStringLiteral("owner activation accepted") : QStringLiteral("owner activation failed"));
    if (!ownerActive) return false;
    QSignalSpy activated(combo, QOverload<int>::of(&QComboBox::activated));
    QSignalSpy changed(combo, QOverload<int>::of(&QComboBox::currentIndexChanged));
    QTest::mouseClick(combo, Qt::LeftButton);
    auto *popup = combo->view();
    QApplication::processEvents();
    const bool popupReady = popup && popup->isVisible() && popup->hasFocus();
    capture(popupReady ? QStringLiteral("popup ready after original event processing")
                       : QStringLiteral("popup not ready after original event processing"), popup, &activated, &changed);
    if (!popupReady) return false;
    const auto pending = [&] {
        return popup->isVisible() && popup->hasFocus() && combo->currentIndex() == original
            && activated.isEmpty() && changed.isEmpty();
    };
    QTest::keyClick(popup, Qt::Key_Home);
    const bool homeAccepted = pending() && popup->currentIndex().row() == 0;
    capture(homeAccepted ? QStringLiteral("Home accepted") : QStringLiteral("Home failed"),
            popup, &activated, &changed);
    if (!homeAccepted) return false;
    for (int step = 1; step <= row; ++step) {
        QTest::keyClick(popup, Qt::Key_Down);
        const bool downAccepted = pending() && popup->currentIndex().row() == step;
        capture(QStringLiteral("Down %1 %2").arg(step).arg(downAccepted ? QStringLiteral("accepted")
                                                                      : QStringLiteral("failed")),
                popup, &activated, &changed);
        if (!downAccepted) return false;
    }
    QApplication::processEvents();
    const QModelIndex index = combo->model()->index(row, combo->modelColumn(), combo->rootModelIndex());
    const QRect hit = popup->visualRect(index).intersected(popup->viewport()->rect());
    // Preserve the original short-circuit and evaluate the actual hit
    // exactly once, only if the old preceding conditions permit it.
    const bool indexAtEvaluated = pending() && popup->currentIndex() == index && !hit.isEmpty();
    QModelIndex actualIndex;
    if (indexAtEvaluated) actualIndex = popup->indexAt(hit.center());
    const bool targetAccepted = indexAtEvaluated && actualIndex == index;
    capture(targetAccepted ? QStringLiteral("target accepted") : QStringLiteral("target failed"),
            popup, &activated, &changed);
    {
        QString data;
        {
            QDebug log(&data);
            log << "target index" << index << "hit rect" << hit << "indexAt evaluated" << indexAtEvaluated;
            if (indexAtEvaluated) log << "actual indexAt" << actualIndex;
            else log << "indexAt not evaluated";
        }
        trace.lines.append(data);
    }
    if (!targetAccepted) return false;
    QTest::keyClick(popup, Qt::Key_Return);
    trace.ok = combo->currentIndex() == row && !popup->isVisible()
        && activated.size() == 1 && activated.first().first().toInt() == row
        && changed.size() == 1 && changed.first().first().toInt() == row;
    capture(trace.ok ? QStringLiteral("Return accepted") : QStringLiteral("Return failed"),
            popup, &activated, &changed);
    return trace.ok;
}

bool typeBlamePrefix(BlameView &view, QLineEdit *edit, const QString &value)
{
    if (!edit || !edit->isVisible() || !edit->isEnabled()) return false;
    view.activateWindow();
    if (!QTest::qWaitForWindowActive(&view)) return false;
    QTest::mouseClick(edit, Qt::LeftButton);
    QApplication::processEvents();
    if (!edit->hasFocus()) return false;
    QTest::keySequence(edit, QKeySequence::SelectAll);
    if (value.isEmpty()) QTest::keyClick(edit, Qt::Key_Backspace);
    else QTest::keyClicks(edit, value);
    return edit->text() == value;
}

bool clickBlameFold(QCheckBox *fold, bool checked)
{
    if (!fold || !fold->isVisible() || !fold->isEnabled() || fold->isChecked() == checked) return false;
    QStyleOptionButton option;
    option.initFrom(fold);
    option.text = fold->text();
    const QRect indicator = fold->style()->subElementRect(QStyle::SE_CheckBoxIndicator, &option, fold);
    if (indicator.isEmpty() || !fold->rect().contains(indicator.center())) return false;
    QTest::mouseClick(fold, Qt::LeftButton, Qt::NoModifier, indicator.center());
    return fold->isChecked() == checked;
}

// Only the synthetic temporary repository is changed, with system/global
// config and inherited GIT_* environment deliberately excluded.
class BlameGitFixture {
public:
    BlameGitFixture(QString executable, QString root) : git(std::move(executable)), path(std::move(root)) {}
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
        error = QString::fromUtf8(process.readAllStandardError());
        return finished && process.exitStatus() == QProcess::NormalExit && process.exitCode() == 0;
    }
    bool init()
    {
        return command({"init", "-q", "--template="})
            && command({"config", "commit.gpgSign", "false"})
            && command({"config", "core.autocrlf", "false"});
    }
    QString commit(const QByteArray &bytes, const QString &author, const QString &message)
    {
        {
            QFile file(QDir(path).filePath("source.cpp"));
            if (!file.open(QIODevice::WriteOnly) || file.write(bytes) != bytes.size()) return {};
        }
        QByteArray head;
        if (!command({"add", "--", "source.cpp"})
            || !command({"-c", QStringLiteral("user.name=") + author,
                         "-c", QStringLiteral("user.email=") + author.toLower() + QStringLiteral("@example.invalid"),
                         "commit", "-q", "-m", message})
            || !command({"rev-parse", "HEAD"}, &head)) return {};
        return QString::fromLatin1(head).trimmed();
    }
    const QString git, path;
    QString error;
};

QVector<int> lineNumbers(BlameView &view)
{
    QVector<int> value;
    for (int row = 0; row < table(view)->model()->rowCount(); ++row)
        value.append(table(view)->model()->index(row, 0).data(Qt::UserRole).toInt());
    return value;
}
QByteArray readFile(const QString &path)
{
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) return "<unreadable snapshot>";
    return file.readAll();
}
double luminance(const QColor &color)
{
    auto channel = [](double value) { return value <= 0.04045 ? value / 12.92 : std::pow((value + 0.055) / 1.055, 2.4); };
    return 0.2126 * channel(color.redF()) + 0.7152 * channel(color.greenF()) + 0.0722 * channel(color.blueF());
}
QColor roleColor(const QVariant &value)
{
    if (value.canConvert<QBrush>()) return qvariant_cast<QBrush>(value).color();
    if (value.canConvert<QColor>()) return qvariant_cast<QColor>(value);
    return {};
}
}

class VcsBlameViewTests : public QObject {
    Q_OBJECT
private slots:
    void initTestCase() { qRegisterMetaType<Comparison>(); }

    void resolvesRevisionAndPreservesMetadataOffGuiThread()
    {
        Fixture fixture;
        BlameView view(fixture.path, fixture.backend);
        QVERIFY(table(view));
        QTRY_VERIFY(!fixture.backend->blameCalls().isEmpty());
        QTRY_VERIFY(!view.isBusy());
        unfold(view);
        QCOMPARE(table(view)->model()->rowCount(), 7);
        QCOMPARE(table(view)->model()->columnCount(), 6);
        QCOMPARE(fixture.backend->blameCalls().last().path, QStringLiteral("src/current.cpp"));
        QCOMPARE(fixture.backend->blameCalls().last().revision, Snapshot);
        QCOMPARE(int(fixture.backend->contentCalls().first().source.kind), int(SourceKind::Revision));
        QCOMPARE(fixture.backend->contentCalls().first().source.revision, Snapshot);
        QCOMPARE(lineNumbers(view), QVector<int>({1, 2, 3, 4, 5, 6, 7}));
        QCOMPARE(table(view)->model()->index(0, 5).data().toString(), QStringLiteral("text at line 1"));
        selectRow(view, 0);
        const QString details = view.findChild<QPlainTextEdit *>("blameDetails")->toPlainText();
        QVERIFY(details.contains(Origin));
        QVERIFY(details.contains("alice@example.invalid"));
        QVERIFY(details.contains("src/original.cpp"));
        const QString tooltip = table(view)->model()->index(0, 2).data(Qt::ToolTipRole).toString();
        QVERIFY(tooltip.contains(Origin));
        QVERIFY(tooltip.contains("Summary for line 1"));
        QVERIFY(!fixture.backend->calledOnGui.load());

        view.setRevision("topic");
        QTRY_COMPARE(fixture.backend->blameCalls().size(), 2);
        QTRY_VERIFY(!view.isBusy());
        QCOMPARE(fixture.backend->blameCalls().last().revision, Topic);
        QCOMPARE(view.revision(), QStringLiteral("topic"));
    }

    void authorAndCommitFiltersRetainOriginalLineNumbers()
    {
        Fixture fixture;
        BlameView view(fixture.path, fixture.backend);
        QTRY_VERIFY(!fixture.backend->blameCalls().isEmpty());
        QTRY_VERIFY(!view.isBusy());
        unfold(view);
        auto *authors = view.findChild<QComboBox *>("blameAuthorFilter");
        auto *commits = view.findChild<QLineEdit *>("blameCommitFilter");
        QVERIFY(authors && commits);
        const int bob = authors->findText(QStringLiteral("Bob"));
        QVERIFY(bob > 0);
        authors->setCurrentIndex(bob);
        QTRY_COMPARE(lineNumbers(view), QVector<int>({4, 5}));
        commits->setText(Origin.left(8));
        QTRY_COMPARE(table(view)->model()->rowCount(), 0);
        QVERIFY(!view.findChild<QPushButton *>("blameOpenRevision")->isEnabled());
        authors->setCurrentIndex(0);
        QTRY_COMPARE(lineNumbers(view), QVector<int>({1, 2, 3, 6}));
        commits->clear();
        QTRY_COMPARE(table(view)->model()->rowCount(), 7);
        QCOMPARE(fixture.backend->blameCalls().size(), 1);
    }

    void foldingUsesContiguousCommitAndOriginalPathBlocks()
    {
        Fixture fixture;
        BlameView view(fixture.path, fixture.backend);
        QTRY_VERIFY(!fixture.backend->blameCalls().isEmpty());
        QTRY_VERIFY(!view.isBusy());
        auto *fold = view.findChild<QCheckBox *>("blameFoldBlocks");
        QVERIFY(fold);
        fold->setChecked(true);
        QTRY_COMPARE(lineNumbers(view), QVector<int>({1, 3, 4, 6, 7}));
        QVERIFY(!table(view)->model()->index(0, 0).data().toString().isEmpty());
        selectRow(view, 2);
        QSignalSpy revisions(&view, &BlameView::revisionRequested);
        view.showSelectedRevision();
        QCOMPARE(revisions.size(), 1);
        QCOMPARE(revisions.first().at(1).toString(), Other);
        QCOMPARE(revisions.first().at(3).toInt(), 14);
        fold->setChecked(false);
        QTRY_COMPARE(table(view)->model()->rowCount(), 7);
    }

    void localBlameFiltersAndFoldingPreserveLineProvenance_data()
    {
        QTest::addColumn<int>("mode");
        QTest::newRow("fold-later-interior-row-revision-and-parent") << 0;
        QTest::newRow("author-removes-selection-no-substitute-or-clear-fallback") << 1;
        QTest::newRow("commit-removes-selection-no-substitute-or-clear-fallback") << 2;
        QTest::newRow("folded-interior-survives-author-and-commit-filters") << 3;
        QTest::newRow("surviving-unfolded-selection-and-color-control") << 4;
        QTest::newRow("explicit-folded-block-selects-first-line-control") << 5;
    }

    void localBlameFiltersAndFoldingPreserveLineProvenance()
    {
        QFETCH(int, mode);
        Fixture fixture;
        fixture.backend->setChanges({
            {QStringLiteral("src/original.cpp"), {}, QStringLiteral("M"), false},
            {QStringLiteral("src/current.cpp"), {}, QStringLiteral("M"), false},
            {QStringLiteral("src/other.cpp"), {}, QStringLiteral("M"), false}
        });
        const QByteArray original = readFile(fixture.path);
        BlameView view(fixture.path, fixture.backend);
        view.resize(1150, 680);
        view.show();
        view.activateWindow();
        QVERIFY(QTest::qWaitForWindowActive(&view));
        auto *grid = table(view);
        auto *authors = view.findChild<QComboBox *>("blameAuthorFilter");
        auto *prefix = view.findChild<QLineEdit *>("blameCommitFilter");
        auto *fold = view.findChild<QCheckBox *>("blameFoldBlocks");
        auto *color = view.findChild<QComboBox *>("blameColorMode");
        auto *open = view.findChild<QPushButton *>("blameOpenRevision");
        auto *compare = view.findChild<QPushButton *>("blameCompareParent");
        auto *details = view.findChild<QPlainTextEdit *>("blameDetails");
        QVERIFY(grid && authors && prefix && fold && color && open && compare && details);
        QTRY_COMPARE(grid->model()->rowCount(), 7);
        QTRY_VERIFY(!view.isBusy());
        QVERIFY(!fold->isChecked() && open->isEnabled() && compare->isEnabled());
        QCOMPARE(selectedBlameSpanStart(view), 1); // fresh-result existing selection
        const int alice = authors->findData(QStringLiteral("Alice"));
        const int bob = authors->findData(QStringLiteral("Bob"));
        QVERIFY(alice > 0 && bob > 0);
        const int logsBefore = fixture.backend->logCalls().size();
        const int contentBefore = fixture.backend->contentCalls().size();
        const int diffsBefore = fixture.backend->diffCalls().size();
        QSignalSpy revisions(&view, &BlameView::revisionRequested);
        QSignalSpy comparisons(&view, &BlameView::compareRequested);
        QSignalSpy errors(&view, &BlameView::errorOccurred);

        QVERIFY(clickBlameLine(view, 5));
        QCOMPARE(selectedBlameSpanStart(view), 5);
        QVERIFY(details->toPlainText().contains(Other) && details->toPlainText().contains(QStringLiteral("原始行：15")));
        if (mode == 1 || mode == 2) {
            if (mode == 1) {
                QVERIFY(chooseBlameCombo(view, authors, alice));
                QCOMPARE(lineNumbers(view), QVector<int>({1, 2, 3, 6}));
            } else {
                QVERIFY(typeBlamePrefix(view, prefix, Origin.left(8)));
                QCOMPARE(lineNumbers(view), QVector<int>({1, 2, 3, 6}));
            }
            // Exercise the real user-facing actions when the old product
            // wrongly leaves them enabled. Capture the wrong request, not
            // merely the changed row index. A fixed view offers neither.
            const bool openEnabled = open->isEnabled(), compareEnabled = compare->isEnabled();
            const int observed = selectedBlameSpanStart(view);
            view.activateWindow();
            QVERIFY(QTest::qWaitForWindowActive(&view));
            if (openEnabled) QTest::mouseClick(open, Qt::LeftButton);
            if (compareEnabled) QTest::mouseClick(compare, Qt::LeftButton);
            QTRY_VERIFY(!view.isBusy());
            qInfo() << "actual filtered selection" << observed << "actions enabled" << openEnabled << compareEnabled
                    << "revision count" << revisions.size() << "compare count" << comparisons.size()
                    << "revision" << (revisions.isEmpty() ? QString() : revisions.first().at(1).toString());
            QCOMPARE(revisions.size(), 0);
            QCOMPARE(comparisons.size(), 0);
            QCOMPARE(observed, -1);
            QVERIFY(!grid->selectionModel()->hasSelection() && details->toPlainText().isEmpty());
            QVERIFY(!openEnabled && !compareEnabled && !open->isEnabled() && !compare->isEnabled());
            if (mode == 1) QVERIFY(chooseBlameCombo(view, authors, 0));
            else QVERIFY(typeBlamePrefix(view, prefix, QString()));
            QCOMPARE(lineNumbers(view), QVector<int>({1, 2, 3, 4, 5, 6, 7}));
            QCOMPARE(selectedBlameSpanStart(view), -1);
            QVERIFY(!grid->selectionModel()->hasSelection() && !open->isEnabled()
                     && !compare->isEnabled() && details->toPlainText().isEmpty());
            QCOMPARE(fixture.backend->logCalls().size(), logsBefore);
            QCOMPARE(fixture.backend->diffCalls().size(), diffsBefore);
            QCOMPARE(fixture.backend->contentCalls().size(), contentBefore);
            // An explicit new selection is still actionable.
            QVERIFY(clickBlameLine(view, 5));
            QVERIFY(open->isEnabled() && compare->isEnabled());
            QTest::mouseClick(open, Qt::LeftButton);
            QCOMPARE(revisions.size(), 1);
            QCOMPARE(revisions.last().at(1).toString(), Other);
            QCOMPARE(revisions.last().at(2).toString(), QStringLiteral("src/current.cpp"));
            QCOMPARE(revisions.last().at(3).toInt(), 15);
        } else {
            if (mode != 4) {
                QVERIFY(clickBlameFold(fold, true));
                QCOMPARE(lineNumbers(view), QVector<int>({1, 3, 4, 6, 7}));
                if (mode == 5) { // an explicitly chosen folded block still denotes its first line
                    QVERIFY(clickBlameLine(view, 4));
                }
            }
            if (mode == 3 || mode == 4) {
                QVERIFY(chooseBlameCombo(view, authors, bob));
                QVERIFY(typeBlamePrefix(view, prefix, Other.left(8)));
                if (mode == 3) QCOMPARE(lineNumbers(view), QVector<int>({4}));
                else QCOMPARE(lineNumbers(view), QVector<int>({4, 5}));
                QVERIFY(chooseBlameCombo(view, color, int(BlameView::Age)));
            }
            QCOMPARE(fixture.backend->logCalls().size(), logsBefore);
            QCOMPARE(fixture.backend->diffCalls().size(), diffsBefore);
            QCOMPARE(fixture.backend->contentCalls().size(), contentBefore);
            const int observedStart = selectedBlameSpanStart(view);
            const QString observedDetails = details->toPlainText();
            QVERIFY(open->isEnabled() && compare->isEnabled());
            view.activateWindow();
            QVERIFY(QTest::qWaitForWindowActive(&view));
            QTest::mouseClick(open, Qt::LeftButton);
            if (mode == 0) {
                QTest::mouseClick(compare, Qt::LeftButton);
                QTRY_COMPARE(comparisons.size(), 1);
                QTRY_VERIFY(!view.isBusy());
                const Comparison snapshot = qvariant_cast<Comparison>(comparisons.first().at(0));
                QVERIFY(snapshot.lifetime);
                qInfo() << "actual folded selected span" << observedStart
                        << "revision request" << (revisions.isEmpty() ? QVariantList() : revisions.first())
                        << "parent comparison" << snapshot.title
                        << "left" << readFile(snapshot.leftPath) << "right" << readFile(snapshot.rightPath);
                QCOMPARE(readFile(snapshot.leftPath), FakeBackend::payload(QStringLiteral("src/current.cpp"), Source::at(Parent)));
                QCOMPARE(readFile(snapshot.rightPath), FakeBackend::payload(QStringLiteral("src/current.cpp"), Source::at(Other)));
                QVERIFY(snapshot.title.contains(QStringLiteral("归因行 15")));
            }
            QCOMPARE(revisions.size(), 1);
            QCOMPARE(revisions.first().at(1).toString(), Other);
            QCOMPARE(revisions.first().at(2).toString(), QStringLiteral("src/current.cpp"));
            const int wantedOriginal = mode == 5 ? 14 : 15;
            QCOMPARE(revisions.first().at(3).toInt(), wantedOriginal);
            QCOMPARE(observedStart, mode == 4 ? 5 : 4);
            QVERIFY(observedDetails.contains(Other)
                    && observedDetails.contains(QStringLiteral("原始行：%1").arg(wantedOriginal)));
            if (fold->isChecked()) {
                QVERIFY(clickBlameFold(fold, false));
                QCOMPARE(selectedBlameSpanStart(view), mode == 5 ? 4 : 5);
                QVERIFY(open->isEnabled() && compare->isEnabled());
                QTest::mouseClick(open, Qt::LeftButton);
                QCOMPARE(revisions.size(), 2);
                QCOMPARE(revisions.last().at(1).toString(), Other);
                QCOMPARE(revisions.last().at(3).toInt(), wantedOriginal);
            }
        }
        QCOMPARE(fixture.backend->blameCalls().size(), 1);
        QCOMPARE(errors.size(), 0);
        QVERIFY(!fixture.backend->calledOnGui.load());
        QCOMPARE(readFile(fixture.path), original);
    }

    void realBlameFoldAndFilteredSelectionCannotOpenWrongRevision_data()
    {
        QTest::addColumn<int>("mode");
        QTest::newRow("fold-later-line-real-parent-snapshots") << 0;
        QTest::newRow("filter-hides-real-attribution-no-wrong-revision") << 1;
        QTest::newRow("real-surviving-filter-control") << 2;
    }

    void realBlameFoldAndFilteredSelectionCannotOpenWrongRevision()
    {
        QFETCH(int, mode);
        const QString git = QStandardPaths::findExecutable(QStringLiteral("git"));
        if (git.isEmpty()) QSKIP("Real Git fixture skipped: git executable unavailable");
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        BlameGitFixture fixture(git, directory.path());
        QVERIFY2(fixture.init(), qPrintable(fixture.error));
        const QByteArray initial("alpha one\nalpha two\nbefore three\nbefore four\nalpha five\nalpha six\n");
        const QByteArray updated("alpha one\nalpha two\nbob changed three\nbob changed four\nalpha five\nalpha six\n");
        const QString alice = fixture.commit(initial, QStringLiteral("Alice"), QStringLiteral("Initial lines"));
        QVERIFY2(!alice.isEmpty(), qPrintable(fixture.error));
        const QString bob = fixture.commit(updated, QStringLiteral("Bob"), QStringLiteral("Change later contiguous lines"));
        QVERIFY2(!bob.isEmpty() && bob != alice, qPrintable(fixture.error));
        QByteArray head, indexEntries, porcelain;
        QVERIFY2(fixture.command({"rev-parse", "HEAD"}, &head), qPrintable(fixture.error));
        QVERIFY2(fixture.command({"ls-files", "--stage", "-z"}, &indexEntries), qPrintable(fixture.error));
        QVERIFY2(fixture.command({"status", "--porcelain=v1", "-z"}, &porcelain), qPrintable(fixture.error));
        const QByteArray indexBytes = readFile(directory.filePath(".git/index"));
        const QByteArray configBytes = readFile(directory.filePath(".git/config"));
        QVERIFY(!indexBytes.isEmpty() && !configBytes.isEmpty());
        const QString path = directory.filePath("source.cpp");
        QCOMPARE(readFile(path), updated);
        BlameView view(path, QSharedPointer<GitBackend>::create());
        view.resize(1150, 680);
        view.show();
        view.activateWindow();
        QVERIFY(QTest::qWaitForWindowActive(&view));
        auto *grid = table(view);
        auto *authors = view.findChild<QComboBox *>("blameAuthorFilter");
        auto *fold = view.findChild<QCheckBox *>("blameFoldBlocks");
        auto *open = view.findChild<QPushButton *>("blameOpenRevision");
        auto *compare = view.findChild<QPushButton *>("blameCompareParent");
        auto *details = view.findChild<QPlainTextEdit *>("blameDetails");
        QVERIFY(grid && authors && fold && open && compare && details);
        QSignalSpy errors(&view, &BlameView::errorOccurred);
        QSignalSpy revisions(&view, &BlameView::revisionRequested);
        QSignalSpy comparisons(&view, &BlameView::compareRequested);
        QTRY_COMPARE_WITH_TIMEOUT(grid->model()->rowCount(), 6, 10000);
        QTRY_VERIFY(!view.isBusy());
        QCOMPARE(lineNumbers(view), QVector<int>({1, 2, 3, 4, 5, 6}));
        QVERIFY(clickBlameLine(view, 4));
        QCOMPARE(selectedBlameSpanStart(view), 4);
        QVERIFY(details->toPlainText().contains(bob) && details->toPlainText().contains(QStringLiteral("原始行：4")));
        const int aliceRow = authors->findData(QStringLiteral("Alice"));
        const int bobRow = authors->findData(QStringLiteral("Bob"));
        QVERIFY(aliceRow > 0 && bobRow > 0);
        if (mode == 0) {
            QVERIFY(clickBlameFold(fold, true));
            QCOMPARE(lineNumbers(view), QVector<int>({1, 3, 5}));
        } else if (mode == 1) {
            QVERIFY(chooseBlameCombo(view, authors, aliceRow));
            QCOMPARE(lineNumbers(view), QVector<int>({1, 2, 5, 6}));
        } else {
            QVERIFY(chooseBlameCombo(view, authors, bobRow));
            QCOMPARE(lineNumbers(view), QVector<int>({3, 4}));
        }
        const int observed = selectedBlameSpanStart(view);
        const bool openEnabled = open->isEnabled(), compareEnabled = compare->isEnabled();
        view.activateWindow();
        QVERIFY(QTest::qWaitForWindowActive(&view));
        if (openEnabled) QTest::mouseClick(open, Qt::LeftButton);
        if (compareEnabled && mode != 2) QTest::mouseClick(compare, Qt::LeftButton);
        QTRY_VERIFY_WITH_TIMEOUT(!view.isBusy(), 10000);
        qInfo() << "actual Git blame provenance mode" << mode << "observed span" << observed
                << "selected actions" << openEnabled << compareEnabled << "expected Bob" << bob
                << "revision request" << (revisions.isEmpty() ? QVariantList() : revisions.first())
                << "comparison count" << comparisons.size();
        if (!comparisons.isEmpty()) {
            const Comparison result = qvariant_cast<Comparison>(comparisons.first().at(0));
            qInfo() << "actual Git blame snapshot" << result.title << readFile(result.leftPath) << readFile(result.rightPath);
        }
        // Preserve actual original repository bytes even in the old wrong
        // navigation case, independently of the later semantic assertions.
        QCOMPARE(readFile(path), updated);
        QCOMPARE(readFile(directory.filePath(".git/index")), indexBytes);
        QCOMPARE(readFile(directory.filePath(".git/config")), configBytes);
        QByteArray after;
        QVERIFY2(fixture.command({"rev-parse", "HEAD"}, &after), qPrintable(fixture.error));
        QCOMPARE(after, head);
        QVERIFY2(fixture.command({"ls-files", "--stage", "-z"}, &after), qPrintable(fixture.error));
        QCOMPARE(after, indexEntries);
        QVERIFY2(fixture.command({"status", "--porcelain=v1", "-z"}, &after), qPrintable(fixture.error));
        QCOMPARE(after, porcelain);
        if (mode == 1) {
            QCOMPARE(revisions.size(), 0);
            QCOMPARE(comparisons.size(), 0);
            QCOMPARE(observed, -1);
            QVERIFY(!grid->selectionModel()->hasSelection() && !openEnabled && !compareEnabled
                     && details->toPlainText().isEmpty());
            QVERIFY(chooseBlameCombo(view, authors, 0));
            QCOMPARE(grid->model()->rowCount(), 6);
            QCOMPARE(selectedBlameSpanStart(view), -1);
            QVERIFY(!open->isEnabled() && !compare->isEnabled() && details->toPlainText().isEmpty());
            QVERIFY(clickBlameLine(view, 4));
            QTest::mouseClick(open, Qt::LeftButton);
            QCOMPARE(revisions.size(), 1);
        } else {
            QCOMPARE(observed, mode == 0 ? 3 : 4);
            QVERIFY(openEnabled && compareEnabled);
            QCOMPARE(revisions.size(), 1);
            if (mode == 0) {
                QCOMPARE(comparisons.size(), 1);
                const Comparison result = qvariant_cast<Comparison>(comparisons.first().at(0));
                QVERIFY(result.lifetime);
                QCOMPARE(readFile(result.leftPath), initial);
                QCOMPARE(readFile(result.rightPath), updated);
                QVERIFY(result.title.contains(QStringLiteral("归因行 4")));
                QVERIFY(clickBlameFold(fold, false));
                QCOMPARE(selectedBlameSpanStart(view), 4);
            } else QCOMPARE(comparisons.size(), 0);
        }
        QCOMPARE(revisions.last().at(1).toString(), bob);
        QCOMPARE(revisions.last().at(2).toString(), QStringLiteral("source.cpp"));
        QCOMPARE(revisions.last().at(3).toInt(), 4);
        QCOMPARE(errors.size(), 0);
    }

    void allColorModesKeepReadableContrast()
    {
        Fixture fixture;
        BlameView view(fixture.path, fixture.backend);
        QTRY_VERIFY(!fixture.backend->blameCalls().isEmpty());
        QTRY_VERIFY(!view.isBusy());
        unfold(view);
        for (const auto mode : {BlameView::Author, BlameView::Age, BlameView::CommitBlock}) {
            view.setColorMode(mode);
            QCOMPARE(view.colorMode(), mode);
            int coloredCells = 0;
            for (int row = 0; row < table(view)->model()->rowCount(); ++row) {
                for (int column = 0; column < table(view)->model()->columnCount(); ++column) {
                    const auto index = table(view)->model()->index(row, column);
                    const QColor background = roleColor(index.data(Qt::BackgroundRole));
                    if (!background.isValid()) continue;
                    const QColor foreground = roleColor(index.data(Qt::ForegroundRole));
                    QVERIFY(foreground.isValid());
                    const double a = luminance(background), b = luminance(foreground);
                    const double contrast = (qMax(a, b) + 0.05) / (qMin(a, b) + 0.05);
                    QVERIFY2(contrast >= 4.5, qPrintable(QStringLiteral("mode %1 row %2 column %3 contrast %4")
                        .arg(int(mode)).arg(row).arg(column).arg(contrast)));
                    ++coloredCells;
                }
            }
            QVERIFY(coloredCells >= table(view)->model()->rowCount());
        }
        auto *selector = view.findChild<QComboBox *>("blameColorMode");
        selector->setCurrentIndex(BlameView::Age);
        QCOMPARE(view.colorMode(), BlameView::Age);
        const QString screenshot = qEnvironmentVariable("LQCOMPARE_BLAME_SCREENSHOT_PATH");
        if (!screenshot.isEmpty()) {
            view.resize(1280, 760);
            view.show();
            QTest::qWait(70);
            QVERIFY(view.grab().save(screenshot));
        }
    }

    // 上面那条用例只保证「有颜色且读得清」。把渐变方向写反、或让「按作者」
    // 实际按提交块取色，界面看起来都完全正常（颜色依然好看、对比度依然合格），
    // 所以 VCS-013 的前两条要求必须单独钉住，否则没有任何用例会变红。
    void colorModesMatchAuthorsAndAgeDirection()
    {
        Fixture fixture;
        BlameView view(fixture.path, fixture.backend);
        QTRY_VERIFY(!fixture.backend->blameCalls().isEmpty());
        QTRY_VERIFY(!view.isBusy());
        unfold(view);
        QCOMPARE(table(view)->model()->rowCount(), 7);
        const auto backgroundAt = [&](int row) {
            return roleColor(table(view)->model()->index(row, 5).data(Qt::BackgroundRole));
        };
        view.setColorMode(BlameView::Author);
        // 第 1 行与第 6 行同属 Alice，但分属不同的提交块：
        // 「按作者着色」必须让它们同色，否则它其实是按提交块着色。
        QCOMPARE(backgroundAt(0).name(), backgroundAt(5).name());
        // 第 1 行（Alice）与第 4 行（Bob）必须不同色。
        QVERIFY(backgroundAt(0) != backgroundAt(3));
        view.setColorMode(BlameView::Age);
        // 夹具里 finalLine 越大日期越旧：越旧必须越深。
        QVERIFY2(luminance(backgroundAt(6)) < luminance(backgroundAt(0)), "越旧的行底色必须更深");
    }

    void revisionNavigationUsesAttributedPathAndLine()
    {
        Fixture fixture;
        BlameView view(fixture.path, fixture.backend);
        QTRY_VERIFY(!fixture.backend->blameCalls().isEmpty());
        QTRY_VERIFY(!view.isBusy());
        unfold(view);
        selectRow(view, 2);
        QSignalSpy revisions(&view, &BlameView::revisionRequested);
        auto *open = view.findChild<QPushButton *>("blameOpenRevision");
        QVERIFY(open && open->isEnabled());
        open->click();
        QCOMPARE(revisions.size(), 1);
        QCOMPARE(revisions.first().at(0).toString(), QFileInfo(fixture.directory.path()).canonicalFilePath());
        QCOMPARE(revisions.first().at(1).toString(), Origin);
        QCOMPARE(revisions.first().at(2).toString(), QStringLiteral("src/other.cpp"));
        QCOMPARE(revisions.first().at(3).toInt(), 13);
    }

    void parentComparisonUsesOriginalPathAndRetainsSnapshots_data()
    {
        QTest::addColumn<QString>("changeStatus");
        QTest::addColumn<QString>("oldPath");
        QTest::addColumn<bool>("rootCommit");
        QTest::addColumn<bool>("emptyLeft");
        QTest::newRow("rename-first-parent") << QString("R100") << QString("src/before.cpp") << false << false;
        QTest::newRow("new-file") << QString("A") << QString() << false << true;
        QTest::newRow("root-commit") << QString("A") << QString() << true << true;
    }

    void parentComparisonUsesOriginalPathAndRetainsSnapshots()
    {
        QFETCH(QString, changeStatus);
        QFETCH(QString, oldPath);
        QFETCH(bool, rootCommit);
        QFETCH(bool, emptyLeft);
        Fixture fixture;
        fixture.backend->setLines({line(Origin, "Alice", 1)});
        fixture.backend->setCommit(commit(Origin, rootCommit ? QStringList() : QStringList{Parent, Other}));
        fixture.backend->setChanges({{QStringLiteral("src/original.cpp"), oldPath, changeStatus, false}});
        QScopedPointer<BlameView> view(new BlameView(fixture.path, fixture.backend));
        QTRY_VERIFY(!fixture.backend->blameCalls().isEmpty());
        QTRY_VERIFY(!view->isBusy());
        selectRow(*view, 0);
        const int initialReads = fixture.backend->contentCalls().size();
        QSignalSpy compares(view.data(), &BlameView::compareRequested);
        auto *compare = view->findChild<QPushButton *>("blameCompareParent");
        QVERIFY(compare && compare->isEnabled());
        compare->click();
        QTRY_COMPARE(compares.size(), 1);
        QTRY_VERIFY(!view->isBusy());
        const auto queries = fixture.backend->logCalls();
        QCOMPARE(queries.last().revision, Origin);
        QCOMPARE(queries.last().limit, 1);
        QVERIFY(!fixture.backend->diffCalls().isEmpty());
        const auto diff = fixture.backend->diffCalls().last();
        QCOMPARE(int(diff.left.kind), int(rootCommit ? SourceKind::Empty : SourceKind::Revision));
        if (!rootCommit) QCOMPARE(diff.left.revision, Parent);
        QCOMPARE(diff.right.revision, Origin);
        const auto reads = fixture.backend->contentCalls().mid(initialReads);
        QCOMPARE(reads.size(), 2);
        QCOMPARE(reads[0].path, oldPath.isEmpty() ? QStringLiteral("src/original.cpp") : oldPath);
        QCOMPARE(reads[1].path, QStringLiteral("src/original.cpp"));
        QCOMPARE(int(reads[0].source.kind), int(emptyLeft ? SourceKind::Empty : SourceKind::Revision));
        QCOMPARE(reads[1].source.revision, Origin);
        Comparison comparison = qvariant_cast<Comparison>(compares.first().first());
        QVERIFY(comparison.lifetime && comparison.lifetime->isValid());
        const QString snapshotDirectory = comparison.lifetime->path();
        QCOMPARE(readFile(comparison.leftPath), emptyLeft ? QByteArray() : FakeBackend::payload(reads[0].path, reads[0].source));
        QCOMPARE(readFile(comparison.rightPath), FakeBackend::payload(reads[1].path, reads[1].source));
        QVERIFY(!(QFile::permissions(comparison.leftPath) & QFileDevice::WriteOwner));
        QVERIFY(!(QFile::permissions(comparison.rightPath) & QFileDevice::WriteOwner));
        QVERIFY(!fixture.backend->calledOnGui.load());
        compares.clear();
        view.reset();
        QVERIFY(QFileInfo::exists(comparison.leftPath));
        comparison = {};
        QTRY_VERIFY(!QFileInfo::exists(snapshotDirectory));
    }

    void missingOriginalPathIsNeverGuessed()
    {
        Fixture fixture;
        fixture.backend->setLines({line(Origin, "Alice", 1, {})});
        BlameView view(fixture.path, fixture.backend);
        QSignalSpy errors(&view, &BlameView::errorOccurred);
        QSignalSpy revisions(&view, &BlameView::revisionRequested);
        QSignalSpy compares(&view, &BlameView::compareRequested);
        QTRY_VERIFY(!fixture.backend->blameCalls().isEmpty());
        QTRY_VERIFY(!view.isBusy());
        if (table(view)->model()->rowCount()) selectRow(view, 0);
        view.showSelectedRevision();
        view.compareSelectedWithParent();
        QTRY_VERIFY(!errors.isEmpty() || status(view)->text().contains(QStringLiteral("路径")));
        QVERIFY(status(view)->text().contains(QStringLiteral("路径")));
        QCOMPARE(revisions.size(), 0);
        QCOMPARE(compares.size(), 0);
        QVERIFY(fixture.backend->diffCalls().isEmpty());
    }

    void unmatchedOriginalPathDoesNotCompareAnotherFile()
    {
        Fixture fixture;
        fixture.backend->setLines({line(Origin, "Alice", 1)});
        fixture.backend->setChanges({{QStringLiteral("unrelated.cpp"), {}, QStringLiteral("M"), false}});
        BlameView view(fixture.path, fixture.backend);
        QTRY_VERIFY(!fixture.backend->blameCalls().isEmpty());
        QTRY_VERIFY(!view.isBusy());
        selectRow(view, 0);
        QSignalSpy errors(&view, &BlameView::errorOccurred);
        QSignalSpy compares(&view, &BlameView::compareRequested);
        const int initialReads = fixture.backend->contentCalls().size();
        view.compareSelectedWithParent();
        QTRY_VERIFY(!errors.isEmpty());
        QTRY_VERIFY(!view.isBusy());
        QCOMPARE(compares.size(), 0);
        QCOMPARE(fixture.backend->contentCalls().size(), initialReads);
    }

    void missingGitAndNoHeadAreExplicit_data()
    {
        QTest::addColumn<bool>("missingGit");
        QTest::newRow("missing-git") << true;
        QTest::newRow("unborn-head") << false;
    }

    void missingGitAndNoHeadAreExplicit()
    {
        QFETCH(bool, missingGit);
        Fixture fixture;
        if (missingGit) fixture.backend->setUnavailable({ErrorCode::Unavailable, QStringLiteral("未检测到 git"), {}});
        else fixture.backend->setHead(false);
        BlameView view(fixture.path, fixture.backend);
        QSignalSpy errors(&view, &BlameView::errorOccurred);
        QTRY_VERIFY(!errors.isEmpty());
        QTRY_VERIFY(!view.isBusy());
        QVERIFY(status(view)->text().contains(missingGit ? QStringLiteral("git") : QStringLiteral("HEAD"), Qt::CaseInsensitive));
        QCOMPARE(table(view)->model()->rowCount(), 0);
        QVERIFY(!view.findChild<QPushButton *>("blameOpenRevision")->isEnabled());
        QVERIFY(!view.findChild<QPushButton *>("blameCompareParent")->isEnabled());
        if (missingGit) QVERIFY(!view.findChild<QComboBox *>("blameColorMode")->isEnabled());
        QVERIFY(fixture.backend->blameCalls().isEmpty());
        QVERIFY(!fixture.backend->calledOnGui.load());
    }

    void unsupportedFileContentIsExplained_data()
    {
        QTest::addColumn<int>("kind");
        QTest::newRow("empty") << 0;
        QTest::newRow("untracked-or-absent-in-revision") << 1;
        QTest::newRow("binary") << 2;
        QTest::newRow("invalid-utf8") << 3;
        QTest::newRow("backend-unsupported") << 4;
    }

    void unsupportedFileContentIsExplained()
    {
        QFETCH(int, kind);
        Fixture fixture;
        FileContent content;
        content.exists = kind != 1;
        if (kind == 2) { content.bytes = QByteArray("binary\0file", 11); content.binary = true; }
        if (kind == 3) content.bytes = QByteArray::fromHex("c328");
        if (kind == 4) fixture.backend->setContentError({ErrorCode::Unsupported, QStringLiteral("不支持该文件编码"), {}});
        fixture.backend->setContent(content);
        BlameView view(fixture.path, fixture.backend);
        QTRY_VERIFY(!fixture.backend->contentCalls().isEmpty());
        QTRY_VERIFY(!view.isBusy());
        QCOMPARE(table(view)->model()->rowCount(), 0);
        QVERIFY(!view.findChild<QPushButton *>("blameOpenRevision")->isEnabled());
        QVERIFY(!view.findChild<QPushButton *>("blameCompareParent")->isEnabled());
        const QString message = status(view)->text();
        if (kind == 0) QVERIFY2(message.contains(QStringLiteral("空")), qPrintable(message));
        if (kind == 1) QVERIFY2(message.contains(QStringLiteral("不存在")) || message.contains(QStringLiteral("未跟踪"))
                                || message.contains(QStringLiteral("所选修订")), qPrintable(message));
        if (kind == 2) QVERIFY2(message.contains(QStringLiteral("二进制")), qPrintable(message));
        if (kind >= 3) QVERIFY2(message.contains(QStringLiteral("编码")) || message.contains(QStringLiteral("UTF")), qPrintable(message));
        QVERIFY(fixture.backend->blameCalls().isEmpty());
    }

    void backendFailureIsVisibleAndRetryWorks()
    {
        Fixture fixture;
        fixture.backend->setBlameError({ErrorCode::Timeout, QStringLiteral("追溯查询超时"), QStringLiteral("fixture timeout")});
        BlameView view(fixture.path, fixture.backend);
        QSignalSpy errors(&view, &BlameView::errorOccurred);
        QTRY_VERIFY(!errors.isEmpty());
        QTRY_VERIFY(!view.isBusy());
        QVERIFY(status(view)->text().contains(QStringLiteral("超时")));
        QCOMPARE(table(view)->model()->rowCount(), 0);
        fixture.backend->setBlameError({});
        view.refresh();
        QTRY_VERIFY(!view.isBusy());
        unfold(view);
        QTRY_COMPARE(table(view)->model()->rowCount(), 7);
        QCOMPARE(fixture.backend->blameCalls().size(), 2);
    }

    void cancelAndRefreshDiscardLateRows()
    {
        Fixture fixture;
        fixture.backend->setLines({line(Origin, "Old", 1)});
        fixture.backend->blockNextBlame.store(true);
        BlameView view(fixture.path, fixture.backend);
        QTRY_VERIFY(fixture.backend->blockedEntered.load());
        QVERIFY(view.isBusy());
        QElapsedTimer timer;
        timer.start();
        view.findChild<QPushButton *>("blameCancel")->click();
        QVERIFY(timer.elapsed() < 250);
        QVERIFY(!view.isBusy());
        QTRY_VERIFY(fixture.backend->cancellationObserved.load());
        QVERIFY(status(view)->text().contains(QStringLiteral("取消")));
        fixture.backend->setLines({line(Other, "New", 9)});
        view.refresh();
        QTRY_COMPARE(fixture.backend->blameCalls().size(), 2);
        QTRY_VERIFY(!view.isBusy());
        QCOMPARE(lineNumbers(view), QVector<int>({9}));
        fixture.backend->releaseBlocked.store(true);
        QTRY_VERIFY(fixture.backend->blockedExited.load());
        QTest::qWait(30);
        QCOMPARE(lineNumbers(view), QVector<int>({9}));
        QVERIFY(!fixture.backend->calledOnGui.load());
    }

    void deletingViewCancelsWorkerWithoutBlocking()
    {
        Fixture fixture;
        fixture.backend->blockNextBlame.store(true);
        QScopedPointer<BlameView> view(new BlameView(fixture.path, fixture.backend));
        QTRY_VERIFY(fixture.backend->blockedEntered.load());
        QElapsedTimer timer;
        timer.start();
        view.reset();
        QVERIFY(timer.elapsed() < 250);
        QTRY_VERIFY(fixture.backend->cancellationObserved.load());
        fixture.backend->releaseBlocked.store(true);
        QTRY_VERIFY(fixture.backend->blockedExited.load());
        QTest::qWait(20);
        QVERIFY(!fixture.backend->calledOnGui.load());
    }
};

QTEST_MAIN(VcsBlameViewTests)
#include "tst_vcsblameview.moc"
