# Linux launcher window (Qt 6 Widgets). Built by build_linux.sh; the Windows launcher builds with
# build_launcher.bat. Output: bin/mctde-launcher (window; with a command it acts as the CLI).
TEMPLATE = app
TARGET = mctde-launcher
DESTDIR = $$PWD/bin
OBJECTS_DIR = $$OUT_PWD/obj
RCC_DIR = $$OUT_PWD/rcc
MOC_DIR = $$OUT_PWD/moc
QT += widgets
CONFIG += c++17 release warn_on
CONFIG -= debug_and_release
# Keep Qt's version tag (no QT_NO_VERSION_TAGGING): it records the Qt minor this was built against,
# so tools/check_linux_binary.sh can verify it and an older Qt refuses the binary at startup with
# "version `Qt_6.x' not found" rather than crashing later on a missing symbol. Dropping the tag
# doesn't make a build run on older Qt; building against the old Qt does (tools/build_linux_release.sh).
QMAKE_CXXFLAGS_WARN_ON += -Wno-misleading-indentation
INCLUDEPATH += .

SOURCES += \
    core/install.cpp core/caches.cpp core/platform_posix.cpp \
    linux/gui.cpp linux/cli.cpp linux/steam.cpp linux/launch.cpp linux/vdf.cpp linux/pe_version.cpp linux/update.cpp linux/sha256.cpp linux/settings.cpp linux/exe_opener.cpp linux/gamepad.cpp linux/kwin_behind.cpp linux/report.cpp
HEADERS += \
    core/install.h core/caches.h core/platform.h \
    linux/cli.h linux/steam.h linux/launch.h linux/vdf.h linux/pe_version.h linux/update.h linux/sha256.h linux/version.h linux/theme.h linux/settings.h linux/exe_opener.h linux/gamepad.h linux/kwin_behind.h linux/report.h
RESOURCES += linux/resources.qrc
