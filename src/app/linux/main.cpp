// Linux only. The guard leaves an empty translation unit for the Windows clang-tidy target,
// which reads every .cpp file under src/ and tests/ with Windows flags.
#if defined(__linux__)
#include "app/linux/application.hpp"
#include "app/linux/startup.hpp"

#include <gtk/gtk.h>

#include <exception>

namespace {
namespace os = loadbar::linux_os;

// The start order: the single-instance lock, the X11 display, the settings, the renderer and its
// font, then the worker and the window (run_bar). A second start ends at the lock and needs no
// display. A start with no display ends before it reads or writes the settings file.
int start(int argc, char **argv) {
    const auto path = os::lock_path();
    if (!path) {
        const auto step = os::lock_path_step(path.error());
        os::print_message(step.message);
        return *step.exit;
    }
    // The lock stays until start() returns.
    const auto lock = os::acquire_instance(*path);
    if (const auto step = os::lock_step(lock, *path); step.exit) {
        os::print_message(step.message);
        return *step.exit;
    }
    // GTK 3 with its X11 backend only: on a Wayland session the bar uses XWayland. GDK_BACKEND
    // can not add another backend.
    gdk_set_allowed_backends("x11");
    // The process keeps the C locale of the tests: Loadbar has no translated text, and the locale
    // of the user would change the default language of Pango and the text of system errors.
    gtk_disable_setlocale();
    if (gtk_init_check(&argc, &argv) == FALSE) {
        os::print_message("Cannot start: GTK cannot open an X11 display. Set DISPLAY to an X11 "
                          "or XWayland display.");
        return 1;
    }
    const auto settings = os::start_settings(os::settings_path());
    if (!settings.message.empty()) {
        os::print_message(settings.message);
    }
    const auto font = os::default_font_file();
    if (!font) {
        os::print_message("Cannot start: ", os::utf8(os::error_text(font.error())));
        return 1;
    }
    os::Renderer renderer(*font);
    if (const auto step = os::font_step(renderer.font_status()); !step.message.empty()) {
        os::print_message(step.message);
        if (step.exit) {
            return *step.exit;
        }
    }
    return os::run_bar(settings.settings, settings.file, renderer);
}
} // namespace

int main(int argc, char **argv) {
    try {
        return start(argc, argv);
    } catch (const std::exception &error) {
        os::print_message("Loadbar stopped: ", error.what());
    } catch (...) {
        os::print_message("Loadbar stopped: an unknown exception");
    }
    return 1;
}
#endif
