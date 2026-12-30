# Specialized comparison, tabs and external tools

This index starts at `72853b2` on main. It covers 130 user-facing changes beyond [the previous 115 checks](README.md). Each link describes an operation and the expected outcome. Tests, build steps, shortcuts for the same command and supporting changes are excluded from the count.

| Area | Changes | Entry point |
| --- | ---: | --- |
| [Comparison workspace](workspace/acceptance.md) | 19 | Tabs at the end of the tab bar |
| [External tools and patch automation](automation/acceptance.md) | 17 | LqCompare.exe --help |
| [Hex review](hex/acceptance.md) | 31 | Hex Compare → Review |
| [Image analysis](picture/acceptance.md) | 31 | Picture Compare → Picture tools and the view selector |
| [Table review](table/acceptance.md) | 32 | Table Compare → Column rules and Review |

Use [the release build instructions](README.md#reproduce-on-windows). For each Qt suite below run from build/win with the matching Qt and MinGW directories on PATH. The offscreen plugin keeps clipboard tests within the test process.

```powershell
$env:QT_QPA_PLATFORM = 'offscreen'
mingw32-make -f ../../test/windows.mk check-one SOURCE=../../test/workspace/tst_workspace.cpp
mingw32-make -f ../../test/windows.mk check-one SOURCE=../../test/automation/tst_external.cpp
mingw32-make -f ../../test/windows.mk check-one SOURCE=../../test/hex/tst_hexreview.cpp
mingw32-make -f ../../test/windows.mk check-one SOURCE=../../test/picture/tst_picturereview.cpp
mingw32-make -f ../../test/windows.mk check-one SOURCE=../../test/table/tst_tablereview.cpp
$env:QT_QPA_PLATFORM = 'windows'
mingw32-make -f ../../test/windows.mk check-one SOURCE=../../test/table/tst_reportclipboard_win.cpp
python ../../test/automation/test_external.py -v
python ../../test/cli/test_compare.py -v
```

The Windows clipboard test briefly locks the system clipboard and then copies a sample report. Run it alone in a disposable desktop session.

Use the Tabs menu to open a new comparison from paths on disk. The dedicated table and picture exchange commands work on loaded snapshots. For images, reset right-only rotation, mirroring and scaling before exchanging sides. Tab aliases and pins apply to the current workspace. The patch checker never applies a patch. Hex, image and table review operations keep the source files read-only.
