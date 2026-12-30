QT += core gui widgets testlib
CONFIG += testcase console c++17
CONFIG -= app_bundle
TEMPLATE = app
TARGET = tst_picturereview
DESTDIR = $$OUT_PWD/bin
INCLUDEPATH += ../../Code/Services/Special ../../Code/Views/Special ../../Code/Views/Session ../../Code/Services/Session
SOURCES += tst_picturereview.cpp \
    ../../Code/Services/Special/picturediff.cpp \
    ../../Code/Views/Special/picturecomparesession.cpp \
    ../../Code/Views/Special/picturecompareview.cpp \
    ../../Code/Views/Session/comparesession.cpp \
    ../../Code/Services/Session/session.cpp
HEADERS += ../../Code/Services/Special/picturediff.h \
    ../../Code/Views/Special/picturecomparesession.h \
    ../../Code/Views/Special/picturecompareview.h \
    ../../Code/Views/Session/comparesession.h \
    ../../Code/Services/Session/session.h
