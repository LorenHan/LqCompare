QT += core gui widgets testlib concurrent
TEMPLATE = app
CONFIG += console c++17 testcase
CONFIG -= app_bundle
TARGET = tst_syncreview
CODE_ROOT = $$clean_path($$PWD/../../Code)
include($$CODE_ROOT/Services/Files/files.pri)
include($$CODE_ROOT/Services/Folder/folder.pri)
INCLUDEPATH += $$CODE_ROOT/Services/Filter
SOURCES += $$CODE_ROOT/Services/Filter/mask.cpp $$CODE_ROOT/Services/Filter/maskfilter.cpp
include($$CODE_ROOT/Services/Sync/sync.pri)
include($$CODE_ROOT/Services/Snapshot/snapshot.pri)
include($$CODE_ROOT/Views/Sync/syncview.pri)
SOURCES += $$PWD/tst_syncreview.cpp
DESTDIR = $$OUT_PWD/bin
