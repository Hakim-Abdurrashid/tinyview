# Shared by the app and its tests.
INCLUDEPATH += $$PWD

HEADERS += \
    $$PWD/analyzer.h \
    $$PWD/autosave.h \
    $$PWD/backend.h \
    $$PWD/filepicker.h \
    $$PWD/guide.h \
    $$PWD/link.h \
    $$PWD/plot.h \
    $$PWD/protocol.h \
    $$PWD/theme.h

SOURCES += \
    $$PWD/analyzer.cpp \
    $$PWD/autosave.cpp \
    $$PWD/backend.cpp \
    $$PWD/guide.cpp \
    $$PWD/plot.cpp \
    $$PWD/protocol.cpp \
    $$PWD/theme.cpp

# Linux asks the desktop portal for its file dialogs. Windows and macOS show
# their own, which are widgets.
linux {
    QT += dbus
    HEADERS += $$PWD/portalfilepicker.h
    SOURCES += $$PWD/portalfilepicker.cpp
} else {
    QT += widgets
    HEADERS += $$PWD/nativefilepicker.h
    SOURCES += $$PWD/nativefilepicker.cpp
}

# Linux has serial code of its own. Windows and macOS use Qt Serial Port, and
# so does Linux with CONFIG+=qserialport_link, which runs the tests through it.
linux:!qserialport_link {
    SOURCES += $$PWD/link.cpp
} else {
    QT += serialport
    DEFINES += TINYVIEW_QSERIALPORT
    SOURCES += $$PWD/seriallink.cpp
}
