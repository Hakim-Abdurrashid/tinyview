QT += core gui qml quick quickcontrols2
CONFIG += c++17
TARGET = device_check
TEMPLATE = app

include(../src/sources.pri)
SOURCES += device_check.cpp
RESOURCES += ../src/resources.qrc
