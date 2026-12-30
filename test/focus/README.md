# Reviewing edits in large text comparisons

The counters below the text panes show modified, inserted and deleted lines. Keep **Align similar lines** enabled to pair rewritten lines. The default similarity threshold is 50%. A stricter threshold can split a rewrite into a deletion and an insertion.

1. Turn on **Focus edits**. The list shows one pair of original line numbers per modified line. The panes stay aligned with their full context.
2. Select a row or use **F7** and **F8**. Red and green highlights show the changed text on the left and right. Several edits on a line have separate column positions. Columns are one-based UTF-16 offsets, as in Qt text cursors. A dot represents a space, an arrow a tab and ∅ an empty span.
3. **Copy line** replaces a single line in the other buffer. Ignored line endings are preserved. Use **Undo** to revert the copy and **Save** to write to disk.
4. Turn off **Focus edits** to review complete differences including inserted and deleted lines. Reselect a difference before copying a group.

The comparison rules decide which lines are paired and which differences are ignored. Inside a paired change, the highlights compare the original text. The status reports approximate pairing for large changes. A row marked **Approx.** combines the changed middle of a long or heavily rewritten line.

## Regression checks

Build the release executable first. In the Windows release build directory run the following command for each of `tst_largechanges.cpp`, `tst_intraline.cpp` and `tst_focus.cpp`.

```powershell
mingw32-make -f ../../test/windows.mk check-one SOURCE=../../test/focus/tst_focus.cpp
```

Set `LQCOMPARE_CAPTURE_FOCUS=1` for a screenshot of the 1,000 added routes and four modified settings in `checks/focus-preview.png`.

Run `python test/focus/test_bulk_compare.py -v` at the project root for executable and Git patch checks. Set `LQCOMPARE_EXE` to test an extracted package. The JSON option `--details` keeps grouped ranges in `changes` and separates contiguous edits, additions and deletions in `lineChanges`. Each list has a 4,096-range limit. The line counters cover the entire comparison.
