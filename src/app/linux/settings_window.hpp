#pragma once

#include "app/linux/settings_rules.hpp"
#include "model/model.hpp"
#include "model/settings.hpp"
#include "model/settings_form.hpp"
#include "model/snapshot.hpp"

#include <gtk/gtk.h>

#include <array>
#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

// The Settings window of the Linux build: the controls, texts, keys, order and rules of the
// Windows window (settings_ui.cpp), on top of the shared form model (settings_form.hpp). The
// rules that need no widget are in settings_rules.hpp and readings.hpp.
namespace loadbar::linux_os {
// The state of the run that the window shows.
struct SettingsView {
    // The settings of the run (the applied settings).
    const Settings &settings;
    const Snapshot &snapshot;
    // Empty before the first delivery.
    std::shared_ptr<const Catalog> catalog;
    Recovery recovery;
    // The last save of the settings file failed.
    bool save_failed{};
    float text_scale{1};
};
// What the window asks of the application.
struct SettingsActions {
    // Runs a callback of the window. An exception in it stops the application with a message.
    std::function<void(const std::function<void()> &)> guard;
    // The current state of the run.
    std::function<SettingsView()> view;
    // Apply with a valid draft, as commit_settings on Windows. True when the settings of the run
    // are the new settings. The application shows the messages of a failure with message().
    std::function<bool(Settings)> apply;
    std::function<void()> retry;
    std::function<void()> exit;
    // The user can read the list of the readings again, or no longer (readings_shown()).
    std::function<void()> readings_changed;
};
// One window for the run. The first show() makes it; Close, the close button of the frame and
// Esc hide it.
class SettingsWindow {
  public:
    explicit SettingsWindow(SettingsActions actions);
    ~SettingsWindow();
    SettingsWindow(const SettingsWindow &) = delete;
    SettingsWindow &operator=(const SettingsWindow &) = delete;
    // Shows the window on top. A hidden window first gets the applied settings in its fields.
    void show();
    // The settings of the run changed (Apply or an edge of the menu), as commit_settings on
    // Windows: a draft with no change gets the new settings, and a changed draft stays.
    void settings_changed();
    // A new snapshot or state of the run: the device rows after a new catalog (the draft stays),
    // the status line, Retry and the readings.
    void update();
    // True while the user can read the list of the readings: the window shows and is not iconified.
    [[nodiscard]] bool readings_shown() const noexcept;
    // A message window that is modal for this window and does not stop the main loop. The text
    // also goes to standard error.
    void message(std::string_view title, std::string_view text);

  private:
    static void on_changed(GtkWidget *widget, gpointer data) noexcept;
    static void on_drive(GtkToggleButton *button, gpointer data) noexcept;
    static void on_button(GtkButton *button, gpointer data) noexcept;
    static gboolean on_delete(GtkWidget *widget, GdkEvent *event, gpointer data) noexcept;
    static gboolean on_key(GtkWidget *widget, GdkEventKey *event, gpointer data) noexcept;
    static gboolean on_state(GtkWidget *widget, GdkEventWindowState *event, gpointer data) noexcept;
    static void on_destroyed(GtkWidget *widget, gpointer data) noexcept;

    void create(const SettingsView &view);
    void populate(const SettingsView &view);
    void populate_devices(const SettingsView &view, bool committed);
    void populate_drives(const SettingsView &view, bool committed);
    void drive_toggled(GtkToggleButton *button);
    // update_settings_actions of Windows: the Hide rows, the draft, Apply, Cancel and Retry.
    void refresh_actions(const SettingsView &view);
    void refresh_retry(const Recovery &recovery);
    void refresh_status(const SettingsView &view);
    void refresh_readings(const SettingsView &view);
    [[nodiscard]] SettingsDraft draft(const SettingsView &view) const;
    void apply();
    void cancel();
    void close();
    // Gives the keyboard focus to `next` when `control` or a child of it has the focus.
    void move_focus(GtkWidget *control, GtkWidget *next);
    // Sets the sensitivity of a control. A control that loses it gives the keyboard focus to
    // `next`, as the Windows window does.
    void set_enabled(GtkWidget *control, bool enabled, GtkWidget *next);
    // Clears the state after GTK destroyed the window.
    void forget() noexcept;

    SettingsActions actions_;
    GtkWidget *window_{};
    // The fields in the order of Windows: monitor, GPU, network, edge, thickness, sampling and
    // content alignment.
    GtkWidget *monitor_{}, *gpu_{}, *network_{}, *edge_{}, *thickness_{}, *interval_{},
        *alignment_{};
    // The drive list: its label, the box of the rows in a scrolled window, and the text row of a
    // list with no disk.
    GtkWidget *drives_label_{}, *drives_{}, *drives_scroll_{}, *drives_empty_{};
    // The check boxes in the order of Windows: squares, temperatures, readout, hover, tooltips
    // and Task Manager.
    std::array<GtkWidget *, 6> checks_{};
    GtkWidget *readings_view_{};
    GtkListStore *readings_store_{};
    GtkWidget *status_{};
    GtkWidget *exit_{}, *apply_{}, *cancel_{}, *retry_{}, *close_{};
    // The identities of the rows of the GPU and the network field.
    std::array<std::vector<std::wstring>, 2> choice_ids_;
    // The catalog of the device rows.
    std::shared_ptr<const Catalog> catalog_;
    // The hidden disks of the draft, and the disks (identity and label) of the drive rows.
    HiddenDiskIds draft_hidden_;
    std::vector<std::pair<std::wstring, std::wstring>> drive_choices_;
    std::vector<GtkWidget *> drive_checks_;
    std::vector<std::wstring> reading_keys_, reading_values_;
    std::wstring notice_;
    // The fields change because of the program, not because of the user.
    bool populating_{};
    // The draft is not equal to the applied settings (settings_dirty).
    bool dirty_{};
    bool iconified_{};
    // The destructor destroys the window: no handler does anything.
    bool closing_{};
};
} // namespace loadbar::linux_os
