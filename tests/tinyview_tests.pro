QT += core gui qml quick quickcontrols2 testlib
CONFIG += c++17 testcase
TARGET = tinyview_tests
TEMPLATE = app

include(../src/sources.pri)
HEADERS += fake_tinysa.h
SOURCES += tinyview_tests.cpp fake_tinysa.cpp
RESOURCES += ../src/resources.qrc
linux: LIBS += -lutil
macx: CONFIG -= app_bundle
