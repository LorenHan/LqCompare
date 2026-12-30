#ifndef LQCOMPARE_TABLE_TABLECOMPARE_H
#define LQCOMPARE_TABLE_TABLECOMPARE_H

#include "tabledocument.h"

#include <QString>
#include <QStringList>
#include <QVector>

namespace LqCompare::Table {

enum class ColumnMappingMode { AutoName, Position, Explicit };
enum class RowAlignment { Content, Position, Key };
enum class ColumnRole { Compare, Key, Ignore, Display };
enum class CellStatus { Equal, Different, LeftOnly, RightOnly, Ignored, NotCompared };
enum class RowStatus { Equal, Different, LeftOnly, RightOnly };

struct ColumnRule
{
    int left = -1;
    int right = -1;
    ColumnRole role = ColumnRole::Compare;
    bool numeric = false;
    double absoluteTolerance = 0;
    double relativeTolerance = 0;
    bool compareFormatting = false;
    bool ignoreCase = false;
    bool trimEdges = false;
    bool collapseSpaces = false;
    bool normalizeUnicode = false;
};

struct CompareOptions
{
    ColumnMappingMode columnMode = ColumnMappingMode::AutoName;
    RowAlignment alignment = RowAlignment::Content;
    // Used only with Explicit mapping; omitted columns are appended as Display.
    QVector<ColumnRule> columns;
    double minimumSimilarity = 0.5;
};

struct Row
{
    int left = -1;
    int right = -1;
    RowStatus status = RowStatus::Equal;
    QVector<CellStatus> cells;
    bool duplicateKey = false;
};

struct Statistics
{
    int equalRows = 0;
    int differentRows = 0;
    int leftOnlyRows = 0;
    int rightOnlyRows = 0;
    // Counts Different/LeftOnly/RightOnly cells in participating columns.
    int differentCells = 0;
    // Counts Ignore column slots in result rows, including one-sided rows.
    int ignoredCells = 0;
};

struct Result
{
    QVector<ColumnRule> columns;
    QVector<Row> rows;
    QVector<int> differences;
    Statistics statistics;
    QStringList warnings;
    QString error;
    bool ok() const { return error.isEmpty(); }
};

// Every input row occurs exactly once in a successful result. Missing cells are
// distinct from present empty strings. Inputs and source order are not modified.
Result compare(const Document &left, const Document &right,
               const CompareOptions &options = {});
QString rowStatusLabel(RowStatus status);

// Read-only CSV of every semantic table difference in aligned row/mapping
// order. User-origin header/value fields are text: followed by one JSON
// string literal, inside standard CSV quoting. An absent cell is empty with
// cell_present=0; a present empty string is text:"" with cell_present=1.
// The bounded buffer replaces output only on success. File sources are never
// changed. The optional smaller budget also permits checking capacity without
// allocating a large data set.
constexpr qint64 MaximumDifferenceClipboardCharacters = 16 * 1024 * 1024;
bool differenceReportCsv(const Document &left, const Document &right,
                         const Result &result, QString *output,
                         QString *error = nullptr,
                         qint64 maximumCharacters = MaximumDifferenceClipboardCharacters);

} // namespace LqCompare::Table

#endif
