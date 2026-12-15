// orex — a Rex client for Omarchy: shows a Rex server's terminal sessions.

#include <QFile>
#include <QGuiApplication>
#include <QQmlApplicationEngine>
#include <QQmlContext>
#include <QQuickItem>
#include <QQuickStyle>
#include <QQuickWindow>
#include <QUrl>

#include "terminalitem.h"
#include "theme.h"
#include "workspace.h"

int main(int argc, char *argv[]) {
    // ponytail: NVIDIA's egl-wayland2 (1.0.x, driver 620) keeps about 32 bytes
    // per eglSwapBuffers that it never frees, 11 MB an hour at 100 Hz; the older
    // egl-wayland frees them. Pick it while both are installed; drop this once
    // egl-wayland2 is fixed.
    const char nvWayland[] = "/usr/share/egl/egl_external_platform.d/10_nvidia_wayland.json";
    if (qEnvironmentVariableIsSet("WAYLAND_DISPLAY") && QFile::exists(nvWayland)
        && qEnvironmentVariableIsEmpty("__EGL_EXTERNAL_PLATFORM_CONFIG_FILENAMES")
        && qEnvironmentVariableIsEmpty("__EGL_EXTERNAL_PLATFORM_CONFIG_DIRS"))
        qputenv("__EGL_EXTERNAL_PLATFORM_CONFIG_FILENAMES", nvWayland);
    QGuiApplication app(argc, argv);
    app.setOrganizationName("orex");
    app.setApplicationName("orex");
    app.setApplicationVersion("0.1.0");
    app.setDesktopFileName("orex");
    QQuickStyle::setStyle("Material");
    // ponytail: distance-field text caches every CJK glyph at a large size in an
    // atlas that only grows (hundreds of MB after days of Chinese titles); native
    // glyphs are cached at the sizes drawn and stay small.
    QQuickWindow::setTextRenderType(QQuickWindow::NativeTextRendering);

    qmlRegisterType<TerminalItem>("Orex", 1, 0, "TerminalItem");

    Theme theme;
    Workspace workspace(&theme);
    QQmlApplicationEngine engine;
    engine.rootContext()->setContextProperty("theme", &theme);
    engine.rootContext()->setContextProperty("backend", &workspace);
    engine.load(QUrl("qrc:/Main.qml"));
    if (engine.rootObjects().isEmpty())
        return 1;
    workspace.setPaneArea(engine.rootObjects().first()->findChild<QQuickItem *>("paneArea"));

    // Hand the panes back before the event loop stops, so the disown
    // requests still go out.
    QObject::connect(&app, &QGuiApplication::aboutToQuit, &workspace, &Workspace::shutdown);

    workspace.start(app.arguments().value(1));
    return app.exec();
}
