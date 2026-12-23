// Linux only. The guard leaves an empty translation unit for the Windows clang-tidy target,
// which reads every .cpp file under src/ and tests/ with Windows flags.
#if defined(__linux__)
#include "app/linux/application.hpp"

#include "app/linux/bus_start.hpp"
#include "app/linux/dock.hpp"
#include "app/linux/edge_choice.hpp"
#include "app/linux/pointer.hpp"
#include "app/linux/settings_rules.hpp"
#include "app/linux/settings_window.hpp"
#include "app/linux/startup.hpp"
#include "app/linux/worker_link.hpp"
#include "app/linux/x11.hpp"
#include "model/layout.hpp"
#include "telemetry/linux/worker.hpp"

#include <glib-unix.h>
#include <gtk/gtk.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <csignal>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <functional>
#include <limits>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace loadbar::linux_os {
namespace {
// Gives up one GObject reference.
struct Unref {
    void operator()(gpointer object) const noexcept {
        g_object_unref(object);
    }
};
template <class T> using Ref = std::unique_ptr<T, Unref>;

PointerSpot spot_of(gdouble x, gdouble y) noexcept {
    return {static_cast<float>(x), static_cast<float>(y)};
}

// A source of the default GLib main context. The owner removes the source when it goes out of
// scope or gets another source. A callback that returns G_SOURCE_REMOVE calls release() first,
// because GLib then removes the source itself.
class Source {
  public:
    Source() = default;
    explicit Source(guint id) noexcept : id_(id) {}
    ~Source() {
        reset();
    }
    Source(const Source &) = delete;
    Source &operator=(const Source &) = delete;
    Source &operator=(Source &&other) noexcept {
        if (this != &other) {
            reset();
            id_ = std::exchange(other.id_, 0);
        }
        return *this;
    }
    void reset() noexcept {
        if (id_ != 0) {
            g_source_remove(std::exchange(id_, 0));
        }
    }
    void release() noexcept {
        id_ = 0;
    }
    explicit operator bool() const noexcept {
        return id_ != 0;
    }

  private:
    guint id_{};
};

// A signal handler of an object that lives longer than the owner (the GDK screen lives as long
// as the display). The owner disconnects the handler when it goes out of scope.
class Connection {
  public:
    Connection() = default;
    Connection(gpointer instance, gulong id) noexcept : instance_(instance), id_(id) {}
    ~Connection() {
        if (id_ != 0) {
            g_signal_handler_disconnect(instance_, id_);
        }
    }
    Connection(const Connection &) = delete;
    Connection &operator=(const Connection &) = delete;
    Connection &operator=(Connection &&other) noexcept {
        if (this != &other) {
            if (id_ != 0) {
                g_signal_handler_disconnect(instance_, id_);
            }
            instance_ = std::exchange(other.instance_, nullptr);
            id_ = std::exchange(other.id_, 0);
        }
        return *this;
    }

  private:
    gpointer instance_{};
    gulong id_{};
};

// The toplevel window of the bar and its drawing area. GTK holds a reference of a toplevel
// window (gtk_window_new) until gtk_widget_destroy, which also destroys the drawing area and the
// menu that is attached to the area. The owner holds one more reference of the window and of the
// area, so the pointers stay valid when something else destroys the window (for example a
// DestroyNotify from the X server). At the end the owner first disconnects the handlers of the
// application, so no handler runs while the window goes away.
class Window {
  public:
    Window() = default;
    ~Window() {
        if (window_ != nullptr) {
            g_signal_handlers_disconnect_by_data(area_, data_);
            g_signal_handlers_disconnect_by_data(window_, data_);
            // A second destroy of a destroyed widget does nothing.
            gtk_widget_destroy(window_);
            g_object_unref(area_);
            g_object_unref(window_);
        }
    }
    Window(const Window &) = delete;
    Window &operator=(const Window &) = delete;
    // Takes a reference of the new window and the new area. Call it one time, before the area
    // goes into the window.
    void adopt(GtkWidget *window, GtkWidget *area, gpointer data) noexcept {
        window_ = GTK_WIDGET(g_object_ref(window));
        area_ = GTK_WIDGET(g_object_ref_sink(area));
        data_ = data;
    }
    [[nodiscard]] GtkWidget *window() const noexcept {
        return window_;
    }
    [[nodiscard]] GtkWidget *area() const noexcept {
        return area_;
    }

