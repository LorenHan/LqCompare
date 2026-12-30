QT += widgets
INCLUDEPATH += $$PWD $$PWD/../Session $$PWD/../../Services/Merge $$PWD/../../Services/Text $$PWD/../../Services/Session
HEADERS += $$PWD/textmergesession.h $$PWD/textmergeview.h
SOURCES += $$PWD/textmergesession.cpp $$PWD/textmergeview.cpp
include($$PWD/../Text/edittools.pri)
