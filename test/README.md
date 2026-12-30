# Windows comparison and merge checks

For the next 130 changes after `72853b2`, see [specialized comparison, tabs and external tools](round2.md).

## First round

This index covers changes after `1437baa`. The four lists describe 115 user-facing behaviors. A single regression test can cover several behaviors, and the lists also include manual checks.

| Area | Checks | Where to start |
| --- | ---: | --- |
| [Application and automation](app/acceptance.md) | 23 | Text Compare → Rules, or the command line |
| [Editor and three-way merge](merge/acceptance.md) | 31 | Edit tools, Merge tools → Edit output |
| [Folder comparison, merge and sync](folder/acceptance.md) | 30 | Results, folder merge filters, sync preview → Review |
| [Git comparison, history and blame](vcs/acceptance.md) | 31 | Changes → Review, History, Blame |

## Try the command line

Run these commands from a terminal in the application directory with your own inputs. The report must be outside both input directories.

```powershell
.\LqCompare.exe --details --alignment=patience --ignore-space-change left.txt right.txt
.\LqCompare.exe --json --bom=difference --left-encoding=ISO-8859-1 --right-encoding=UTF-8 left.txt right.txt
.\LqCompare.exe --details --mask=*.cpp --mask=-*.bak --differences-only --report=html --report-file=changes.html left right
```

The exit code is 0 for equal, 1 for different, 2 for invalid arguments, 3 for input or output failure and 4 for an internal error. Text details contain line ranges and counts without source text. A significant difference in BOM presence counts separately. Folder masks define scan scope. View filters affect the displayed results only.

## Reproduce on Windows

Use Qt 5.15.2 with MinGW 8.1 32-bit and the sibling MyClass checkout described in the repository README. Put the Qt and MinGW bin directories on PATH. From the repository root, build the application first. The test makefile reuses its release objects.

```powershell
New-Item -ItemType Directory -Force build/win | Out-Null
Push-Location build/win
qmake ../../Code/LqCompare.pro CONFIG+=release CONFIG-=debug
mingw32-make -j4 release
$env:QT_QPA_PLATFORM = "windows"
mingw32-make -f ../../test/windows.mk check-one SOURCE=../../test/app/tst_save.cpp
mingw32-make -f ../../test/windows.mk check-one SOURCE=../../test/merge/tst_editortools.cpp
$env:QT_QPA_PLATFORM = "offscreen"
mingw32-make -f ../../test/windows.mk check-one SOURCE=../../test/folder/tst_folderreview.cpp
mingw32-make -f ../../test/windows.mk check-one SOURCE=../../test/vcs/tst_review.cpp
Pop-Location
python test/cli/test_compare.py -v
```

Qt test logs are under `build/win/checks`. Run desktop tests one at a time in a disposable desktop session because they exercise the clipboard and focus. The Git tests use local temporary repositories. Use the native Windows platform for message boxes. Qt 5.15.2's offscreen plugin on the test host crashed when showing a message box.

The three module suites also have standalone qmake projects. The executable tests use `dist/windows/LqCompare.exe` by default. Set `LQCOMPARE_EXE` to rerun against another build.