  private:
    GtkWidget *window_{};
    GtkWidget *area_{};
    gpointer data_{};
};

// The system bus, the subscription to PrepareForSleep of logind and the watch of its bus name.
// GDBus calls no callback of a subscription or a watch after its end.
struct SleepWatch {
    SleepWatch() = default;
    ~SleepWatch() {
        if (watch != 0) {
            g_bus_unwatch_name(watch);
        }
        if (subscription != 0) {
            g_dbus_connection_signal_unsubscribe(bus.get(), subscription);
        }
    }
    SleepWatch(const SleepWatch &) = delete;
    SleepWatch &operator=(const SleepWatch &) = delete;
    Ref<GDBusConnection> bus;
    guint subscription{};
    guint watch{};
};

// The inputs of a frame that make its layout and its values: the snapshot, the logical size of
// the area, the two scales and the edge. The other settings are not in the frame, so Apply in the
// Settings window clears the frame of the tooltip text: the next good draw refreshes the text.
struct Frame {
    std::uint64_t revision{};
    float width{}, height{}, device_scale{}, text_scale{};
    Edge edge{};
    bool operator==(const Frame &) const = default;
};

// The activity guard of the tooltip (last_activity in pointer.hpp, docs/architecture.md). While a
// tooltip shows, the bar asks Mutter for the idle time of the user at this interval.
constexpr std::chrono::milliseconds kGuardInterval{100};
// The longest time from an input in the bar (in Mutter) to its pointer event in the bar. If an
// input takes longer, the guard hides the tooltip of a pointer in the bar (the next motion shows
// it again). A shorter margin hides the tooltip earlier after the pointer leaves the bar. A test
// with a headless GNOME Shell measured at most 16 ms.
constexpr std::chrono::milliseconds kGuardMargin{100};
// The longest wait for an answer of Mutter. A question with no answer stops the guard.
constexpr int kGuardTimeoutMs = 2000;
// The longest wait for the connection to the system bus (BusStart). The bar runs in this time.
constexpr std::chrono::milliseconds kSystemBusLimit{10'000};
// The longest wait for the callbacks of the cancelled calls at the end of the program (OpenCalls).
constexpr std::chrono::milliseconds kEndLimit{500};
// The shortest wait of the refresh timer, as USER_TIMER_MINIMUM on Windows. The times of the values
// of one sample are close together, so this limits the number of refreshes for their ages.
constexpr std::int64_t kRefreshMinimumMs = 10;
// The bus name and the interface have the same name.
constexpr const char *kIdleMonitor = "org.gnome.Mutter.IdleMonitor";
constexpr const char *kIdleMonitorPath = "/org/gnome/Mutter/IdleMonitor/Core";

class Application;
// An open asynchronous call of the activity guard. GIO calls the callback also after a cancel, so
// the callback reads the cancellable first and uses the application only when the call is not
// cancelled. The callback deletes the call.
struct GuardCall {
    explicit GuardCall(OpenCalls &calls) noexcept : open(calls) {
        open.opened();
    }
    ~GuardCall() {
        open.closed();
    }
    GuardCall(const GuardCall &) = delete;
    GuardCall &operator=(const GuardCall &) = delete;
    OpenCalls &open;
    Ref<GCancellable> cancel;
    Application *application{};
    // The time when the bar sent the question.
    Clock::time_point asked;
};
// Cancels the open calls of the activity guard when the owner goes out of scope.
class Cancel {
  public:
    Cancel() : cancellable_(g_cancellable_new()) {}
    ~Cancel() {
        g_cancellable_cancel(cancellable_.get());
    }
    Cancel(const Cancel &) = delete;
    Cancel &operator=(const Cancel &) = delete;
    [[nodiscard]] GCancellable *get() const noexcept {
        return cancellable_.get();
    }

  private:
    Ref<GCancellable> cancellable_;
};
// The address of the session bus for the activity guard, which starts no bus: the entries of
// DBUS_SESSION_BUS_ADDRESS that are not "autolaunch:", else the socket "bus" in XDG_RUNTIME_DIR.
// Empty when there is neither.
std::string session_bus_address() {
    const char *const address = g_getenv("DBUS_SESSION_BUS_ADDRESS");
    if (auto result = without_autolaunch(address != nullptr ? address : ""); !result.empty()) {
        return result;
    }
    const char *const runtime = g_getenv("XDG_RUNTIME_DIR");
    if (runtime == nullptr || *runtime == '\0') {
        return {};
    }
    using Text = std::unique_ptr<gchar, decltype(&g_free)>;
    const Text path(g_build_filename(runtime, "bus", nullptr), g_free);
    if (g_file_test(path.get(), G_FILE_TEST_EXISTS) == FALSE) {
        return {};
    }
    const Text value(g_dbus_address_escape_value(path.get()), g_free);
    return std::string("unix:path=") + value.get();
}

class Application {
  public:
    Application(Settings settings, std::optional<Path> file, Renderer &renderer);
    Application(const Application &) = delete;
    Application &operator=(const Application &) = delete;
    // The members end in the reverse order of their declaration: the window goes first, then
    // the signal handlers and the GLib sources, then the worker (stop and join), then the data
    // that the worker uses, and last the open D-Bus calls.
    ~Application() = default;
    // The first placement. False after a message when the bar cannot be placed.
    [[nodiscard]] bool start();
    int run();

  private:
    static gboolean on_notification(gint descriptor, GIOCondition condition,
                                    gpointer data) noexcept;
    static gboolean on_quit_signal(gpointer data) noexcept;
    static gboolean on_delete(GtkWidget *widget, GdkEvent *event, gpointer data) noexcept;
    static void on_destroy(GtkWidget *widget, gpointer data) noexcept;
    static gboolean on_draw(GtkWidget *widget, cairo_t *cairo, gpointer data) noexcept;
    static gboolean on_leave(GtkWidget *widget, GdkEventCrossing *event, gpointer data) noexcept;
    static gboolean on_motion(GtkWidget *widget, GdkEventMotion *event, gpointer data) noexcept;
    static gboolean on_button(GtkWidget *widget, GdkEventButton *event, gpointer data) noexcept;
    // A button release or a scroll event of the drawing area.
    static gboolean on_input(GtkWidget *widget, GdkEvent *event, gpointer data) noexcept;
    static void on_tip_map(GtkWidget *widget, gpointer data) noexcept;
    static void on_tip_unmap(GtkWidget *widget, gpointer data) noexcept;
    static void on_guard_bus(GObject *source, GAsyncResult *result, gpointer data) noexcept;
    static void on_guard_answer(GObject *source, GAsyncResult *result, gpointer data) noexcept;
    static gboolean on_guard_tick(gpointer data) noexcept;
    static gboolean on_query_tooltip(GtkWidget *widget, gint x, gint y, gboolean keyboard,
                                     GtkTooltip *tooltip, gpointer data) noexcept;
    static void on_settings(GtkMenuItem *item, gpointer data) noexcept;
    static void on_retry(GtkMenuItem *item, gpointer data) noexcept;
    static void on_edge(GtkMenuItem *item, gpointer data) noexcept;
    static void on_exit(GtkMenuItem *item, gpointer data) noexcept;
    static void on_screen_change(GdkScreen *screen, gpointer data) noexcept;
    static void on_property_change(GObject *object, GParamSpec *property, gpointer data) noexcept;
    static gboolean on_place(gpointer data) noexcept;
    static gboolean on_tooltip(gpointer data) noexcept;
    static gboolean on_refresh(gpointer data) noexcept;
    static void on_sleep_bus(GDBusConnection *bus, const char *error, gpointer data) noexcept;
    static void on_sleep(GDBusConnection *bus, const gchar *sender, const gchar *path,
                         const gchar *interface, const gchar *signal, GVariant *parameters,
                         gpointer data) noexcept;
    static void on_login_vanished(GDBusConnection *bus, const gchar *name, gpointer data) noexcept;

    // Runs a callback. An exception does not go back into GLib: it gives a message, exit code 1
    // and the end of the main loop.
    template <class Function> void guarded(Function &&function) noexcept;
    void quit() noexcept;
    void create_window();
    void start_worker();
    // Connects to the system bus. The bar starts and runs before the connection is there.
    void watch_sleep();
    // `bus` is null when there is no connection. `error` is then the reason.
    void sleep_bus_ready(GDBusConnection *bus, const char *error);
    // Places the bar and shows the window. Returns an empty text, or the error.
    [[nodiscard]] std::string try_place();
    void place();
    void unplace(std::string_view message);
    void notification(GIOCondition condition, bool &keep);
    void apply(WorkerLink::Update update);
    // The states that Retry monitoring can repair.
    [[nodiscard]] Recovery recovery() const noexcept;
    [[nodiscard]] SettingsActions settings_actions();
    // Apply in the Settings window, as commit_settings on Windows. True when the settings of the
    // run are the new settings.
    [[nodiscard]] bool apply_settings(Settings desired);
    void retry();
    void select_edge(Edge edge);
    void suspend(bool suspended);
    // The frame that a draw makes now. Only while the window shows (placed_).
    [[nodiscard]] Frame frame() const;
    void draw(cairo_t *cairo);
    // Starts the timer for the next text that changes with no delivery (WorkerLink::next_refresh).
    // Call it after each change of the snapshot, the settings, the pause state or of what the user
    // can read.
    void schedule_refresh();
    void queue_place() noexcept;
    void queue_draw() noexcept;
    void queue_tooltip() noexcept;
    [[nodiscard]] bool tooltip_shown() const noexcept;
    // A motion or a button event at `spot`.
    void pointer_event(PointerSpot spot);
    // Gives a shown tooltip the text of the current frame, hides it, or asks GTK to show it after
    // a wait.
    void refresh_tooltip();
    // The activity guard. It starts only on a Wayland session with a session bus. One question
    // at the start shows if Mutter answers; later questions go only while a tooltip shows.
    void start_guard();
    void guard_bus_ready(Ref<GDBusConnection> bus);
    [[nodiscard]] GuardCall *new_guard_call();
    void ask_idle();
    // `idle` is empty when the call failed.
    void guard_answer(Clock::time_point asked, std::optional<std::uint64_t> idle);
    void start_guard_questions();
    // No guard for the rest of the run, with one message.
    void guard_off(std::string_view reason);
    // Hides the tooltip as after a leave event, also when the X server has the pointer in a
    // window of another program.
    void guard_hide();
    void tip_mapped();
    void tip_unmapped();

    // The first member, so it ends last: its end runs the main context, and no source or handler
    // of the application is there at that time. The window, its strut and the worker do not wait.
    OpenCalls open_calls_{kEndLimit};
    Settings settings_;
    // The settings file that an edge of the menu and Apply write. Empty when the program writes no
    // file.
    std::optional<Path> settings_file_;
    Renderer &renderer_;
    // The data that outlives a worker: a Retry keeps the session peaks, the continuity and the
    // device inventory, as on Windows.
    Latest<Delivery> latest_;
    SessionPeaks peaks_;
    DisplayContinuity continuity_;
    Inventory inventory_;
    TemperatureCadence cadence_;
    WorkerLink link_;
    // Null after a failed start of a worker in Retry.
    std::unique_ptr<SamplingWorker> worker_;
    // The watch of the notification descriptor of worker_. It goes before the worker, which
    // closes the descriptor.
    Source notification_;
    Source refresh_;
    Source place_idle_;
    Source tooltip_idle_;
    std::array<Source, 2> quit_signals_;
    SleepWatch sleep_;
    // Empty only before watch_sleep.
    std::optional<BusStart> sleep_start_;
    std::array<Connection, 3> screen_signals_;
    // The text of the tooltip. The query puts it into the tooltip window of GTK
    // (gtk_tooltip_set_custom), and GTK takes it out when it hides that window, so the label is
    // mapped only while the tooltip shows. GTK holds its own reference while the label is in the
    // window, so the label can go after the window of the bar.
    Ref<GtkWidget> tip_;
    Window window_;
    // The menu and its items belong to the drawing area. Retry shows only when the sampling
    // stopped, as on Windows. The items of the edges have the order of Edge, and the handlers of
    // their activate signal stop while the menu sets the mark.
    GtkWidget *menu_{};
    GtkWidget *retry_item_{};
    std::array<GtkWidget *, 5> edge_items_{};
    std::array<gulong, 5> edge_handlers_{};
    // The placement of the shown window. Empty while the window is hidden.
    std::optional<DockPlacement> placed_;
    // The struts that the window manager can still count in the work areas. They stay after a
    // failed placement and after a placement with no strut.
    OwnStruts own_;
    float text_scale_{1};
    // The hover state and the position of the last pointer event (PointerState). The hover values
    // and the tooltip use only the events of the drawing area, never a pointer position that GTK
    // or the program reads from the X server: on XWayland that position can stay in the bar while
    // the pointer is on a Wayland window.
    PointerState pointer_;
    // The last good frame. The tooltip uses the layout of that frame only while a draw now makes
    // the same frame: it waits for the frame of a new snapshot, and for the frame of a new size,
    // scale, text scale or edge. Apply clears it, because the new settings can change the layout.
    std::optional<Frame> drawn_;
    bool draw_failed_{};
    // The frame of the last tooltip text.
    std::optional<Frame> tooltip_frame_;
    // GTK asked for the tooltip while the last good frame was not the current frame. The next
    // good frame asks again, because GTK does not ask again until the pointer moves. A leave
    // event ends the wait.
    bool tooltip_waits_{};
    bool sleep_message_{};
    // The last write of the settings file failed (Apply or an edge of the menu).
    bool settings_save_failed_{};
    // Retry started the current worker after a failure.
    bool restarting_{};
    bool quitting_{};
    int exit_code_{};
    // The time of the last input in the drawing area: a motion, button or scroll event. An enter
    // event does not count, because the X server can send one while the pointer is on a Wayland
    // window (PointerState). The activity guard compares the time with the last input of the user.
    Clock::time_point last_pointer_input_{};
    // The first input after the last pointer event that the guard knows (first_input_after).
    Clock::time_point first_later_input_{};
    // The activity guard: off, waiting for the first answer of Mutter, or available.
    enum class Guard : std::uint8_t { off, starting, available };
    Guard guard_{Guard::off};
    Ref<GDBusConnection> guard_bus_;
    // The questions while a tooltip shows. One question at a time is open.
    Source guard_timer_;
    bool guard_call_open_{};
    // A message about the guard went to standard error (at most one in a run).
    bool guard_message_{};
    // The map and unmap handlers of the label of the tooltip. They end before the members that
    // they use and before the window of the bar, whose end can hide the tooltip.
    std::array<Connection, 2> tip_signals_;
    // Cancels the open calls of the guard before the other members end.
    Cancel guard_cancel_;
    // The Settings window goes first, before the window of the bar and the worker.
    SettingsWindow settings_window_;
};

template <class Function> void Application::guarded(Function &&function) noexcept {
    // GLib can dispatch other ready sources in the iteration that ends the main loop, and the
    // window can be gone (on_destroy). After quit() no callback does anything.
    if (quitting_) {
        return;
    }
    try {
        function();
    } catch (const std::exception &error) {
        print_message("Loadbar stops after an error: ", error.what());
        exit_code_ = 1;
        quit();
    } catch (...) {
        print_message("Loadbar stops after an unknown exception");
        exit_code_ = 1;
        quit();
    }
}
void Application::quit() noexcept {
    // A callback can run before gtk_main (for example a notify during the realize of the window).
    // run() then does not start the main loop.
    if (!quitting_) {
        quitting_ = true;
        if (gtk_main_level() > 0) {
            gtk_main_quit();
        }
    }
}

Application::Application(Settings settings, std::optional<Path> file, Renderer &renderer)
    : settings_(std::move(settings)), settings_file_(std::move(file)), renderer_(renderer),
      settings_window_(settings_actions()) {
    quit_signals_[0] = Source(g_unix_signal_add(SIGINT, on_quit_signal, this));
    quit_signals_[1] = Source(g_unix_signal_add(SIGTERM, on_quit_signal, this));
    create_window();
    start_worker();
    watch_sleep();
    start_guard();
}
bool Application::start() {
    if (const auto error = try_place(); !error.empty()) {
        print_message("Cannot start: ", error);
        return false;
    }
    schedule_refresh();
    return true;
}
int Application::run() {
    if (!quitting_) {
        gtk_main();
    }
    return exit_code_;
}

void Application::create_window() {
    GtkWidget *const window = gtk_window_new(GTK_WINDOW_TOPLEVEL);
    GtkWidget *const area = gtk_drawing_area_new();
    window_.adopt(window, area, this);
    gtk_container_add(GTK_CONTAINER(window), area);
    GtkWindow *const top = GTK_WINDOW(window);
    gtk_window_set_title(top, "Loadbar");
    gtk_window_set_type_hint(top, GDK_WINDOW_TYPE_HINT_DOCK);
    gtk_window_set_decorated(top, FALSE);
    gtk_window_set_skip_taskbar_hint(top, TRUE);
    gtk_window_set_skip_pager_hint(top, TRUE);
    gtk_window_set_accept_focus(top, FALSE);
    gtk_window_set_focus_on_map(top, FALSE);
    // On all workspaces.
    gtk_window_stick(top);
    // The motion events start the hover (PointerState), also when the tooltips are off. The
    // activity guard uses the time of each input in the bar, also of a release and a scroll.
    gtk_widget_add_events(area, GDK_BUTTON_PRESS_MASK | GDK_BUTTON_RELEASE_MASK |
                                    GDK_POINTER_MOTION_MASK | GDK_ENTER_NOTIFY_MASK |
                                    GDK_LEAVE_NOTIFY_MASK | GDK_SCROLL_MASK |
                                    GDK_SMOOTH_SCROLL_MASK);
    gtk_widget_set_has_tooltip(area, settings_.show_tooltips ? TRUE : FALSE);
    g_signal_connect(area, "draw", G_CALLBACK(on_draw), this);
    g_signal_connect(area, "leave-notify-event", G_CALLBACK(on_leave), this);
    g_signal_connect(area, "motion-notify-event", G_CALLBACK(on_motion), this);
    g_signal_connect(area, "button-press-event", G_CALLBACK(on_button), this);
    g_signal_connect(area, "button-release-event", G_CALLBACK(on_input), this);
    g_signal_connect(area, "scroll-event", G_CALLBACK(on_input), this);
    g_signal_connect(area, "query-tooltip", G_CALLBACK(on_query_tooltip), this);
    g_signal_connect(window, "notify::scale-factor", G_CALLBACK(on_property_change), this);
    // A close request (for example from a window manager or wmctrl) is an Exit. The default
    // handler would destroy the window while the owner still holds it.
    g_signal_connect(window, "delete-event", G_CALLBACK(on_delete), this);
    // A destroy that the application did not start (an X11 DestroyNotify) also ends it.
    g_signal_connect(window, "destroy", G_CALLBACK(on_destroy), this);

    // The same values as the label of the tooltip window of GTK 3.24.
    tip_.reset(GTK_WIDGET(g_object_ref_sink(gtk_label_new(nullptr))));
    gtk_label_set_line_wrap(GTK_LABEL(tip_.get()), TRUE);
    gtk_label_set_max_width_chars(GTK_LABEL(tip_.get()), 70);
    // The label is mapped only while the tooltip window shows: the guard asks Mutter only then.
    tip_signals_[0] =
        Connection(tip_.get(), g_signal_connect(tip_.get(), "map", G_CALLBACK(on_tip_map), this));
    tip_signals_[1] = Connection(
        tip_.get(), g_signal_connect(tip_.get(), "unmap", G_CALLBACK(on_tip_unmap), this));

    menu_ = gtk_menu_new();
    // The area takes the menu (g_object_ref_sink) and destroys it with the area.
    gtk_menu_attach_to_widget(GTK_MENU(menu_), area, nullptr);
    // The items, texts and keys of the Windows menu that the Linux build has, in the same order.
    // The menu takes the floating references of the items.
    GtkMenuShell *const shell = GTK_MENU_SHELL(menu_);
    GtkWidget *const settings_item = gtk_menu_item_new_with_mnemonic("_Settings / metric details…");
    retry_item_ = gtk_menu_item_new_with_mnemonic("_Retry monitoring");
    GtkWidget *const first_separator = gtk_separator_menu_item_new();
    gtk_menu_shell_append(shell, settings_item);
    gtk_menu_shell_append(shell, retry_item_);
    gtk_menu_shell_append(shell, first_separator);
    g_signal_connect(settings_item, "activate", G_CALLBACK(on_settings), this);
    g_signal_connect(retry_item_, "activate", G_CALLBACK(on_retry), this);
    gtk_widget_show(settings_item);
    gtk_widget_show(first_separator);
    constexpr std::array<const char *, 5> edges{"_Automatic edge", "_Left", "_Top", "_Right",
                                                "_Bottom"};
    for (std::size_t index = 0; index < edges.size(); ++index) {
        GtkWidget *const item = gtk_check_menu_item_new_with_mnemonic(edges[index]);
        gtk_menu_shell_append(shell, item);
        edge_handlers_[index] = g_signal_connect(item, "activate", G_CALLBACK(on_edge), this);
        gtk_widget_show(item);
        edge_items_[index] = item;
    }
    GtkWidget *const separator = gtk_separator_menu_item_new();
    GtkWidget *const exit_item = gtk_menu_item_new_with_mnemonic("E_xit");
    gtk_menu_shell_append(shell, separator);
    gtk_menu_shell_append(shell, exit_item);
    g_signal_connect(exit_item, "activate", G_CALLBACK(on_exit), this);
    gtk_widget_show(separator);
    gtk_widget_show(exit_item);
    gtk_widget_show(area);

    GdkScreen *const screen = gtk_widget_get_screen(window);
    screen_signals_[0] = Connection(
        screen, g_signal_connect(screen, "monitors-changed", G_CALLBACK(on_screen_change), this));
    screen_signals_[1] = Connection(
        screen, g_signal_connect(screen, "size-changed", G_CALLBACK(on_screen_change), this));
    screen_signals_[2] = Connection(screen, g_signal_connect(screen, "notify::resolution",
                                                             G_CALLBACK(on_property_change), this));
    // The X11 window exists from here, so the strut is there before the first map.
    gtk_widget_realize(window);
}
void Application::start_worker() {
    worker_ = std::make_unique<SamplingWorker>(latest_, peaks_, continuity_, inventory_, cadence_,
                                               settings_, link_.generation(), link_.worker_id(),
                                               link_.paused());
    notification_ =
        Source(g_unix_fd_add(worker_->notification_fd(), G_IO_IN, on_notification, this));
}
void Application::watch_sleep() {
    // For the system bus, this only reads DBUS_SYSTEM_BUS_ADDRESS or gives the default address.
    const std::unique_ptr<gchar, decltype(&g_free)> address(
        g_dbus_address_get_for_bus_sync(G_BUS_TYPE_SYSTEM, nullptr, nullptr), g_free);
    // Not g_bus_get: a closed bus ends the process until the program has its connection.
    sleep_start_.emplace(open_calls_, address ? address.get() : "", kSystemBusLimit, on_sleep_bus,
                         this);
}
void Application::sleep_bus_ready(GDBusConnection *bus, const char *error) {
    if (bus == nullptr) {
        print_message("No system bus, so the bar does not pause in a suspend: ", error);
        return;
    }
    sleep_.bus.reset(G_DBUS_CONNECTION(g_object_ref(bus)));
    sleep_.subscription = g_dbus_connection_signal_subscribe(
        sleep_.bus.get(), "org.freedesktop.login1", "org.freedesktop.login1.Manager",
        "PrepareForSleep", "/org/freedesktop/login1", nullptr, G_DBUS_SIGNAL_FLAGS_NONE, on_sleep,
        this, nullptr);
    sleep_.watch = g_bus_watch_name_on_connection(sleep_.bus.get(), "org.freedesktop.login1",
                                                  G_BUS_NAME_WATCHER_FLAGS_NONE, nullptr,
                                                  on_login_vanished, this, nullptr);
}

void Application::place() {
    if (const auto error = try_place(); !error.empty()) {
        unplace(error);
    }
    settings_window_.update();
}
std::string Application::try_place() {
    GtkWidget *const window = window_.window();
    GdkDisplay *const display = gtk_widget_get_display(window);
    GdkScreen *const screen = gtk_widget_get_screen(window);
    const int scale = gtk_widget_get_scale_factor(window);
    const int count = gdk_display_get_n_monitors(display);
    GdkMonitor *const primary = gdk_display_get_primary_monitor(display);
    std::vector<Rect> monitors;
    std::size_t chosen{};
    for (int index = 0; index < count; ++index) {
        GdkMonitor *const monitor = gdk_display_get_monitor(display, index);
        GdkRectangle geometry{};
        gdk_monitor_get_geometry(monitor, &geometry);
        const auto bounds =
            device_rect(geometry.x, geometry.y, geometry.width, geometry.height, scale);
        if (!bounds) {
            return "Place the bar: GDK gives a monitor or a scale that is not valid";
        }
        if (monitor == primary) {
            chosen = monitors.size();
        }
        monitors.push_back(*bounds);
    }
    if (monitors.empty()) {
        return "Place the bar: GDK gives no monitor";
    }
    // GDK rounds the work area down to logical pixels, so it can reach into a panel.
    const auto areas =
        work_areas(screen, gdk_display_get_monitor(display, static_cast<int>(chosen)) == primary);
    const auto work_area = monitor_work_area(monitors[chosen], areas, scale);
    const auto [width, height] = root_size(screen);
    const ScreenSize root{width, height};
    text_scale_ = text_scale(gdk_screen_get_resolution(screen));
    const auto &snapshot = link_.snapshot();
    // The settings of the run get the converted thickness only after the X server has the strut.
    auto settings = settings_;
    const auto placement = place_dock(
        DockInput{monitors, chosen, work_area, scale, root, own_.counted(areas, scale, root)},
        settings, snapshot.processors, text_scale_, disk_widget_count(snapshot.disks, settings));
    if (!placement) {
        return utf8(error_text(placement.error()));
    }
    if (placed_ != *placement) {
        GdkWindow *const surface = gtk_widget_get_window(window);
        // Before the call: after an error, the X server can still have the new strut.
        if (placement->own) {
            own_.add(*placement->own);
        }
        if (!set_strut(surface, placement->strut ? &*placement->strut : nullptr)) {
            // The X server can keep one of the two properties, so the next placement sets the
            // strut again, also for the same placement. Each caller places the bar again,
            // hides it or stops.
            placed_.reset();
            return "Place the bar: the X server did not accept the strut of the window";
        }
        if (!placement->strut && (!placed_ || placed_->strut)) {
            print_message("The bar is on an edge between two monitors. It has no strut, so "
                          "windows can cover it.");
        }
        // All values of the placement are multiples of the scale (DockShell), so the logical
        // values are exact.
        const Rect &bounds = placement->window;
        gtk_window_move(GTK_WINDOW(window), bounds.left / scale, bounds.top / scale);
        gtk_window_resize(GTK_WINDOW(window), (bounds.right - bounds.left) / scale,
                          (bounds.bottom - bounds.top) / scale);
        // A new origin or scale of the window: the last pointer position in the area is not known.
        // A shown tooltip hides until the next motion event. A new size with the same origin and
        // scale keeps the position: a pointer that does not move has the same position in the
        // area, and a smaller window that no longer has the pointer gets a leave event.
        if (!placed_ || placed_->window.left != placement->window.left ||
            placed_->window.top != placement->window.top || placed_->scale != placement->scale) {
            pointer_.moved();
            if (tooltip_shown()) {
                queue_tooltip();
            }
        }
        placed_ = *placement;
        gtk_widget_show(window);
    }
    settings_ = std::move(settings);
    queue_draw();
    return {};
}
void Application::unplace(std::string_view message) {
    print_message(message,
                  ". The bar is hidden until a later placement succeeds: after a change "
                  "of the monitors, the scale, the text size or the processors and disks.");
    placed_.reset();
    // The pointer can be on the hidden window. After the next map, a motion event starts the hover
    // again.
    pointer_.leave();
    GtkWidget *const window = window_.window();
    // The hide also hides a shown tooltip of the area (gtk_widget_unmap).
    gtk_widget_hide(window);
    // The window manager keeps no strut for a hidden window, so an error here changes nothing.
    static_cast<void>(set_strut(gtk_widget_get_window(window), nullptr));
}

void Application::notification(GIOCondition condition, bool &keep) {
    // An eventfd gives no hang-up; an error or a closed descriptor counts as a failed worker.
    const bool broken = (condition & (G_IO_ERR | G_IO_HUP | G_IO_NVAL)) != 0;
    worker_->acknowledge();
    if (!broken && !worker_->failed()) {
        apply(link_.deliver(latest_.take(), settings_));
        return;
    }
    restarting_ = false;
    apply(link_.fail(latest_.take(), settings_));
    print_message("The sampling worker stopped. The bar shows the last values; use Retry "
                  "monitoring in the menu of the bar.");
    // The descriptor of a failed worker can stay readable, so the watch ends here.
    notification_.release();
    keep = false;
    settings_window_.update();
}
void Application::apply(WorkerLink::Update update) {
    if (update.place) {
        place();
    }
    if (update.changed) {
        queue_draw();
        schedule_refresh();
        settings_window_.update();
    }
}
Recovery Application::recovery() const noexcept {
    Recovery result;
    result.sampling = !worker_ || link_.failed();
    result.restarting = worker_ && restarting_ && link_.failed();
    result.desktop = !placed_;
    return result;
}
SettingsActions Application::settings_actions() {
    SettingsActions actions;
    actions.guard = [this](const std::function<void()> &function) { guarded(function); };
    actions.view = [this] {
        return SettingsView{settings_,  link_.snapshot(),      link_.catalog(),
                            recovery(), settings_save_failed_, text_scale_};
    };
    actions.apply = [this](Settings desired) { return apply_settings(std::move(desired)); };
    actions.retry = [this] { retry(); };
    actions.exit = [this] { quit(); };
    actions.readings_changed = [this] { schedule_refresh(); };
    return actions;
}
bool Application::apply_settings(Settings desired) {
    const auto commit = commit_settings(settings_, std::move(desired), link_.snapshot().disks,
                                        settings_file_, [this] { return try_place(); });
    if (!commit.applied) {
        // The bar could go on neither placement: the rule of each later placement holds.
        if (!commit.restore_error.empty()) {
            unplace(commit.restore_error);
        }
        settings_window_.message(kPlacementTitle, commit.placement_error);
        settings_window_.update();
        return false;
    }
    settings_save_failed_ = !commit.save_error.empty();
    if (settings_save_failed_) {
        settings_window_.message(kSaveTitle, commit.save_error);
    }
    if (commit.tooltips) {
        gtk_widget_set_has_tooltip(window_.area(), settings_.show_tooltips ? TRUE : FALSE);
    }
    // The layout of the last frame does not fit the new settings, so a query of the tooltip waits
    // for the next good frame. That frame also refreshes a shown tooltip, or hides it.
    drawn_.reset();
    tooltip_frame_.reset();
    if (commit.network) {
        link_.select_network(settings_.network_id);
    }
    // The worker measures with the new settings. The bar accepts no delivery of the old
    // settings. A new configuration of the Linux worker restarts the measurement.
    if (commit.collection && worker_) {
        link_.reconfigure();
        worker_->configure(settings_, link_.paused());
    }
    queue_draw();
    schedule_refresh();
    settings_window_.settings_changed();
    return true;
}
// As retry_monitoring on Windows: a new worker when the sampling stopped and no new worker
// starts, and a new placement when the bar is hidden.
void Application::retry() {
    const auto state = recovery();
    if (!state.can_retry()) {
        return;
    }
    if (state.sampling && !state.restarting) {
        notification_.reset();
        // Stop the old worker before the new one: the constructor clears the mailbox.
        worker_.reset();
        link_.next_worker();
        try {
            start_worker();
            restarting_ = true;
        } catch (const std::exception &error) {
            // worker_ stays empty, so the menu offers Retry again.
            print_message("Retry monitoring failed: ", error.what());
        }
    }
    if (state.desktop) {
        place();
    }
    settings_window_.update();
}
// As commit_settings on Windows: the worker gets no configure for an edge (it measures the
// same values), and a selection of the edge of the settings does not place the bar again. If
// the bar cannot go on the new edge, it goes on the old edge again.
void Application::select_edge(Edge edge) {
    const auto choice =
        choose_edge(settings_, edge, settings_file_, [this] { return try_place(); });
    if (!choice.message.empty()) {
        print_message(choice.message);
    }
    // The bar can go on neither edge: the rule of each later placement holds.
    if (choice.placement == EdgePlacement::hidden) {
        unplace(choice.error);
    }
    if (choice.placement == EdgePlacement::same || choice.placement == EdgePlacement::placed) {
        settings_save_failed_ = choice.unsaved;
    }
    // A Settings window with no change of its draft shows the new edge.
    settings_window_.settings_changed();
}
void Application::suspend(bool suspended) {
    if (!link_.set_suspended(suspended)) {
        return;
    }
    if (worker_) {
        worker_->configure(settings_, link_.paused());
    }
    queue_draw();
    schedule_refresh();
    settings_window_.update();
}
Frame Application::frame() const {
    GtkWidget *const area = window_.area();
    return {link_.revision(),
            static_cast<float>(gtk_widget_get_allocated_width(area)),
            static_cast<float>(gtk_widget_get_allocated_height(area)),
            static_cast<float>(gtk_widget_get_scale_factor(area)),
            text_scale_,
            placed_->edge};
}
void Application::draw(cairo_t *cairo) {
    if (!placed_) {
        return;
    }
    const auto current = frame();
    const BarSize size{current.width, current.height, current.device_scale, current.text_scale};
    const bool good = renderer_.draw(cairo, size, link_.snapshot(), settings_, current.edge, false,
                                     pointer_.hover(), Clock::now());
    if (!good) {
        drawn_.reset();
        if (!draw_failed_) {
            print_message("The renderer could not draw the bar. The next sample draws it again.");
            // A shown tooltip has the values of an earlier frame. The refresh hides it until a
            // good frame.
            if (tooltip_shown()) {
                queue_tooltip();
            }
        }
        draw_failed_ = true;
        return;
    }
    draw_failed_ = false;
    drawn_ = current;
    // A shown tooltip gets the values and the layout of the new frame. A query of a tooltip that
    // does not show would start the delay of GTK again, so it is asked only after a refused query.
    if (tooltip_waits_ || (tooltip_frame_ != drawn_ && tooltip_shown())) {
        queue_tooltip();
    }
}
void Application::pointer_event(PointerSpot spot) {
    last_pointer_input_ = Clock::now();
    // The frame changes only when the values show on hover. GTK asks for the tooltip after the
    // handler of the event, so the query has the new position.
    if (pointer_.event(spot) && settings_.show_hover_info && !settings_.always_show_readout) {
        queue_draw();
    }
}
void Application::refresh_tooltip() {
    const auto &spot = pointer_.spot();
    const bool shown = tooltip_shown();
    if (shown && spot && settings_.show_tooltips && placed_ && drawn_ == frame()) {
        // The text of the new frame at the position of the last pointer event. No query of GTK:
        // GTK reads the position of the pointer from the X server for each query.
        const auto text =
            utf8(metric_tooltip(renderer_.layout(), spot->x, spot->y, link_.snapshot(), settings_,
                                Clock::now(), CpuSource::proc_stat));
        if (!text.empty()) {
            tooltip_frame_ = drawn_;
            GtkLabel *const label = GTK_LABEL(tip_.get());
            if (text != gtk_label_get_text(label)) {
                gtk_label_set_text(label, text.c_str());
            }
            return;
        }
    }
    // The query refuses a tooltip without a position, without a text or before a good frame, and
    // GTK then hides it. After a wait, the query gives the tooltip of the last position. The query
    // never uses the position that GTK reads from the X server.
    if (shown || (tooltip_waits_ && spot)) {
        tooltip_waits_ = false;
        gtk_widget_trigger_tooltip_query(window_.area());
    } else if (!spot) {
        tooltip_waits_ = false;
    }
}
void Application::schedule_refresh() {
    refresh_.reset();
    const auto now = Clock::now();
    const auto deadline =
        link_.next_refresh(now, settings_, tooltip_shown() || settings_window_.readings_shown());
    if (!deadline) {
        return;
    }
    const auto wait = std::chrono::ceil<std::chrono::milliseconds>(*deadline - now).count();
    const auto delay = static_cast<guint>(std::clamp<std::int64_t>(
        wait, kRefreshMinimumMs, static_cast<std::int64_t>(std::numeric_limits<guint>::max())));
    refresh_ = Source(g_timeout_add(delay, on_refresh, this));
}
void Application::queue_place() noexcept {
    if (!place_idle_) {
        place_idle_ = Source(g_idle_add(on_place, this));
    }
}
void Application::queue_draw() noexcept {
    gtk_widget_queue_draw(window_.area());
}
// The refresh of the tooltip runs after the draw, not inside it.
void Application::queue_tooltip() noexcept {
    if (!tooltip_idle_) {
        tooltip_idle_ = Source(g_idle_add(on_tooltip, this));
    }
}
bool Application::tooltip_shown() const noexcept {
    return gtk_widget_get_mapped(tip_.get()) != FALSE;
}
void Application::start_guard() {
    const char *const wayland = g_getenv("WAYLAND_DISPLAY");
    if (wayland == nullptr || *wayland == '\0') {
        // On an X11 session the X server sends the leave events, so no guard is necessary.
        return;
    }
    const auto address = session_bus_address();
    if (address.empty()) {
        guard_off("no session bus");
        return;
    }
    guard_ = Guard::starting;
    // Not g_bus_get: it can start a new bus (dbus-launch).
    g_dbus_connection_new_for_address(
        address.c_str(),
        static_cast<GDBusConnectionFlags>(G_DBUS_CONNECTION_FLAGS_AUTHENTICATION_CLIENT |
                                          G_DBUS_CONNECTION_FLAGS_MESSAGE_BUS_CONNECTION),
        nullptr, guard_cancel_.get(), on_guard_bus, new_guard_call());
}
GuardCall *Application::new_guard_call() {
    auto call = std::make_unique<GuardCall>(open_calls_);
    call->cancel.reset(static_cast<GCancellable *>(g_object_ref(guard_cancel_.get())));
    call->application = this;
    call->asked = Clock::now();
    return call.release();
}
void Application::guard_bus_ready(Ref<GDBusConnection> bus) {
    if (!bus) {
        guard_off("no session bus");
        return;
    }
    guard_bus_ = std::move(bus);
    ask_idle();
}
void Application::ask_idle() {
    guard_call_open_ = true;
    // Mutter is part of the session: the call starts no service.
    g_dbus_connection_call(guard_bus_.get(), kIdleMonitor, kIdleMonitorPath, kIdleMonitor,
                           "GetIdletime", nullptr, G_VARIANT_TYPE("(t)"),
                           G_DBUS_CALL_FLAGS_NO_AUTO_START, kGuardTimeoutMs, guard_cancel_.get(),
                           on_guard_answer, new_guard_call());
}
void Application::guard_answer(Clock::time_point asked, std::optional<std::uint64_t> idle) {
    guard_call_open_ = false;
    if (guard_ == Guard::off) {
        return;
    }
    if (!idle) {
        guard_off(guard_ == Guard::starting ? "Mutter gives no idle time"
                                            : "a question to Mutter failed");
        return;
    }
    if (guard_ == Guard::starting) {
        guard_ = Guard::available;
        if (tooltip_shown()) {
            start_guard_questions();
        }
        return;
    }
    // An answer after the tooltip went has no function.
    if (!tooltip_shown()) {
        return;
    }
    const auto input = last_activity(asked, *idle);
    first_later_input_ = first_input_after(first_later_input_, last_pointer_input_, input);
    if (activity_outside(last_pointer_input_, first_later_input_, asked, kGuardMargin)) {
        guard_hide();
    }
}
void Application::start_guard_questions() {
    // The first question goes at once: the pointer can leave the bar in the delay of GTK.
    if (!guard_call_open_) {
        ask_idle();
    }
    if (!guard_timer_) {
        guard_timer_ =
            Source(g_timeout_add(static_cast<guint>(kGuardInterval.count()), on_guard_tick, this));
    }
}
void Application::guard_off(std::string_view reason) {
    guard_ = Guard::off;
    guard_timer_.reset();
    guard_bus_.reset();
    if (!std::exchange(guard_message_, true)) {
        print_message("The tooltip has no activity guard, so it can stay when the pointer goes "
                      "to a Wayland window: ",
                      reason);
    }
}
void Application::guard_hide() {
    tooltip_waits_ = false;
    // As after a leave event: the hover ends, and the next tooltip waits for a motion or a
    // button event in the bar.
    if (pointer_.leave() && settings_.show_hover_info && !settings_.always_show_readout) {
        queue_draw();
    }
    // When the X server has the pointer in the bar, GTK asks the query, which refuses a tooltip
    // with no position, and GTK hides the tooltip in its usual way. When the X server has the
    // pointer in a window of another program, the call does nothing.
    gtk_widget_trigger_tooltip_query(window_.area());
    if (tooltip_shown()) {
        // Then the bar hides the tooltip window of GTK itself. The window then takes the label
        // out (gtk_tooltip_set_custom with no widget). The next motion event in the bar shows a
        // new tooltip after the short delay of GTK for a second tooltip.
        GtkWidget *const window = gtk_widget_get_toplevel(tip_.get());
        if (window != tip_.get() && window != window_.window() &&
            gtk_widget_is_toplevel(window) != FALSE) {
            gtk_widget_hide(window);
        }
    }
}
void Application::tip_mapped() {
    schedule_refresh();
    if (guard_ == Guard::available) {
        start_guard_questions();
    }
}
void Application::tip_unmapped() {
    guard_timer_.reset();
    first_later_input_ = {};
    schedule_refresh();
}

gboolean Application::on_notification(gint, GIOCondition condition, gpointer data) noexcept {
    auto &self = *static_cast<Application *>(data);
    bool keep = true;
    self.guarded([&] { self.notification(condition, keep); });
    return keep ? G_SOURCE_CONTINUE : G_SOURCE_REMOVE;
}
gboolean Application::on_quit_signal(gpointer data) noexcept {
    static_cast<Application *>(data)->quit();
    return G_SOURCE_CONTINUE;
}
gboolean Application::on_delete(GtkWidget *, GdkEvent *, gpointer data) noexcept {
    static_cast<Application *>(data)->quit();
    return TRUE;
}
void Application::on_destroy(GtkWidget *, gpointer data) noexcept {
    static_cast<Application *>(data)->quit();
}
gboolean Application::on_draw(GtkWidget *, cairo_t *cairo, gpointer data) noexcept {
    auto &self = *static_cast<Application *>(data);
    self.guarded([&] { self.draw(cairo); });
    return TRUE;
}
// An enter event has no handler: it does not start the hover (PointerState), and it is no input for
// the activity guard.
gboolean Application::on_leave(GtkWidget *, GdkEventCrossing *, gpointer data) noexcept {
    auto &self = *static_cast<Application *>(data);
    self.guarded([&] {
        // GTK hides a shown tooltip, and the query refuses the tooltip until the next motion or
        // button event.
        self.tooltip_waits_ = false;
        // The frame changes only when the values show on hover.
        if (self.pointer_.leave() && self.settings_.show_hover_info &&
            !self.settings_.always_show_readout) {
            self.queue_draw();
        }
        // When the tooltip still shows after the event, the refresh hides it.
        self.queue_tooltip();
    });
    return FALSE;
}
gboolean Application::on_motion(GtkWidget *, GdkEventMotion *event, gpointer data) noexcept {
    auto &self = *static_cast<Application *>(data);
    self.guarded([&] { self.pointer_event(spot_of(event->x, event->y)); });
    return FALSE;
}
gboolean Application::on_button(GtkWidget *, GdkEventButton *event, gpointer data) noexcept {
    auto &self = *static_cast<Application *>(data);
    // Each press (also a double or a triple press) has the position of the pointer.
    self.guarded([&] { self.pointer_event(spot_of(event->x, event->y)); });
    if (event->type != GDK_BUTTON_PRESS || event->button != GDK_BUTTON_SECONDARY) {
        return FALSE;
    }
    self.guarded([&] {
        // As on Windows: Retry shows when the sampling stopped, and it is disabled while a new
        // worker starts.
        const auto state = self.recovery();
        gtk_widget_set_visible(self.retry_item_, state.needed() ? TRUE : FALSE);
        gtk_widget_set_sensitive(self.retry_item_, state.can_retry() ? TRUE : FALSE);
        // The mark shows the edge of the settings, not the edge that the automatic edge gives.
        // A change of the mark activates the item, so its handler stops for the change.
        const auto marked = static_cast<std::size_t>(std::to_underlying(self.settings_.edge));
        for (std::size_t index = 0; index < self.edge_items_.size(); ++index) {
            GtkWidget *const item = self.edge_items_[index];
            g_signal_handler_block(item, self.edge_handlers_[index]);
            gtk_check_menu_item_set_active(GTK_CHECK_MENU_ITEM(item),
                                           index == marked ? TRUE : FALSE);
            g_signal_handler_unblock(item, self.edge_handlers_[index]);
        }
        gtk_menu_popup_at_pointer(GTK_MENU(self.menu_), reinterpret_cast<const GdkEvent *>(event));
    });
    return TRUE;
}
gboolean Application::on_query_tooltip(GtkWidget *, gint, gint, gboolean keyboard,
                                       GtkTooltip *tooltip, gpointer data) noexcept {
    auto &self = *static_cast<Application *>(data);
    gboolean shown = FALSE;
    self.guarded([&] {
        // GTK gives the position that it read from the X server when its delay ended. The query
        // uses the position of the last motion or button event instead (PointerState).
        const auto &spot = self.pointer_.spot();
        if (keyboard != FALSE || !spot) {
            return;
        }
        if (!self.placed_ || self.drawn_ != self.frame()) {
            // When the last good frame is not the current frame, GTK shows no tooltip and hides
            // a shown one.
            self.tooltip_waits_ = true;
            return;
        }
        self.tooltip_frame_ = self.drawn_;
        const auto text =
            metric_tooltip(self.renderer_.layout(), spot->x, spot->y, self.link_.snapshot(),
                           self.settings_, Clock::now(), CpuSource::proc_stat);
        if (!text.empty()) {
            gtk_label_set_text(GTK_LABEL(self.tip_.get()), utf8(text).c_str());
            gtk_tooltip_set_custom(tooltip, self.tip_.get());
            shown = TRUE;
        }
    });
    return shown;
}
void Application::on_settings(GtkMenuItem *, gpointer data) noexcept {
    auto &self = *static_cast<Application *>(data);
    self.guarded([&] { self.settings_window_.show(); });
}
void Application::on_retry(GtkMenuItem *, gpointer data) noexcept {
    auto &self = *static_cast<Application *>(data);
    self.guarded([&] { self.retry(); });
}
void Application::on_edge(GtkMenuItem *item, gpointer data) noexcept {
    auto &self = *static_cast<Application *>(data);
    self.guarded([&] {
        const auto found = std::ranges::find(self.edge_items_, GTK_WIDGET(item));
        if (found != self.edge_items_.end()) {
            self.select_edge(static_cast<Edge>(found - self.edge_items_.begin()));
        }
    });
}
void Application::on_exit(GtkMenuItem *, gpointer data) noexcept {
    // The window and the worker end after the main loop, in the destructor.
    static_cast<Application *>(data)->quit();
}
void Application::on_screen_change(GdkScreen *, gpointer data) noexcept {
    auto &self = *static_cast<Application *>(data);
    self.guarded([&] { self.queue_place(); });
}
void Application::on_property_change(GObject *, GParamSpec *, gpointer data) noexcept {
    auto &self = *static_cast<Application *>(data);
    self.guarded([&] { self.queue_place(); });
}
gboolean Application::on_place(gpointer data) noexcept {
    auto &self = *static_cast<Application *>(data);
    self.place_idle_.release();
    self.guarded([&] { self.place(); });
    return G_SOURCE_REMOVE;
}
gboolean Application::on_tooltip(gpointer data) noexcept {
    auto &self = *static_cast<Application *>(data);
    self.tooltip_idle_.release();
    self.guarded([&] { self.refresh_tooltip(); });
    return G_SOURCE_REMOVE;
}
gboolean Application::on_input(GtkWidget *, GdkEvent *, gpointer data) noexcept {
    auto &self = *static_cast<Application *>(data);
    self.guarded([&] { self.last_pointer_input_ = Clock::now(); });
    return FALSE;
}
void Application::on_tip_map(GtkWidget *, gpointer data) noexcept {
    auto &self = *static_cast<Application *>(data);
    self.guarded([&] { self.tip_mapped(); });
}
void Application::on_tip_unmap(GtkWidget *, gpointer data) noexcept {
    auto &self = *static_cast<Application *>(data);
    self.guarded([&] { self.tip_unmapped(); });
}
void Application::on_guard_bus(GObject *, GAsyncResult *result, gpointer data) noexcept {
    const std::unique_ptr<GuardCall> call(static_cast<GuardCall *>(data));
    // The text of an error can have the address of the bus, so the guard does not use it.
    Ref<GDBusConnection> bus(g_dbus_connection_new_for_address_finish(result, nullptr));
    if (g_cancellable_is_cancelled(call->cancel.get()) != FALSE) {
        return;
    }
    auto &self = *call->application;
    self.guarded([&] { self.guard_bus_ready(std::move(bus)); });
}
void Application::on_guard_answer(GObject *source, GAsyncResult *result, gpointer data) noexcept {
    const std::unique_ptr<GuardCall> call(static_cast<GuardCall *>(data));
    // GDBus checks the type of the answer (G_VARIANT_TYPE("(t)")): another type is an error.
    GVariant *const reply =
        g_dbus_connection_call_finish(G_DBUS_CONNECTION(source), result, nullptr);
    std::optional<std::uint64_t> idle;
    if (reply != nullptr) {
        guint64 value = 0;
        g_variant_get(reply, "(t)", &value);
        g_variant_unref(reply);
        idle = value;
    }
    if (g_cancellable_is_cancelled(call->cancel.get()) != FALSE) {
        return;
    }
    auto &self = *call->application;
    self.guarded([&] { self.guard_answer(call->asked, idle); });
}
gboolean Application::on_guard_tick(gpointer data) noexcept {
    auto &self = *static_cast<Application *>(data);
    self.guarded([&] {
        if (!self.guard_call_open_ && self.guard_ == Guard::available && self.tooltip_shown()) {
            self.ask_idle();
        }
    });
    return G_SOURCE_CONTINUE;
}
gboolean Application::on_refresh(gpointer data) noexcept {
    auto &self = *static_cast<Application *>(data);
    self.refresh_.release();
    self.guarded([&] {
        if (self.link_.expire(Clock::now(), self.settings_)) {
            // The new frame also refreshes a shown tooltip.
            self.queue_draw();
        } else if (self.tooltip_shown() && self.placed_ && self.drawn_ == self.frame()) {
            // Only an age changed, and the bar shows no age. While the last good frame is not the
            // current frame, the next good frame refreshes the tooltip.
            self.refresh_tooltip();
        }
        self.settings_window_.update();
        self.schedule_refresh();
    });
    return G_SOURCE_REMOVE;
}
void Application::on_sleep_bus(GDBusConnection *bus, const char *error, gpointer data) noexcept {
    auto &self = *static_cast<Application *>(data);
    self.guarded([&] { self.sleep_bus_ready(bus, error); });
}
void Application::on_sleep(GDBusConnection *, const gchar *, const gchar *, const gchar *,
                           const gchar *, GVariant *parameters, gpointer data) noexcept {
    auto &self = *static_cast<Application *>(data);
    if (!g_variant_is_of_type(parameters, G_VARIANT_TYPE("(b)"))) {
        return;
    }
    gboolean start = FALSE;
    g_variant_get(parameters, "(b)", &start);
    self.guarded([&] { self.suspend(start != FALSE); });
}
// GDBus also calls this when the system bus closes. No PrepareForSleep(false) can come then, so
// a pause ends here, as after that signal.
void Application::on_login_vanished(GDBusConnection *, const gchar *, gpointer data) noexcept {
    auto &self = *static_cast<Application *>(data);
    self.guarded([&] {
        if (!self.sleep_message_) {
            self.sleep_message_ = true;
            print_message(
                "logind is not on the system bus, so the bar does not pause in a suspend");
        }
        self.suspend(false);
    });
}
} // namespace

int run_bar(Settings settings, std::optional<Path> file, Renderer &renderer) {
    int code = 1;
    {
        Application application(std::move(settings), std::move(file), renderer);
        if (application.start()) {
            code = application.run();
        }
    }
    // GTK draws the text of the menu and the tooltip with the default Pango font map of the
    // thread. Release it after the window, so a leak check does not show its font caches.
    pango_cairo_font_map_set_default(nullptr);
    return code;
}
} // namespace loadbar::linux_os
#endif
