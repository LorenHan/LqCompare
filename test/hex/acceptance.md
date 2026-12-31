# Hex review acceptance

Baseline `72853b2`. The comparison remains read-only and uses absolute offsets. Open **Review** on the Hex Compare toolbar for these actions. Click a pane or select a search side to choose the active snapshot. Selection actions use one byte at the cursor when there is no selection.

## Sources

- BC refers to the [Beyond Compare 5 Hex Compare commands](https://www.scootersoftware.com/v5help/commandshex.html). It guides selection, viewing, statistics and reporting.
- Colors refers to the [Beyond Compare file colors options](https://www.scootersoftware.com/v5help/optionsfilecolor.html).
- Inspector and Bookmarks refer to the ImHex [Data Inspector](https://docs.werwolv.net/imhex/views/data-inspector) and [Bookmarks](https://docs.werwolv.net/imhex/views/bookmarks).
- HEX IDs refer to the [local action requirements](../../docs/PRD-actions.md#hex-001). Extension marks a project-specific workflow. Fix marks a defect in the baseline. These scenarios cover individual behaviors within the larger requirements.

## Checks

Each entry includes a manual check and the corresponding automated test. Keyboard variants and individual numeric formats share one entry per behavior.

1. **Contiguous byte selection** (BC). Drag backwards across three bytes and hold Shift while moving the cursor. Check both highlights and the inclusive byte count. Ctrl+A selects the active file only. `dragAndShiftSelection`
2. **Select by offset and length** (extension). Enter `1 + 0x2` in Select bytes. Verify two bytes are selected and a zero length or overflowing range leaves that selection intact. `preciseRangeValidation`
3. **Select logical blocks** (extension). Select a partial final row, then expand to its full difference region across the row boundary. `rowAndRegion`
4. **Recover the last matched bytes** (extension). Find a sequence, switch sides, then select Last search match. Verify the original side and complete range are restored. `selectionAsSearchAndHistory`
5. **Binary clipboard transfer** (BC, HEX-007). Copy a range containing NUL and FF. Verify the raw octet stream and readable hex text both reflect the loaded snapshot after the source changes. `snapshotAndSerialization`
6. **Addressed dump** (extension). Copy a range with printable and control bytes. Verify line addresses, hex columns and dots for nonprinting bytes. `snapshotAndSerialization`
7. **C source export** (HEX-007). Copy 00 41 FF as a C array. Verify unsigned, two-digit literals and a complete declaration. `snapshotAndSerialization`
8. **XOR mask** (extension). Copy the bit differences of two selected ranges. Check a one-sided tail leaves the clipboard untouched. `snapshotAndSerialization`, `unavailableSelectionPreservesClipboard`
9. **Extract a binary file** (HEX-007). Export a range after modifying the source on disk. Verify the snapshot bytes and refusal to overwrite an existing file or recreate a removed source path. `exportCreatesOnlyFreshFiles`
10. **Selection statistics** (BC, extension). Compare ABAB against ABYZQ. Select the left file and check two changed bytes, four printable bytes, two distinct values and entropy of one bit per byte. `statisticsAndSummary`
11. **Range bookmarks** (Bookmarks). Mark a selected range and a separate cursor position. Cycle through them in both directions, then reload and check the old marks are gone. `bookmarksOwnRangesAndExpireOnReload`
12. **Active-side end navigation** (extension). On the shorter side, go to its last byte while the shared file end still falls on the longer side. `unavailableSelectionPreservesClipboard`
13. **Relative address navigation** (extension). Enter `+0x20`, then `-17` in Offset. Check offset 15 and an error without movement for a displacement beyond the file. `relativeJumpAndPaging`
14. **Page navigation** (extension). Press Page Down and Page Up. Verify the caret moves by the visible row count and returns to the same column. `relativeJumpAndPaging`
15. **Paired numeric inspector** (Inspector). Inspect bits, signed and unsigned integers and floating-point values on both sides. Toggle byte order and check truncated words disappear at EOF. `inspectorEndianAndFollow`
16. **Follow a binary pointer** (Inspector). Interpret 04 00 00 00 as an unsigned 32-bit file offset. Little endian jumps to byte four. Big endian rejects the out-of-file destination. `inspectorEndianAndFollow`
17. **Interactive difference browser** (HEX-003). Compare ABCD against AZWDQ. Double-click a range to select it and switch to single-byte rows. Verify missing data shows EOF. `differenceBrowserAndReport`
18. **CSV difference report** (BC, HEX-007). Copy region offsets, lengths and the first eight bytes on either side. Verify the clipboard stays unchanged above the region limit. `differenceBrowserAndReport`, `boundedRegionEnumeration`
19. **Comparison summary** (BC, HEX-003). Verify first and last changed addresses, percentage changed over the full extent and count of unpaired bytes for unequal files. `statisticsAndSummary`
20. **Find from selection** (extension). Select AB in ABxxAB and use it as the search. Verify the hex query resolves the second occurrence. `selectionAsSearchAndHistory`
21. **Erase recent queries** (extension). Clear history after finding a match. Verify the current query stays editable and the session history becomes empty. `selectionAsSearchAndHistory`
22. **UTF-16 literal search** (extension). Find one Latin and one Greek character in both byte orders without a BOM. Verify the four-byte match and the input limit. `utf16Search`
23. **F3 after a manual jump** (fix). Jump directly to another occurrence or switch files. Repeat search must consider that byte before advancing past a confirmed hit. `repeatAfterManualMoveOrSideChange`
24. **Vertical stacking** (BC). Stack the two panes and confirm the splitter changes orientation while both views remain interactive. `geometryAndDisplay`
25. **Compact columns and address format** (BC, HEX-009). Hide the address or ASCII column and click a remaining byte. Restore addresses, choose decimal and verify row 16 reads 000000016. `geometryAndDisplay`
26. **Byte grouping** (HEX-009). Group by four bytes. Check group gaps are inert and both the hex and ASCII columns still select the correct offset. `geometryAndDisplay`
27. **Linked horizontal scrolling** (extension). Choose wide rows, scroll one pane, then enable the link and verify both scroll positions track each other. `linkedHorizontalAndAsciiFocus`
28. **Hex font zoom** (BC). Enlarge and reset the pane font, verifying byte selection follows the new font metrics. `geometryAndDisplay`
29. **Stable ASCII cursor** (fix). At 64 bytes per row scroll to the ASCII tail, then click its last byte. Verify it stays visible instead of jumping to the hex column. `linkedHorizontalAndAsciiFocus`
30. **Keyboard pane activation** (fix). Tab into the right pane and verify search and copy target that side even without a mouse click. `keyboardFocusChoosesSide`
31. **Byte classification colors** (Colors, HEX-009). Enable class colors and alternating rows. Compare equal control, printable and high bytes, then check difference highlighting takes precedence. `geometryAndDisplay` covers settings and rendering. Verify colors visually.

## Aligned review

Enable **Aligned edits** on the toolbar to inspect content-based ranges next to the absolute-offset panes. The table shows the real offsets, byte lengths and first eight bytes on each side. A zero-length side is a gap. Double-click its counterpart to select the original bytes. **Modified only** hides insertion and deletion ranges. **Copy aligned CSV** uses the visible filter and decimal byte offsets.

The alignment reads the open snapshots. Matching ends and pure gaps are handled across pages. More complex windows support up to 8 MiB per side after trimming common ends. The summary marks approximate pairing when alignment uses sampled matching blocks or the linear fallback. Counts cover the full window. The list shows the first 4,096 ranges before filtering and disables CSV when truncated.

Check `alignedSingleGap`, `alignedReviewNavigatesSourceOffsets`, `alignedSparseEditsAndMultipleShifts`, `alignedRepeatedBytesAndLimits` and `alignedRandomEditsRoundTrip`.

## Bounds and test execution

Range extraction, clipboard payloads and statistics accept at most 1 MiB. Search uses at most 4,096 bytes. The browser shows its first 256 entries and the total. The CSV report refuses more than 4,096 regions. Missing bytes are never padded. See `oversizedSelection`, `emptyComparisonAndClose` and `boundedRegionEnumeration`.

Build in a separate directory with Qt 5.15.2 and MinGW 8.1 32-bit. Run `qmake <path-to>/test/hex/HexReview.pro CONFIG+=release CONFIG-=debug`, `mingw32-make -j2 release` and `bin\tst_hexreview.exe -o results.txt,txt`. The suite uses Qt's offscreen platform and temporary files. Also run the existing SpecialHex and SpecialHexSearch suites with `QT_QPA_PLATFORM=offscreen`.
