# External comparison and patch automation

These checks cover the Windows integration subset of [TortoiseGitMerge automation](https://tortoisegit.org/docs/tortoisegitmerge/tme-automation.html) and the native LqCompare command line. Native positional order stays left, right, ancestor and destination. Use -- to end option parsing. Only Windows recognizes the slash switches listed below.

## Launching from an external tool

1. Start a two-way text comparison with `/base:"old file.txt" /mine:"new file.txt"`. Windows drive letters, spaces and equals signs inside values survive parsing.
2. Use `/base:common /theirs:incoming /mine:working /merged:result` to launch an interactive three-way merge. Incoming is left. Opening the session does not write the result.
3. Set /basename, /theirsname, /minename and /mergedname, or --left-label and --right-label. The comparison title uses the labels while file I/O uses real paths.
4. Jump to a one-based source line with /line:12, --line=12 or --left-line=12. The default target is the right text pane.
5. Reverse a pair with /reversedpatch or --swap. Associated codecs, labels and read-only flags move with their inputs.
6. Launch a merge with --encoding and a left or right override. The ancestor and both source documents use their assigned codecs.
7. Give the GUI logger the same path as the merge target. The invocation fails before the log can create or append to the destination.
8. Request --json before or after an invalid argument. Parse errors produce a structured response with exit code 2.
9. Put a Windows patch command in a script comparison. The script rejects it instead of silently treating the inputs as an ordinary comparison.

## Unified diffs

10. Generate a unified diff with `--create-patch=example.diff before.txt after.txt` or `/createunifieddiff /origfile:before.txt /modifiedfile:after.txt /outfile:example.diff`. Supply a new destination. Each text input can be up to 32 MiB.
11. Set --context=0 to separate adjacent changes that share only context. The default is three lines.
12. Set --patch-path=src/item.txt to target one repository path even when both inputs have temporary names. The default is the left file name.
13. Use `--check-patch=example.diff --root=checkout --json` to preview creation, deletion and modification without writing anything. Results include per-file operations and per-hunk line numbers, offsets and applicability.
14. Check whether an already applied change can be undone with --reverse-patch.
15. Set --strip=0 to check patches that omit the usual a/ and b/ prefixes.
16. Use --max-offset=0 to reject relocated hunks or increase the limit for exact context matches at nearby positions.
17. Use --strip-transport-cr when the entire patch was converted to CRLF during transport. This option is explicit because source CR bytes can be significant.

Patch export returns 0 on success. Preview returns 0 when applicable and 1 when blocked. Usage errors return 2 and unreadable data or failed output returns 3. The Windows export syntax requires /outfile. There is no automatic patch application. Run `python test/automation/test_external.py -v` against the EXE and link tst_external.cpp with test/windows.mk for GUI assertions.
