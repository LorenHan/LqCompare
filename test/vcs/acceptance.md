# Git review acceptance checks

Build `test/vcs/ReviewTests.pro` in a separate build directory with Qt 5.15.2 and run
`bin/tst_review.exe` with `QT_QPA_PLATFORM=offscreen` and Git on PATH. The suite creates
temporary repositories. Its test functions cover several checks each. The numbered
entries below describe user-visible behavior, not separate Qt test functions.

## Changes and conflict review

1. Open **HEAD → working tree** in a conflicted merge. An unresolved file appears once as a conflict even after restoring its HEAD contents without staging.
2. List an untracked file in **Index → working tree**, then stage and edit it externally. Opening the old row asks for a refresh instead of comparing against a false empty source.
3. List a staged addition and unstage it before opening the row. The comparison is refused. A genuine zero-byte addition still opens.
4. For a conflict, open **Review → Compare conflict stages**. Compare ours against theirs or either side against the common base and check the exact stage contents.
5. Resolve and stage the conflict externally. Reusing the old conflict action reports that neither stage exists and opens no empty comparison.
6. Enable **Match path case**. Searching for `New` distinguishes `New.cpp` from `new.txt`, including rename paths.
7. Enable **Search file names only**. A match confined to a parent directory disappears. Matches in old and new leaf names remain.
8. Enable **Hide untracked files**. Tracked changes remain visible. **Reset change filters** restores the unfiltered list.
9. Select a file and use **Copy selected relative path**. Paste its repository-relative name without a status prefix.
10. Filter several rows and use **Copy visible paths**. Paste only visible names in displayed order, one per line.
11. Export visible changes to JSON. Check the two sources, full revision IDs where applicable, status, both paths and conflict flag. Hidden rows are absent.
12. In revision comparison, choose **Swap**. The two draft references exchange places and the applied comparison stays unchanged until refresh.

## History

13. Select a renamed file in a commit and compare with the working tree. The left snapshot uses the file at the selected commit and the right contains unstaged edits.
14. Compare that commit with the index. The right snapshot contains only staged data even when the same file has later edits.
15. Use **History → Copy full commit ID**. Paste the exact object ID instead of its display abbreviation.
16. Copy the full commit message. The clipboard includes the body and original line breaks.
17. Filter by the selected author's email. The query uses the raw email between angle brackets and preserves the current scope.
18. Export loaded history as JSON. Check the applied filters, complete messages, parent IDs, references and pagination indicator.
19. Search for different-case author and message text. **Ignore case in author and message** applies to both fields and honors the selected path.
20. Enable **Merge commits only**. Ordinary commits disappear from the query, including later pages.
21. Enable **Follow first parent only** on a merged branch. The mainline remains visible and side-branch commits are excluded before pagination.

## Blame

22. Search forward and backward for source text. Results wrap within visible lines, respect **Match case** and preserve the precise hit inside a folded block.
23. Use **Go to line** with a final line number. The exact line is selected even when folded. A hidden target leaves the selection unchanged.
24. Compare an attributed line with the working tree after a rename. Check the historical original path against today's file and its unstaged contents.
25. Compare the same line with the loaded revision. Check the pinned file contents without local edits.
26. Copy the source line inside a folded block. Paste its underlying text without line numbers or folding annotations.
27. Copy the original commit and location. The result contains the full ID, historical path and original line number.
28. Limit attribution to the selected commit or original path. Each filter composes with author selection. Reset restores all lines without changing folding.
29. Filter by a literal substring of the commit summary. Matching ignores case and a hidden selection is cleared.
30. Export visible attribution as JSON. Every visible source line has its own complete attribution record even if the display combines several lines.
31. Try to export over the loaded file or Git metadata in a disposable repository. The original bytes remain unchanged. A new JSON destination succeeds.

The regression suite additionally checks a Git intent-to-add placeholder and a file
ending with an incomplete UTF-8 sequence. No Git review command stages, resolves,
checks out or edits a repository file. Report export writes only the chosen file.
