# Table review acceptance

Baseline `72853b2`. The earlier app, folder, merge and VCS acceptance lists cover separate workflows. Existing numeric tolerance, source-record lookup, TSV copy, full CSV difference export, basic difference checkboxes and key alignment are excluded from this count.

The following Beyond Compare 5 manual pages informed the design. An entry marked **BC** implements the named workflow for read-only delimited tables. **Local** identifies an LqCompare extension. **Fix** identifies a defect in the baseline.

- **Rules** — [Editing Column Handling](https://www.scootersoftware.com/v5help/dlgtablecolhandling.html) discusses text case and whitespace within a particular column.
- **Commands** — [Table Compare Commands](https://www.scootersoftware.com/v5help/commandstable.html) covers exchanging sides, display filters, sorting, fitting columns and row labels.
- **Columns** — [Table Compare Columns](https://www.scootersoftware.com/v5help/sessiontablecolumns.html) describes column reordering and right-side order.
- **Layout** — [Table Compare](https://www.scootersoftware.com/v5help/viewtable.html) describes the paired views.

Use **Column rules** for T01–T06 and **Review** or the headers for the remaining checks. The automated fixture contains reordered headers, duplicate keys, short records, unmatched records and excluded fields. Review order, filters and marks apply to the current comparison and reset on replacement. Source files, actual pairing and the full difference export stay independent of the display order.

| ID | Basis | Action and expected result | Qt test |
| --- | --- | --- | --- |
| T01 | BC Rules | Enable case folding on a text field. Alpha pairs with aLPHA while key matching remains exact. | normalization(case) |
| T02 | BC Rules | Trim field edges. Leading tabs and trailing line breaks no longer cause a difference. | normalization(edges) |
| T03 | BC Rules | Collapse horizontal space runs. Repeated spaces and tabs compare like one space while embedded line breaks remain significant. | normalization(spaces), lineBreaksAndMissingRemainSignificant |
| T04 | Local | Enable Unicode NFC. A decomposed accented letter matches its precomposed equivalent without changing source text. | normalization(unicode) |
| T05 | Fix | Start with positional alignment. Accept column rules and reload. Positional alignment survives. | columnRulesRoundTrip |
| T06 | Fix | Change column options with a previously saved similarity of 0.123456789012. Reopen and verify that the threshold retains its original precision. | columnRulesRoundTrip |
| T07 | BC Commands | Exchange sides after editing an input on disk. Loaded snapshots, parsing settings, mappings and pending path drafts follow their original side. | swapSnapshotsAndDrafts |
| T08 | BC Commands | Isolate matching pairs, modified pairs or unpaired records. Switching to difference-only rows clears an incompatible matching filter. | rowFilters, conflictingFiltersAndEqualAnchor |
| T09 | Local | Filter to ambiguous keys. Both occurrences of key 4 remain available for review. | rowFilters(duplicate keys) |
| T10 | Local | Locate short records. A trailing empty field counts as present and an absent field counts as short. | rowFilters(short records) |
| T11 | Local | Audit raw differences omitted from normal comparison. Distinguish equivalent spellings from changes in ignored or display fields. | rowFilters(equivalent), rowFilters(excluded) |
| T12 | Local | Select a field and filter on its original value. A missing field does not match an empty string. | filterFromSelectionAndExactValues |
| T13 | Local | Isolate a non-contiguous selection and verify the same pairs remain on both sides. | filterFromSelectionAndExactValues |
| T14 | Local | Mark several rows, reorder them and navigate or isolate the marked set. Clear marks or reload to remove stale references. | marksSurviveSortAndClearOnReload |
| T15 | BC Commands | Sort by active-side text with stable ties and missing values last. Restore the original comparison order. | stablePairOrderingAndVisibleNavigation |
| T16 | Local | Rank pairs by changed cell count. Equal counts retain comparison order. | stablePairOrderingAndVisibleNavigation |
| T17 | Local | Navigate differences in filtered visual order. First, previous, next and last skip excluded pairs and stop at visible boundaries. | stablePairOrderingAndVisibleNavigation |
| T18 | Local | Jump between changed cells, including changes within a single row, following visible column order. | columnOrderAndCellNavigation |
| T19 | Local | Hide a noisy mapped field on both sides and restore all columns without reloading. | columnVisibility |
| T20 | Local | Suppress ignored and display-only fields while retaining compared fields. | columnVisibility |
| T21 | Local | Keep unchanged keys visible while showing only columns with differences. | columnVisibility |
| T22 | Local | Isolate unmapped source columns to inspect schema drift. | columnVisibility |
| T23 | BC Columns | Drag either header to a new position. Its partner follows without changing the source mapping. | columnOrderAndCellNavigation |
| T24 | BC Columns | Apply right source order and restore mapped order. Left-only fields follow the right-side fields. | columnOrderAndCellNavigation |
| T25 | Local | Link manual column widths, resize from the right and then unlink to resize each side independently. | layoutControls |
| T26 | BC Commands | Fit visible fields on both sides using the larger Qt content width per mapped pair. | layoutControls |
| T27 | BC Layout | Stack the two views vertically and retain the existing comparison. | layoutControls |
| T28 | Local | Unlock horizontal scrolling, move one side and relink at the active offset. | layoutControls |
| T29 | BC Commands | Hide row labels on both sides to reclaim width for data. | layoutControls |
| T30 | Local | Inspect one aligned pair across all fields. JSON string previews preserve escaping and distinguish null from empty text. Fields beyond 4096 UTF-16 units show a marked preview with the original length. | profileAndRowInspector, inspectorBoundsLongFieldWithoutChangingIt |
| T31 | Local | Profile a visible field on both sides. Count missing, empty, distinct, repeated and whitespace-only values and report the longest length. | profileAndRowInspector |
| T32 | Fix | Copy a report while the Windows clipboard is busy. A temporary lock allows a short retry. A persistent lock produces a visible error in place of a false success message. | tst_reportclipboard_win.cpp, lockedClipboardDoesNotReportSuccess |

## Reproduce

From a fresh shadow directory two levels below the repository root, run these commands with Qt 5.15.2 and matching MinGW on PATH.

```powershell
$env:QT_QPA_PLATFORM = 'offscreen'
qmake ../../test/table/TableReview.pro 'CONFIG+=release' 'CONFIG-=debug'
mingw32-make -j2 release
.\bin\tst_tablereview.exe
```

Also build and run the existing TableCompareTests and TableViewTests projects in separate shadow directories. The new suite uses temporary files and does not access the system clipboard.
