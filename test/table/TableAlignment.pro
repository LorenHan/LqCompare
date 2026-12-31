QT = core testlib
TEMPLATE = app
CONFIG += console c++17 testcase
CONFIG -= app_bundle
TARGET = tst_tablealignment
include(../../Code/Services/Table/table.pri)
SOURCES += tst_tablealignment.cpp
DESTDIR = $$OUT_PWD/bin
