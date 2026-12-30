QT += core gui widgets concurrent testlib
TEMPLATE = app
CONFIG += console c++17
CONFIG -= app_bundle
TARGET = tst_review
include(../../Code/Services/Vcs/vcs.pri)
include(../../Code/Views/Vcs/vcsview.pri)
SOURCES += tst_review.cpp
DESTDIR = $$OUT_PWD/bin
