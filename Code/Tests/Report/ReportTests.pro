QT += core testlib
QT -= gui
TEMPLATE = app
CONFIG += console c++17
CONFIG -= app_bundle
TARGET = tst_report
include(../../Services/Text/text.pri)
include(../../Services/Report/report.pri)
# Link the same destination guard as the application (services.pri includes Merge).
SOURCES += ../../Services/Merge/mergeoutput.cpp
SOURCES += tst_report.cpp ../../Services/Files/pathname.cpp
DISTFILES += fixtures/text-left.txt fixtures/text-right.txt
DESTDIR = $$OUT_PWD/bin
