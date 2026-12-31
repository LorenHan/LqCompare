QT += core gui widgets testlib
TEMPLATE = app
CONFIG += c++17 console testcase
CONFIG -= app_bundle
TARGET = tst_archivereview
CODE_ROOT = $$clean_path($$PWD/../../Code)
include($$CODE_ROOT/Services/Archive/archive.pri)
include($$CODE_ROOT/Views/Archive/archiveview.pri)
INCLUDEPATH += $$CODE_ROOT/Services/Session $$CODE_ROOT/Views/Session
HEADERS += $$CODE_ROOT/Services/Session/session.h $$CODE_ROOT/Views/Session/comparesession.h
SOURCES += $$CODE_ROOT/Services/Session/session.cpp $$CODE_ROOT/Views/Session/comparesession.cpp
SOURCES += $$PWD/tst_archivereview.cpp
DESTDIR = $$OUT_PWD/bin
