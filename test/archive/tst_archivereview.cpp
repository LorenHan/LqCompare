#include "archivecompareview.h"
#include "../reviewcapture.h"
#include "archivecomparesession.h"

#include <QtTest>
#include <QCheckBox>
#include <QComboBox>
#include <QLabel>
#include <QLineEdit>
#include <QPushButton>
#include <QTableView>

using namespace LqCompare;

class ArchiveReview : public QObject {
    Q_OBJECT

    QString fixtures;
    QString path(const QString &name) const { return QDir(fixtures).filePath(name); }
    Archive::Directory read(const QString &name) const { return Archive::readZip(path(name)); }

    static QStringList visible(const QTableView *table)
    {
        QStringList paths;
        auto *model = table->model();
        for (int i = 0; i < model->rowCount(); ++i) paths << model->index(i, 0).data().toString();
        return paths;
    }

private slots:
    void initTestCase()
    {
        fixtures = QFINDTESTDATA("../../Code/Tests/Archive/fixtures");
        QVERIFY(!fixtures.isEmpty());
    }

    void changedFields()
    {
        ArchiveCompareView view;
        view.setComparison(Archive::compare(read("compare-left.zip"), read("compare-right.zip")));
        auto *table = view.findChild<QTableView *>("archiveEntries");
        auto *evidence = view.findChild<QLabel *>("archiveEvidence");
        QVERIFY(table && evidence);
        auto *model = table->model();
        const int row = visible(table).indexOf("size.txt");
        QVERIFY(row >= 0);
        table->setCurrentIndex(model->index(row, 0));
        QVERIFY(evidence->text().contains("1 → 5"));
        QVERIFY(evidence->text().contains("E8B7BE43"));
        QVERIFY(evidence->text().contains("46C5D8F5"));
        for (int col : {ArchiveEntryModel::LeftSize, ArchiveEntryModel::RightSize,
                        ArchiveEntryModel::LeftPackedSize, ArchiveEntryModel::RightPackedSize,
                        ArchiveEntryModel::LeftCrc, ArchiveEntryModel::RightCrc})
            QVERIFY(model->index(row, col).data(Qt::BackgroundRole).isValid());
        for (int col : {ArchiveEntryModel::LeftModified, ArchiveEntryModel::LeftMethod,
                        ArchiveEntryModel::RightKind})
            QVERIFY(!model->index(row, col).data(Qt::BackgroundRole).isValid());
        const int conflict = visible(table).indexOf("kind");
        QVERIFY(model->index(conflict, ArchiveEntryModel::LeftKind).data(Qt::BackgroundRole).isValid());
        QVERIFY(!model->index(conflict, ArchiveEntryModel::LeftCrc).data(Qt::BackgroundRole).isValid());
    }

    void caseAndUnicodeSearch()
    {
        ArchiveCompareView view;
        view.setComparison(Archive::compare(read("utf8.zip"), read("empty.zip")));
        auto *table = view.findChild<QTableView *>("archiveEntries");
        auto *search = view.findChild<QLineEdit *>("archiveSearch");
        QVERIFY(table && search);
        search->setText("cafe\u0301.txt");
        QCOMPARE(visible(table), QStringList{QStringLiteral("caf\u00e9.txt")});
        search->setText(QStringLiteral("\U0001f600"));
        QCOMPARE(visible(table).size(), 1);
        view.setComparison(Archive::compare(read("normalized.zip"), read("empty.zip")));
        search->setText("one\\two\\three.txt");
        QCOMPARE(visible(table), QStringList{"one/two/three.txt"});
        search->setText("case");
        QCOMPARE(visible(table).size(), 2);
        auto *matchCase = view.findChild<QCheckBox *>("archiveMatchCase");
        QVERIFY(matchCase);
        matchCase->setChecked(true);
        QCOMPARE(visible(table), QStringList{"case"});
    }

