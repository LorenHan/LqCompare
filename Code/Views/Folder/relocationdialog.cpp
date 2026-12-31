#include "relocationdialog.h"

#include <QAbstractTableModel>
#include <QApplication>
#include <QClipboard>
#include <QComboBox>
#include <QDir>
#include <QHeaderView>
#include <QJsonDocument>
#include <QLabel>
#include <QLineEdit>
#include <QPushButton>
#include <QSortFilterProxyModel>
#include <QTableView>
#include <QThread>
#include <QVBoxLayout>

namespace LqCompare {
namespace {

class PairModel : public QAbstractTableModel {
public:
    PairModel(const Folder::Result &scan, const Folder::Relocations &review, QObject *parent)
        : QAbstractTableModel(parent), m_scan(scan), m_review(review) {}

    int rowCount(const QModelIndex &parent = {}) const override
    {
        return parent.isValid() ? 0 : m_review.pairs.size();
    }

    int columnCount(const QModelIndex &parent = {}) const override { return parent.isValid() ? 0 : 6; }

    QVariant headerData(int section, Qt::Orientation orientation, int role) const override
    {
        if (role != Qt::DisplayRole || orientation != Qt::Horizontal) return {};
        switch (section) {
        case 0: return tr("Left path");
        case 1: return tr("Right path");
        case 2: return tr("Matched by");
        case 3: return tr("Left bytes");
        case 4: return tr("Right bytes");
        case 5: return tr("Similarity");
        }
        return {};
    }

    QVariant data(const QModelIndex &index, int role) const override
    {
        if (!index.isValid()) return {};
        const auto &pair = m_review.pairs.at(index.row());
        if (role == Qt::UserRole) return index.row();
        if (role == Qt::TextAlignmentRole && index.column() >= 3)
            return int(Qt::AlignRight | Qt::AlignVCenter);
        if (role == Qt::ForegroundRole && index.column() == 2)
            return QColor(pair.evidence == Folder::PairEvidence::SameContent ? "#167458" : "#b35308");
        if (role != Qt::DisplayRole && role != Qt::EditRole && role != Qt::ToolTipRole) return {};
        switch (index.column()) {
        case 0: return pair.leftPath;
        case 1: return pair.rightPath;
        case 2:
            if (pair.evidence == Folder::PairEvidence::SameContent) return tr("Same content");
            if (pair.evidence == Folder::PairEvidence::SameName) return tr("Same name, edited");
            return tr("Possible rename");
        case 3: return m_scan.entries.at(pair.leftEntry).left.info.size;
        case 4: return m_scan.entries.at(pair.rightEntry).right.info.size;
        case 5:
            if (role == Qt::EditRole) return pair.similarity;
            return pair.similarity < 0 ? tr("N/A") : tr("%1%").arg(pair.similarity);
        }
        return {};
    }

private:
    const Folder::Result &m_scan;
    const Folder::Relocations &m_review;
};

class PairFilter : public QSortFilterProxyModel {
public:
    PairFilter(const Folder::Relocations &review, QObject *parent)
        : QSortFilterProxyModel(parent), m_review(review) {}

    void setMode(int mode)
    {
        m_mode = mode;
        invalidateFilter();
    }

    void setSearch(const QString &text)
    {
        m_search = QDir::fromNativeSeparators(text);
        invalidateFilter();
    }

