QT += core gui widgets testlib concurrent
TEMPLATE = app
CONFIG += c++17 console testcase
CONFIG -= app_bundle
TARGET = tst_folderreview
CODE_ROOT = $$clean_path($$PWD/../../Code)
include($$CODE_ROOT/Services/Files/files.pri)
include($$CODE_ROOT/Services/Folder/folder.pri)
include($$CODE_ROOT/Services/FolderMerge/foldermerge.pri)
include($$CODE_ROOT/Services/Session/session.pri)
include($$CODE_ROOT/Services/Filter/filter.pri)
include($$CODE_ROOT/Services/Sync/sync.pri)
include($$CODE_ROOT/Services/Snapshot/snapshot.pri)
include($$CODE_ROOT/Views/Session/sessionview.pri)
include($$CODE_ROOT/Views/Folder/folderview.pri)
include($$CODE_ROOT/Views/FolderMerge/foldermergeview.pri)
include($$CODE_ROOT/Views/Sync/syncview.pri)
SOURCES += $$PWD/tst_folderreview.cpp
RESOURCES += $$CODE_ROOT/Pictures/Pictures.qrc
DESTDIR = $$OUT_PWD/bin
