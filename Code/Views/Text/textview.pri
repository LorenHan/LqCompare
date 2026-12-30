QT += widgets
INCLUDEPATH += $$PWD $$PWD/../Session $$PWD/../../Services/Text $$PWD/../../Services/Session
HEADERS += $$PWD/textcomparesession.h $$PWD/textcompareview.h
SOURCES += $$PWD/textcomparesession.cpp $$PWD/textcompareview.cpp
include($$PWD/edittools.pri)
