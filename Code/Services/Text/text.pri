INCLUDEPATH += $$PWD
HEADERS += $$PWD/movedlines.h
SOURCES += $$PWD/movedlines.cpp
HEADERS += $$PWD/textdocument.h $$PWD/textdiff.h $$PWD/linesimilarity.h $$PWD/linereplacements.h $$PWD/compareconclusion.h $$PWD/intraline.h
SOURCES += $$PWD/textdocument.cpp $$PWD/textdiff.cpp $$PWD/linesimilarity.cpp $$PWD/linereplacements.cpp $$PWD/compareconclusion.cpp
# Reuse the same atomic destination snapshot/check as merge output.
include($$PWD/../Merge/mergeoutput.pri)
