QT += core gui widgets sql testlib

CONFIG += c++17 console testcase
CONFIG -= app_bundle

TEMPLATE = app
TARGET = viewer_tests

INCLUDEPATH += ..

SOURCES += \
    test_mainwindow.cpp \
    ../mainwindow.cpp \
    ../translationmodel.cpp

HEADERS += \
    ../mainwindow.h \
    ../translationmodel.h

msvc {
    QMAKE_CXXFLAGS += /utf-8
}
