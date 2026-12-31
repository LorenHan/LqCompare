# Folder comparison service: QtCore only; Files owns platform metadata access.
INCLUDEPATH += $$PWD $$PWD/../Files $$PWD/../Filter
HEADERS += $$PWD/relocations.h
SOURCES += $$PWD/relocations.cpp
HEADERS += $$PWD/foldercompare.h $$PWD/entrystatus.h $$PWD/recursionstrategy.h $$PWD/statuspalette.h
SOURCES += $$PWD/foldercompare.cpp $$PWD/entrystatus.cpp $$PWD/recursionstrategy.cpp $$PWD/statuspalette.cpp
