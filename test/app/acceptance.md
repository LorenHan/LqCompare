# Windows, comparison rules and automation

Use two disposable folders and launch the Release build. The application checks are in `test/app/tst_save.cpp`. Run `python test/cli/test_compare.py` to exercise the executable, including failure cases and input preservation.

1. Generate a default MinGW Release build. The executable appears at `dist/windows/LqCompare.exe`, the path used by the Windows packaging workflow.
2. Use Save As on an unresolved merge, then try Save with no output assigned. Both report the conflict count before showing any file picker. Resolving and saving writes to the original destination.
3. Turn on **Rules → Patience alignment** or pass `--alignment=patience`. Unique lines anchor the comparison. Reopen a saved session and check the alignment.
4. Ignore list numbers with **Rules** or `--ignore-leading-numbers`. Compare `1. item` with `2) item`. Ordinary quantities such as `1 item` remain significant.
5. Ignore dates and timestamps with `--ignore-dates`. A changed ISO timestamp disappears while a changed log message remains visible.
6. Ignore GUIDs with `--ignore-guids`. Different valid identifiers compare equal while a change outside the identifier still counts.
7. Ignore hexadecimal addresses with `--ignore-addresses`. Two addresses with a 0x prefix compare equal while other numeric values remain significant.
8. Reset comparison rules in a single action. This clears the extra rules and restores the default alignment, whitespace, case and BOM settings without editing the documents.
9. Enable advanced rules and then change a basic rule. Check that the advanced choices persist across the change and across saving and reopening a session.
10. Use `--ignore-space-change` on text with uneven indentation. Repeated whitespace collapses while word boundaries remain significant.
11. Compare files in different encodings with `--left-encoding` and `--right-encoding`. Either side can override the common `--encoding`.
12. Compare equal text with a byte order mark on one side only. Headless results now apply the same automatic policy as the text view and expose the ignored or significant BOM verdict. Override with `--bom=ignore` or `--bom=difference`.
13. Launch a folder session with `--no-recursive`. Both the GUI and the headless runner limit the comparison to immediate children.
14. Repeat `--mask` for inclusion and exclusion rules. Masked files no longer contribute to the headless difference count or appear in the report.
15. Use `--ignore-name-case` to pair names with different spelling by case and expose the spelling mismatch in JSON.
16. Set `--time-tolerance` in milliseconds. Check the timestamp relation in the folder report. A tolerant timestamp match cannot hide content changes.
17. Use `--differences-only` to restrict the folder report to changes. The overall count stays the same.
18. Use `--details` with text files. JSON and HTML identify insertion, deletion and replacement ranges with one-based starting lines and counts. The first 4096 ranges are shown with a truncation warning when needed.
19. Use `--details` on folders. Inspect the evidence, sizes and zero-based first differing offset for an equal-size pair. An unavailable offset is -1. HTML escapes special characters in paths.
20. Use `--details` on files with mixed CRLF and LF endings. JSON identifies the affected side and reports the actual decoding used on each side.
21. Set similarity alignment and its threshold inside a script's load or compare command. Verify the command accepts these rules and later steps inherit them until explicitly changed.
22. Compare a real address, timestamp, list number or GUID against its literal placeholder. The file containing literal text such as `<HEX>` remains different even when the corresponding ignore rule and case folding are enabled.
23. Inspect an HTML report for a masked comparison. Verify the mask, excluded count and timestamp tolerance are visible. A text report in HTML records ignored BOM differences and enabled normalization rules.
