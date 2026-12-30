QT += core gui widgets testlib
TEMPLATE = app
CONFIG += console c++17
CONFIG -= app_bundle
TARGET = tst_editortools
CODE = $$PWD/../../Code
include($$CODE/Services/Text/text.pri)
include($$CODE/Services/Merge/merge.pri)
include($$CODE/Views/Text/textview.pri)
include($$CODE/Views/Merge/mergeview.pri)
INCLUDEPATH += $$CODE/Services/Session $$CODE/Views/Session
HEADERS += $$CODE/Services/Session/session.h $$CODE/Views/Session/comparesession.h
SOURCES += $$CODE/Services/Session/session.cpp $$CODE/Views/Session/comparesession.cpp $$PWD/tst_editortools.cpp
DESTDIR = $$OUT_PWD/bin