    void reviewCategories()
    {
        ArchiveCompareView view;
        view.setComparison(Archive::compare(read("compare-left.zip"), read("compare-right.zip")));
        auto *table = view.findChild<QTableView *>("archiveEntries");
        auto *review = view.findChild<QComboBox *>("archiveReview");
        auto *search = view.findChild<QLineEdit *>("archiveSearch");
        auto *next = view.findChild<QPushButton *>("archiveNextDifference");
        QVERIFY(table && review && next && search);
        review->setCurrentText("Size or CRC changes");
        QCOMPARE(visible(table), (QStringList{"crc.txt", "size.txt"}));
        table->sortByColumn(0, Qt::DescendingOrder);
        view.nextDifference();
        QCOMPARE(table->currentIndex().data().toString(), QString("size.txt"));
        view.nextDifference();
        QCOMPARE(table->currentIndex().data().toString(), QString("crc.txt"));
        search->setText("missing");
        QVERIFY(!next->isEnabled());
        search->clear();
        review->setCurrentText("Added files");
        QCOMPARE(visible(table), QStringList{"right-only.txt"});
        review->setCurrentText("Removed files");
        QCOMPARE(visible(table), QStringList{"left-only.txt"});
        review->setCurrentText("Other metadata changes");
        QCOMPARE(visible(table), QStringList{"metadata.txt"});
        review->setCurrentText("Type conflicts");
        QCOMPARE(visible(table), QStringList{"kind"});
        view.setComparison(Archive::compare(read("stored.zip"), read("empty.zip")));
        review->setCurrentText("Empty files");
        QCOMPARE(visible(table), QStringList{"zero.bin"});
        review->setCurrentText("Empty directories");
        QCOMPARE(visible(table), QStringList{"explicit"});
        view.setComparison(Archive::compare(read("implicit-directory.zip"), read("deflated-directory.zip")));
        QCOMPARE(visible(table), QStringList{"directory"});
        QVERIFY(!next->isEnabled());
        view.setComparison(Archive::compare(read("implicit-directory.zip"), read("implicit-directory.zip")));
        QVERIFY(visible(table).isEmpty());
    }

    void bulkInsertionKeepsFileChangesVisible()
    {
        auto left = read("compare-left.zip"), right = read("compare-right.zip");
        for (int i = 0; i < 2000; ++i) {
            Archive::Entry entry;
            entry.path = QString("added-%1").arg(i);
            right.entries.append(entry);
        }
        ArchiveCompareView view;
        view.setComparison(Archive::compare(left, right));
        auto *table = view.findChild<QTableView *>("archiveEntries");
        auto *summary = view.findChild<QLabel *>("archiveSummary");
        auto *review = view.findChild<QComboBox *>("archiveReview");
        QVERIFY(table && summary && review);
        QVERIFY(summary->text().contains("2001 added"));
        QVERIFY(summary->text().contains("1 removed"));
        QVERIFY(summary->text().contains("2 size or CRC changes"));
        review->setCurrentText("Size or CRC changes");
        QCOMPARE(visible(table), (QStringList{"crc.txt", "size.txt"}));
        view.resize(1440, 460);
        view.show();
        table->selectRow(0);
        QVERIFY(captureReview(&view, "13-archive.png"));
        view.setComparison(Archive::compare(right, left));
        QCOMPARE(visible(table), (QStringList{"crc.txt", "size.txt"}));
        review->setCurrentText("Removed files");
        QCOMPARE(visible(table).size(), 2001);
    }

    void duplicateNamesPreserveCurrentComparison()
    {
        ArchiveCompareSession session(path("compare-left.zip"), path("compare-right.zip"));
        QVERIFY(session.open());
        QScopedPointer<QWidget> widget(session.createWidget());
        auto *table = widget->findChild<QTableView *>("archiveEntries");
        QVERIFY(table);
        const auto before = visible(table);
        QVERIFY(!before.isEmpty());
        table->setCurrentIndex(table->model()->index(visible(table).indexOf("size.txt"), 0));
        for (const auto &name : {"duplicate-exact.zip", "duplicate-nfc.zip", "duplicate-ancestor.zip"}) {
            const auto zip = read(name);
            QCOMPARE(zip.error.code, Archive::ErrorCode::DuplicatePath);
            QVERIFY(zip.entries.isEmpty());
            QVERIFY(!session.setPaths(path(name), path("compare-right.zip")));
            QCOMPARE(visible(table), before);
            QCOMPARE(table->currentIndex().data().toString(), QString("size.txt"));
        }
        QVERIFY(session.reload());
        QCOMPARE(table->currentIndex().data().toString(), QString("size.txt"));
        QVERIFY(session.setPaths(path("compare-right.zip"), path("compare-left.zip")));
        QVERIFY(!table->currentIndex().isValid());
    }
};

QTEST_MAIN(ArchiveReview)
#include "tst_archivereview.moc"
