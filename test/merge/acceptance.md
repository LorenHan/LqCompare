# Text editing and merge acceptance

Run the Qt tests in a separate build directory using qmake with test/merge/EditorTools.pro, then build and launch bin/tst_editortools.exe with the Windows platform plugin. The offscreen plugin bundled with Qt 5.15.2 for Windows crashes when showing a QMessageBox on the test host.

## Shared editor tools

Use Edit tools in the comparison buffer editor or Merge tools → Edit output in a merge session. Transformations act on the selection when present, otherwise on the entire buffer. Verify each change can be undone once and that files remain unchanged until saved.

1. Uppercase converts accented lowercase letters to their uppercase forms.
2. Lowercase converts accented uppercase letters to their lowercase forms.
3. Capitalize words changes the first letter of each word and preserves combining marks.
4. Trim leading spaces and tabs removes indentation without stripping trailing spaces.
5. Trim trailing spaces and tabs preserves leading and nonbreaking spaces.
6. Indent by four spaces prefixes each selected line and preserves the final newline.
7. Remove one indent removes one tab or up to four leading spaces.
8. Expand tabs moves each tab to the next four-column stop.
9. Convert leading groups of four spaces to tabs leaves residual spaces untouched.
10. Remove duplicate lines keeps the first instance in original order and compares case exactly.
11. Remove blank lines drops empty and space-only or tab-only lines.
12. Reverse line order preserves the presence or absence of a final newline.
13. Join lines with spaces combines the selected rows into one line.
14. Sort lines alphabetically puts file10 before file2, with optional case-insensitive stable ordering.
15. Sort lines naturally orders file2 before file10.
16. Replace next replaces one literal match starting at the cursor and wraps once.
17. Replace all respects the selection, match-case and whole-word controls, reports the count, and creates a single undo step.
18. If the source buffer changes while the comparison editor is open, applying an older edit must warn and preserve the newer text.

## Merge tools and search

Use a merge with three conflicts separated by identical lines. Resolve the middle conflict before testing navigation. Verify display, search and navigation actions leave the output, undo stack and dirty revision unchanged.

19. First conflict and Last conflict jump directly to the boundaries of the active navigation mode.
20. Navigate resolved conflicts too includes the middle conflict in previous and next navigation.
21. Go to conflict uses stable one-based conflict numbers, including resolved entries.
22. List unresolved conflicts only removes the second entry while keeping the original numbering of entries 1 and 3.
23. Advance after resolving moves from the first decision to the next unresolved conflict even if resolved navigation is enabled.
24. Double-clicking the already selected conflict restores pane positions after scrolling away.
25. Copy conflict summary places all conflict numbers, source lines, resolution states and manual-edit flags on the clipboard as TSV.
26. Go to line in active pane targets the chosen source or output pane and updates the decision target.
27. Show spaces and tabs changes the display flags of all four panes.
28. Wrap long lines switches all panes between wrapping and horizontal scrolling.
29. Tab width applies a single setting of 1 to 16 columns to all four panes.
30. Find pre-fills the exact current single-line selection, preserving nonbreaking spaces.
31. Whole words excludes partial identifier matches and keeps that mode for F3 and Shift+F3.
