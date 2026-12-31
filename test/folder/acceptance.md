# Folder comparison, merge review and sync safety

Use disposable left, right and ancestor directories. Build `test/folder/FolderReview.pro` with Qt 5.15 and run `bin/tst_folderreview`. The automated tests cover representative combinations. The following checks also cover interaction and timing cases for manual verification.

## Folder comparison

1. Choose **Exact name** and enter `main.cpp`. Only full leaf names match at any depth. A path containing `main.cpp.bak` is excluded.
2. Choose **Name wildcard** and enter `file-?.txt`. The wildcard matches one character in the file name and never crosses a folder boundary.
3. Enter `tar.gz` under **Extension**. The result includes `a.tar.gz` and excludes `a.gz` and `a.tar.gz.old`.
4. Turn on **Match case** while searching for `Readme`. The row for `README` disappears. The scan's name-pairing rules remain intact.
5. Enable **Exclude matches** on `*.obj` in wildcard mode. Object files disappear. Clearing the query restores all eligible rows.
6. Switch the result type between **Files**, **Folders** and **Symbolic links**. Each view contains the requested types and any required parents. The JSON output omits context-only parents.
7. Compare case-insensitively paired `Main.cpp` and `main.cpp`. Choose **Name case differs** to review the mismatched spelling even if bytes match.
8. Limit the comparison to a common prefix of a longer pair. **Partially compared** isolates rows where the prefix left the comparison inconclusive.
9. Compare two equally sized files with different bytes. **Equal size, bytes differ** includes that pair and omits unverified equal-size pairs.
10. Choose **Different sizes** to see just pairs of ordinary files with unequal byte lengths. Single-sided files are omitted.
11. Choose **Newer on left** or **Newer on right** after a timestamp scan. Only the corresponding direction appears. Times within the scan tolerance appear in neither.
12. Choose **Empty files** to find zero-byte files on either side. Missing counterparts and empty directories alone never qualify.
13. Focus a pane and use **Results > Select matching files on active side**. In-scope files on that side are selected. Other-side selections stay intact.
14. With some matching files selected, choose **Invert matching file selection on active side**. Previously unselected matching files become the selection.
15. Copy matching results as JSON. Check raw relative names, status, evidence, time comparison, exact byte counts and the first differing offset. Display reset clears all new filters without rescanning.
16. Activate a file during a rescan, or replace a listed file with a directory and press Enter. Neither action opens an obsolete comparison. A fresh valid pair still opens once.

### Reviewing paired changes

- Choose **Modified files** to review files present on both sides with a proven difference. A size mismatch qualifies, including an empty file compared with a nonempty one. Unverified matching prefixes, orphans and type conflicts stay out of this view. Recompare after copying a change to confirm that the resolved file disappears.
- Pair `SRC/Main.TxT` with `src/main.txt` by ignoring case during the scan, then enable **Match case** for display. Each original relative path finds the pair. A hybrid path such as `SRC/main.txt` finds nothing. **Exclude matches** excludes the whole pair when either path matches.
- Sort by each pane's name and modification time. Names use the selected side's spelling, and timestamps preserve the precision supplied by the file system.
- Copy the results as JSON. The shared `path` identifies the row. `leftPath` and `rightPath` contain the original relative names on the sides that exist. Valid `leftModifiedNs` and `rightModifiedNs` values are decimal strings in nanoseconds since the Unix epoch.

## Folder merge

17. Filter a merge plan by a literal path fragment. Match counts exclude context folders, and selecting a context-only parent cannot trigger a subtree decision.
18. Make a manual decision and choose **Manual decisions**. The affected row and its parents remain visible. Resetting the decision removes the row from this view.
19. Mark an item ignored and select **Ignored items**. Only intentionally omitted decisions and their parents remain.
20. Choose **Blocked by parent** after a parent decision blocks a descendant. The blocked rows appear with their ancestor chain.
21. Delete a baseline file on one side and edit it on the other. **Delete / modify** distinguishes that conflict from simultaneous edits.
22. Choose **Text merge candidates**. Only unresolved three-file content conflicts eligible for text merge remain. Resolving one removes it.
23. Navigate with **Next conflict** and **Previous conflict**. Navigation wraps, expands parents and skips resolved and filtered rows. Both buttons disable when there are no matches.
24. Edit any input or output path while a plan is displayed. Decision, preview and text merge actions disable. **Revert path edits** restores the scanned paths and keeps the manual plan.

## Sync preview and recovery

25. In a mirror preview, uncheck all deletions or all overwrites from **Review**. Each operation preserves other selections and updates the confirmation totals without writing files.
26. Review a read-only target and an equal-size overwrite with differing bytes. Each shows a distinct warning before confirmation.
27. Copy a reviewed plan as JSON, then run a confirmed disposable copy and copy the full report as JSON. Verify selection state, action IDs, fingerprints, outcomes, target paths and recovery locations in the respective exports.
28. Filter the execution report by literal path and toggle **Failed or cancelled only**. Filters intersect, plan-level errors remain visible and full report export preserves every row.
29. Supply a long exclusion list and a composed Unicode spelling for a decomposed file name. Even entries beyond 32,767 characters survive. Protected files and their parents stay off the deletion list. An unknown policy value prevents execution.
30. Cancel immediately after a copy commits. The completed file still undergoes verification. Simulate a missing or externally modified result during verification as in `restoreGuard`. Automatic restore refuses either result, preserves the backup and still accepts an unchanged verified overwrite.