    bool filterAcceptsRow(int row, const QModelIndex &) const override
    {
        const auto &pair = m_review.pairs.at(row);
        const auto evidence = pair.evidence;
        using Folder::PairEvidence;
        if ((m_mode == 1 && evidence == PairEvidence::SameContent)
            || (m_mode == 2 && evidence != PairEvidence::SameContent)
            || (m_mode == 3 && evidence != PairEvidence::SameName)
            || (m_mode == 4 && evidence != PairEvidence::SharedLines)) return false;
        return m_search.isEmpty()
            || pair.leftPath.contains(m_search, Qt::CaseInsensitive)
            || pair.rightPath.contains(m_search, Qt::CaseInsensitive);
    }

private:
    const Folder::Relocations &m_review;
    int m_mode = 0;
    QString m_search;
};

}

RelocationDialog::RelocationDialog(const Folder::Result &scan, Qt::CaseSensitivity names, QWidget *parent)
    : QDialog(parent), m_scan(scan)
{
    setObjectName("folderRelocations");
    setWindowTitle(tr("Find moves and renames"));
    resize(1130, 460);
    auto *layout = new QVBoxLayout(this);
    m_summary = new QLabel(tr("Checking one-sided files across folders..."), this);
    m_summary->setObjectName("relocationSummary");
    layout->addWidget(m_summary);
    auto *filters = new QHBoxLayout;
    auto *mode = new QComboBox(this);
    m_mode = mode;
    mode->setObjectName("relocationMode");
    mode->addItems({tr("All matches"), tr("Content changed"), tr("Same content"),
                    tr("Same name, edited"), tr("Possible renames")});
    auto *search = new QLineEdit(this);
    m_search = search;
    search->setObjectName("relocationSearch");
    search->setClearButtonEnabled(true);
    search->setPlaceholderText(tr("Filter by either path"));
    filters->addWidget(mode);
    filters->addWidget(search, 1);
    layout->addLayout(filters);
    m_table = new QTableView(this);
    m_table->setObjectName("relocationTable");
    m_table->verticalHeader()->hide();
    m_table->setSelectionBehavior(QAbstractItemView::SelectRows);
    m_table->setSelectionMode(QAbstractItemView::SingleSelection);
    m_table->setEditTriggers(QAbstractItemView::NoEditTriggers);
    m_table->setAlternatingRowColors(true);
    layout->addWidget(m_table, 1);
    m_note = new QLabel(tr("Review only. These matches do not change the sync plan."), this);
    m_note->setObjectName("relocationNote");
    m_note->setWordWrap(true);
    layout->addWidget(m_note);
    auto *buttons = new QHBoxLayout;
    m_copy = new QPushButton(tr("Copy report as JSON"), this);
    m_copy->setObjectName("copyRelocations");
    m_copy->setEnabled(false);
    m_open = new QPushButton(tr("Compare pair"), this);
    m_open->setObjectName("openRelocation");
    m_open->setEnabled(false);
    m_open->setDefault(true);
    m_close = new QPushButton(tr("Cancel"), this);
    buttons->addWidget(m_copy);
    buttons->addStretch();
    buttons->addWidget(m_open);
    buttons->addWidget(m_close);
    layout->addLayout(buttons);
    connect(m_close, &QPushButton::clicked, this, &QDialog::reject);
    connect(m_open, &QPushButton::clicked, this, &RelocationDialog::compareCurrent);
    connect(m_table, &QTableView::doubleClicked, this, &RelocationDialog::compareCurrent);
    connect(m_copy, &QPushButton::clicked, this, [this] {
        QApplication::clipboard()->setText(QString::fromUtf8(
            QJsonDocument(Folder::relocationSummary(m_scan, m_review)).toJson()));
    });
    mode->setEnabled(false);
    search->setEnabled(false);
    // 工作线程只持有扫描快照、结果和取消标记，不访问窗口。关闭时无需在界面线程等待磁盘读取。
    const auto result = std::make_shared<Folder::Relocations>();
    auto *worker = QThread::create([scan = m_scan, names, stop = m_cancelled, result] {
        *result = Folder::findRelocations(scan, names, stop.get());
    });
    connect(worker, &QThread::finished, worker, &QObject::deleteLater);
    connect(worker, &QThread::finished, this, [this, mode, search, result] {
        if (m_cancelled->load()) return;
        m_review = std::move(*result);
        for (const auto &pair : m_review.pairs)
            if (pair.evidence == Folder::PairEvidence::SameContent) ++m_exact;
        auto *filter = new PairFilter(m_review, m_table);
        filter->setSourceModel(new PairModel(m_scan, m_review, filter));
        filter->setSortRole(Qt::EditRole);
        m_table->setModel(filter);
        m_table->horizontalHeader()->setSectionResizeMode(0, QHeaderView::Stretch);
        m_table->horizontalHeader()->setSectionResizeMode(1, QHeaderView::Stretch);
        m_table->setColumnWidth(2, 185);
        m_table->setColumnWidth(3, 125);
        m_table->setColumnWidth(4, 125);
        m_table->setColumnWidth(5, 120);
        m_table->sortByColumn(0, Qt::AscendingOrder);
        m_table->setSortingEnabled(true);
        connect(mode, QOverload<int>::of(&QComboBox::currentIndexChanged), filter, &PairFilter::setMode);
        connect(search, &QLineEdit::textChanged, filter, &PairFilter::setSearch);
        connect(m_table->selectionModel(), &QItemSelectionModel::selectionChanged, this, [this] {
            m_open->setEnabled(!m_verifying && m_table->selectionModel()->hasSelection());
        });
        connect(mode, QOverload<int>::of(&QComboBox::currentIndexChanged), this, &RelocationDialog::showResults);
        connect(search, &QLineEdit::textChanged, this, &RelocationDialog::showResults);
        mode->setEnabled(true);
        search->setEnabled(true);
        m_copy->setEnabled(true);
        if (m_review.pairs.size() > 4096) m_copy->setText(tr("Copy first 4096 pairs as JSON"));
        m_close->setText(tr("Close"));
        m_note->setText(tr("Possible renames use shared text lines. Same-name matches can be unrelated. "
                           "Review only. The sync plan is unchanged.")
                        + (m_review.limited ? tr(" Similarity analysis was limited.") : QString()));
        showResults();
    });
    worker->start();
}

RelocationDialog::~RelocationDialog()
{
    m_cancelled->store(true);
}

void RelocationDialog::done(int result)
{
    m_cancelled->store(true);
    QDialog::done(result);
}

void RelocationDialog::showResults()
{
    m_summary->setText(tr("%1 of %2 matches shown    |    %3 identical    |    %4 edited    |    "
                          "%5 ambiguous files    |    %6 skipped")
        .arg(m_table->model()->rowCount()).arg(m_review.pairs.size()).arg(m_exact)
        .arg(m_review.pairs.size() - m_exact).arg(m_review.ambiguousFiles).arg(m_review.skippedPaths.size()));
}

void RelocationDialog::compareCurrent()
{
    if (m_verifying || m_cancelled->load()) return;
    const auto selected = m_table->selectionModel()->selectedRows();
    if (selected.isEmpty()) return;
    const auto pair = m_review.pairs.at(selected.first().data(Qt::UserRole).toInt());
    m_verifying = true;
    m_open->setEnabled(false);
    m_table->setEnabled(false);
    m_mode->setEnabled(false);
    m_search->setEnabled(false);
    m_close->setText(tr("Cancel"));
    m_note->setText(tr("Verifying both files against the original matches..."));
    const auto current = std::make_shared<bool>(false);
    auto *worker = QThread::create([scan = m_scan, pair, stop = m_cancelled, current] {
        *current = Folder::pairStillCurrent(scan, pair, stop.get());
    });
    connect(worker, &QThread::finished, worker, &QObject::deleteLater);
    connect(worker, &QThread::finished, this, [this, current, pair] {
        if (m_cancelled->load()) return;
        if (!*current) {
            m_verifying = false;
            m_table->setEnabled(true);
            m_mode->setEnabled(true);
            m_search->setEnabled(true);
            m_close->setText(tr("Close"));
            m_open->setEnabled(m_table->selectionModel()->hasSelection());
            m_note->setText(tr("A file changed or is no longer accessible. Run the folder comparison again."));
            return;
        }
        emit comparePair(m_scan.entries.at(pair.leftEntry).left.info.path,
                         m_scan.entries.at(pair.rightEntry).right.info.path);
        accept();
    });
    worker->start();
}

}
