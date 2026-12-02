QT += core gui qml quick quickcontrols2

CONFIG += c++17 release
TARGET = tinyview
TEMPLATE = app
VERSION = 0.5.0
DEFINES += TINYVIEW_VERSION=$$VERSION

include(src/sources.pri)
SOURCES += src/main.cpp
RESOURCES += src/resources.qrc

win32 {
    RC_ICONS = desktop/tinyview.ico
    QMAKE_TARGET_PRODUCT = Tinyview
    QMAKE_TARGET_DESCRIPTION = Tinyview
}

macx {
    TARGET = Tinyview
    ICON = desktop/tinyview.icns
    QMAKE_TARGET_BUNDLE_PREFIX = io.github.hakim-abdurrashid
}
