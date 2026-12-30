QT += core gui widgets testlib
TEMPLATE = app
CONFIG += console c++17 testcase
CONFIG -= app_bundle
TARGET = tst_tablereview
include(../../Code/Services/Table/table.pri)
include(../../Code/Views/Table/tableview.pri)
INCLUDEPATH += ../../Code/Services/Session ../../Code/Views/Session
HEADERS += ../../Code/Services/Session/session.h ../../Code/Views/Session/comparesession.h
SOURCES += ../../Code/Services/Session/session.cpp ../../Code/Views/Session/comparesession.cpp tst_tablereview.cpp
DESTDIR = $$OUT_PWD/bin
