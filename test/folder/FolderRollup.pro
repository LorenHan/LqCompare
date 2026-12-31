QT += core gui widgets testlib concurrent
TEMPLATE = app
CONFIG += c++17 console testcase
CONFIG -= app_bundle
TARGET = tst_folderrollup
CODE_ROOT = $$clean_path($$PWD/../../Code)
include($$CODE_ROOT/Services/Files/files.pri)
include($$CODE_ROOT/Services/Folder/folder.pri)
include($$CODE_ROOT/Services/Filter/filter.pri)
include($$CODE_ROOT/Services/Session/session.pri)
INCLUDEPATH += $$CODE_ROOT/Views/Folder
HEADERS += $$CODE_ROOT/Views/Folder/folderrollup.h
SOURCES += $$CODE_ROOT/Views/Folder/folderrollup.cpp \
           $$PWD/tst_folderrollup.cpp
DESTDIR = $$OUT_PWD/bin
