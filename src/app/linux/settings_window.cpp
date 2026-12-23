// Linux only. The guard leaves an empty translation unit for the Windows clang-tidy target,
// which reads every .cpp file under src/ and tests/ with Windows flags.
#if defined(__linux__)
#include "app/linux/settings_window.hpp"

#include "app/linux/readings.hpp"
#include "app/linux/startup.hpp"
#include "platform/linux/system.hpp"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <format>
#include <string>
#include <utility>

namespace loadbar::linux_os {
namespace {
// The limit of the text fields of Windows (EM_SETLIMITTEXT).
constexpr int kMaximumText = 64;
// The reasons of the controls that have no function in the Linux build.
constexpr const char *kMonitorReason =
    "The Linux build always places the bar on the primary monitor.";
constexpr const char *kGpuReason = "The Linux build has no GPU data.";
constexpr const char *kTaskManagerReason =
    "A left click on the bar does nothing in the Linux build.";
// The check boxes, in the order of Windows.
enum Check : std::size_t { squares, temperatures, readout, hover, tooltips, task_manager };

int scaled(int value, float scale) {
    return static_cast<int>(std::lround(static_cast<float>(value) * scale));
}
bool checked(GtkWidget *button) {
    return gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(button)) != FALSE;
}
void set_checked(GtkWidget *button, bool value) {
    gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(button), value ? TRUE : FALSE);
}
int selection(GtkWidget *combo) {
    return gtk_combo_box_get_active(GTK_COMBO_BOX(combo));
}
// Replaces the rows of a combo box and selects one.
template <class Rows> void set_rows(GtkWidget *combo, const Rows &rows, std::size_t selected) {
    GtkComboBoxText *const text = GTK_COMBO_BOX_TEXT(combo);
    gtk_combo_box_text_remove_all(text);
    for (const auto &row : rows) {
        gtk_combo_box_text_append_text(text, row);
    }
    gtk_combo_box_set_active(GTK_COMBO_BOX(combo), static_cast<gint>(selected));
}
std::wstring entry_text(GtkWidget *entry) {
    return wide(gtk_entry_get_text(GTK_ENTRY(entry)));
}
// The catalog of the view, or an empty catalog before the first delivery.
const Catalog &catalog_of(const std::shared_ptr<const Catalog> &catalog) {
    static const Catalog empty;
    return catalog ? *catalog : empty;
}
void on_response(GtkDialog *dialog, gint, gpointer) noexcept {
    gtk_widget_destroy(GTK_WIDGET(dialog));
}
} // namespace

SettingsWindow::SettingsWindow(SettingsActions actions) : actions_(std::move(actions)) {}
SettingsWindow::~SettingsWindow() {
    if (window_ != nullptr) {
        // No handler of the window runs while GTK destroys it. GTK also destroys the message
        // windows (GTK_DIALOG_DESTROY_WITH_PARENT).
        closing_ = true;
        gtk_widget_destroy(window_);
    }
}

void SettingsWindow::show() {
    const auto view = actions_.view();
    // As on Windows, a hidden window gets the applied settings again, and a shown window keeps
    // its draft.
    const bool populate_fields = window_ == nullptr || gtk_widget_get_visible(window_) == FALSE;
    if (window_ == nullptr) {
        create(view);
    }
    if (populate_fields) {
        populate(view);
    }
    refresh_status(view);
    gtk_window_present_with_time(GTK_WINDOW(window_), gtk_get_current_event_time());
    refresh_readings(view);
    actions_.readings_changed();
    // Windows gives the focus to the first field. The Monitor and GPU fields are disabled in
    // the Linux build, so the focus goes to the Network field.
    gtk_widget_grab_focus(network_);
}
void SettingsWindow::settings_changed() {
    if (window_ == nullptr) {
        return;
    }
    const auto view = actions_.view();
    if (dirty_) {
        refresh_actions(view);
    } else {
        populate(view);
    }
    refresh_status(view);
    refresh_readings(view);
}
void SettingsWindow::update() {
    if (window_ == nullptr) {
        return;
    }
    const auto view = actions_.view();
    if (view.catalog != catalog_) {
        populate_devices(view, false);
    }
    refresh_status(view);
    refresh_readings(view);
}
bool SettingsWindow::readings_shown() const noexcept {
    return window_ != nullptr && !closing_ && !iconified_ &&
           gtk_widget_get_visible(window_) != FALSE;
}
void SettingsWindow::message(std::string_view title, std::string_view text) {
    print_message(std::format("{}: ", title), text);
    if (window_ == nullptr) {
        return;
    }
    // The format "%s" shows the text as it is.
    GtkWidget *const dialog = gtk_message_dialog_new(
        GTK_WINDOW(window_),
        static_cast<GtkDialogFlags>(GTK_DIALOG_MODAL | GTK_DIALOG_DESTROY_WITH_PARENT),
        GTK_MESSAGE_WARNING, GTK_BUTTONS_OK, "%s", std::string(text).c_str());
    gtk_window_set_title(GTK_WINDOW(dialog), std::string(title).c_str());
    g_signal_connect(dialog, "response", G_CALLBACK(on_response), nullptr);
    gtk_widget_show(dialog);
}

void SettingsWindow::create(const SettingsView &view) {
    const float scale = view.text_scale;
    // The rows of the Monitor field give a "changed" signal before the other controls exist.
    populating_ = true;
    window_ = gtk_window_new(GTK_WINDOW_TOPLEVEL);
    GtkWindow *const top = GTK_WINDOW(window_);
    // A window group of its own: a message window is modal only for this window, so the bar
    // keeps its pointer events and its menu. A transient window joins the group of its parent.
    GtkWindowGroup *const group = gtk_window_group_new();
    gtk_window_group_add_window(group, top);
    g_object_unref(group);
    gtk_window_set_title(top, "Loadbar Settings and current readings");
    // The size and the place of Windows: 800 x 760 DIPs times the text scale, in the work area
    // of the primary monitor minus 16, at its top left plus 8.
    GdkDisplay *const display = gtk_widget_get_display(window_);
    GdkMonitor *monitor = gdk_display_get_primary_monitor(display);
    if (monitor == nullptr && gdk_display_get_n_monitors(display) > 0) {
        monitor = gdk_display_get_monitor(display, 0);
    }
    if (monitor != nullptr) {
        GdkRectangle work{};
        gdk_monitor_get_workarea(monitor, &work);
        gtk_window_set_default_size(top, std::max(1, std::min(scaled(800, scale), work.width - 16)),
                                    std::max(1, std::min(scaled(760, scale), work.height - 16)));
        gtk_window_move(top, work.x + 8, work.y + 8);
    } else {
        gtk_window_set_default_size(top, scaled(800, scale), scaled(760, scale));
    }
    g_signal_connect(window_, "delete-event", G_CALLBACK(on_delete), this);
    g_signal_connect(window_, "key-press-event", G_CALLBACK(on_key), this);
    g_signal_connect(window_, "window-state-event", G_CALLBACK(on_state), this);
    g_signal_connect(window_, "destroy", G_CALLBACK(on_destroyed), this);

    // The fields, the check boxes and the readings scroll; the status line and the buttons stay
    // at the bottom.
    GtkWidget *const outer = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
    gtk_container_add(GTK_CONTAINER(window_), outer);
    GtkWidget *const scroll = gtk_scrolled_window_new(nullptr, nullptr);
    gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(scroll), GTK_POLICY_NEVER,
                                   GTK_POLICY_AUTOMATIC);
    gtk_box_pack_start(GTK_BOX(outer), scroll, TRUE, TRUE, 0);
    GtkWidget *const content = gtk_box_new(GTK_ORIENTATION_VERTICAL, scaled(8, scale));
    gtk_container_set_border_width(GTK_CONTAINER(content), static_cast<guint>(scaled(12, scale)));
    gtk_container_add(GTK_CONTAINER(scroll), content);

    GtkWidget *const grid = gtk_grid_new();
    gtk_grid_set_row_spacing(GTK_GRID(grid), static_cast<guint>(scaled(8, scale)));
    gtk_grid_set_column_spacing(GTK_GRID(grid), static_cast<guint>(scaled(20, scale)));
    gtk_box_pack_start(GTK_BOX(content), grid, FALSE, FALSE, 0);
    const auto thickness_label =
        std::format("Thickness (_DIPs, {:g}–{:g})", kMinimumThicknessDips, kMaximumThicknessDips);
    const std::array<const char *, 7> labels{
        "_Monitor",         "_GPU", "_Network", "_Edge", thickness_label.c_str(), "Sampling (_ms)",
        "Content alignment"};
    std::array<GtkWidget *, 7> fields{};
    int row = 0;
    for (std::size_t index = 0; index < labels.size(); ++index, ++row) {
        if (index == 3) {
            // The drive list: one check box for each disk, at most four rows high.
            drives_label_ = gtk_label_new_with_mnemonic("Dri_ves");
            gtk_label_set_xalign(GTK_LABEL(drives_label_), 0);
            gtk_widget_set_valign(drives_label_, GTK_ALIGN_START);
            drives_scroll_ = gtk_scrolled_window_new(nullptr, nullptr);
            gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(drives_scroll_), GTK_POLICY_NEVER,
                                           GTK_POLICY_AUTOMATIC);
            gtk_scrolled_window_set_shadow_type(GTK_SCROLLED_WINDOW(drives_scroll_), GTK_SHADOW_IN);
            gtk_scrolled_window_set_propagate_natural_height(GTK_SCROLLED_WINDOW(drives_scroll_),
                                                             TRUE);
            gtk_widget_set_hexpand(drives_scroll_, TRUE);
            drives_ = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
            gtk_container_add(GTK_CONTAINER(drives_scroll_), drives_);
            atk_object_set_name(gtk_widget_get_accessible(drives_scroll_), "Drive visibility");
            gtk_grid_attach(GTK_GRID(grid), drives_label_, 0, row, 1, 1);
            gtk_grid_attach(GTK_GRID(grid), drives_scroll_, 1, row, 1, 1);
            ++row;
        }
        GtkWidget *const label = gtk_label_new_with_mnemonic(labels[index]);
        gtk_label_set_xalign(GTK_LABEL(label), 0);
        GtkWidget *field{};
        if (index == 4 || index == 5) {
            field = gtk_entry_new();
            gtk_entry_set_max_length(GTK_ENTRY(field), kMaximumText);
            // Enter in a text field is Apply, the default button while the draft has a change.
            gtk_entry_set_activates_default(GTK_ENTRY(field), TRUE);
        } else {
            field = gtk_combo_box_text_new();
            // A long row (a device name or a saved row) ends in an ellipsis, so it does not make
            // the window wider than the work area. The list of the rows shows the full texts.
            GList *const cells = gtk_cell_layout_get_cells(GTK_CELL_LAYOUT(field));
            for (GList *cell = cells; cell != nullptr; cell = cell->next) {
                g_object_set(cell->data, "ellipsize", PANGO_ELLIPSIZE_END, nullptr);
            }
            g_list_free(cells);
        }
        gtk_widget_set_hexpand(field, TRUE);
        gtk_label_set_mnemonic_widget(GTK_LABEL(label), field);
        g_signal_connect(field, "changed", G_CALLBACK(on_changed), this);
        gtk_grid_attach(GTK_GRID(grid), label, 0, row, 1, 1);
        gtk_grid_attach(GTK_GRID(grid), field, 1, row, 1, 1);
        fields[index] = field;
        // The fields with no function: disabled, with the reason as their tooltip. The label is
        // disabled too, so its key goes to the next field with the same key.
        if (index == 0 || index == 1) {
            gtk_widget_set_sensitive(label, FALSE);
            gtk_widget_set_sensitive(field, FALSE);
            gtk_widget_set_tooltip_text(field, index == 0 ? kMonitorReason : kGpuReason);
        }
    }
    monitor_ = fields[0];
    gpu_ = fields[1];
    network_ = fields[2];
    edge_ = fields[3];
    thickness_ = fields[4];
    interval_ = fields[5];
    alignment_ = fields[6];
    set_rows(monitor_, std::array{"Automatic — primary monitor"}, 0);

    constexpr std::array<const char *, 6> texts{"Display CPU usage always as s_quares",
                                                "Show t_emperatures",
                                                "Always show _readout",
                                                "Show info on _hover",
                                                "Show toolti_ps",
                                                "Open _Task Manager on click"};
    for (std::size_t index = 0; index < texts.size(); ++index) {
        GtkWidget *const check = gtk_check_button_new_with_mnemonic(texts[index]);
        // A text that is too long for the window goes on more lines (BS_MULTILINE on Windows).
        gtk_label_set_line_wrap(GTK_LABEL(gtk_bin_get_child(GTK_BIN(check))), TRUE);
        g_signal_connect(check, "toggled", G_CALLBACK(on_changed), this);
        gtk_box_pack_start(GTK_BOX(content), check, FALSE, FALSE, 0);
        checks_[index] = check;
    }
    gtk_widget_set_sensitive(checks_[task_manager], FALSE);
    gtk_widget_set_tooltip_text(checks_[task_manager], kTaskManagerReason);

    GtkWidget *const readings_label =
        gtk_label_new("Current readings — keyboard and screen-reader accessible");
    gtk_label_set_xalign(GTK_LABEL(readings_label), 0);
    gtk_label_set_line_wrap(GTK_LABEL(readings_label), TRUE);
    gtk_box_pack_start(GTK_BOX(content), readings_label, FALSE, FALSE, 0);
    // The view holds the only reference of the store.
    readings_store_ = gtk_list_store_new(2, G_TYPE_STRING, G_TYPE_STRING);
    readings_view_ = gtk_tree_view_new_with_model(GTK_TREE_MODEL(readings_store_));
    g_object_unref(readings_store_);
    atk_object_set_name(gtk_widget_get_accessible(readings_view_), "Current metric readings");
    gtk_label_set_mnemonic_widget(GTK_LABEL(readings_label), readings_view_);
    GtkTreeViewColumn *const metric = gtk_tree_view_column_new_with_attributes(
        "Metric / logical processor", gtk_cell_renderer_text_new(), "text", 0, nullptr);
    gtk_tree_view_column_set_sizing(metric, GTK_TREE_VIEW_COLUMN_FIXED);
    gtk_tree_view_column_set_fixed_width(metric, scaled(180, scale));
    gtk_tree_view_column_set_resizable(metric, TRUE);
    gtk_tree_view_append_column(GTK_TREE_VIEW(readings_view_), metric);
    GtkTreeViewColumn *const reading = gtk_tree_view_column_new_with_attributes(
        "Reading, status and source", gtk_cell_renderer_text_new(), "text", 1, nullptr);
    gtk_tree_view_column_set_expand(reading, TRUE);
    gtk_tree_view_append_column(GTK_TREE_VIEW(readings_view_), reading);
    GtkWidget *const readings_scroll = gtk_scrolled_window_new(nullptr, nullptr);
    gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(readings_scroll), GTK_POLICY_AUTOMATIC,
                                   GTK_POLICY_AUTOMATIC);
    gtk_scrolled_window_set_shadow_type(GTK_SCROLLED_WINDOW(readings_scroll), GTK_SHADOW_IN);
    gtk_scrolled_window_set_min_content_height(GTK_SCROLLED_WINDOW(readings_scroll),
                                               scaled(120, scale));
    gtk_container_add(GTK_CONTAINER(readings_scroll), readings_view_);
    gtk_box_pack_start(GTK_BOX(content), readings_scroll, TRUE, TRUE, 0);

    GtkWidget *const footer = gtk_box_new(GTK_ORIENTATION_VERTICAL, scaled(8, scale));
    gtk_container_set_border_width(GTK_CONTAINER(footer), static_cast<guint>(scaled(12, scale)));
    gtk_box_pack_start(GTK_BOX(outer), footer, FALSE, FALSE, 0);
    status_ = gtk_label_new(nullptr);
    gtk_label_set_xalign(GTK_LABEL(status_), 0);
    gtk_label_set_line_wrap(GTK_LABEL(status_), TRUE);
    gtk_widget_set_no_show_all(status_, TRUE);
    gtk_box_pack_start(GTK_BOX(footer), status_, FALSE, FALSE, 0);
    // Exit Loadbar at the left, apart from the buttons of the window at the right, as on
    // Windows. The keyboard order is the order of Windows: Exit Loadbar, Apply, Cancel, Retry
    // monitoring and Close.
    GtkWidget *const buttons = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, scaled(8, scale));
    gtk_box_pack_start(GTK_BOX(footer), buttons, FALSE, FALSE, 0);
    exit_ = gtk_button_new_with_mnemonic("Exit _Loadbar");
    apply_ = gtk_button_new_with_mnemonic("_Apply");
    cancel_ = gtk_button_new_with_mnemonic("_Cancel");
    retry_ = gtk_button_new_with_mnemonic("_Retry monitoring");
    close_ = gtk_button_new_with_mnemonic("Cl_ose");
    gtk_box_pack_start(GTK_BOX(buttons), exit_, FALSE, FALSE, 0);
    for (GtkWidget *const button : {close_, retry_, cancel_, apply_}) {
        gtk_box_pack_end(GTK_BOX(buttons), button, FALSE, FALSE, 0);
    }
    for (GtkWidget *const button : {exit_, apply_, cancel_, retry_, close_}) {
        g_signal_connect(button, "clicked", G_CALLBACK(on_button), this);
    }
    gtk_widget_set_can_default(apply_, TRUE);
    gtk_widget_set_no_show_all(retry_, TRUE);
    gtk_widget_show_all(outer);
    populating_ = false;
}

void SettingsWindow::populate(const SettingsView &view) {
    const Settings &settings = view.settings;
    populating_ = true;
    populate_devices(view, true);
    set_rows(edge_, std::array{"Automatic (orientation)", "Left", "Top", "Right", "Bottom"},
             static_cast<std::size_t>(std::to_underlying(settings.edge)));
    gtk_entry_set_text(GTK_ENTRY(thickness_), std::format("{}", settings.thickness).c_str());
    gtk_entry_set_text(GTK_ENTRY(interval_), std::to_string(settings.interval_ms).c_str());
    set_rows(alignment_, std::array{"Start (left/top)", "Center", "End (right/bottom)"},
             static_cast<std::size_t>(std::to_underlying(settings.alignment)));
    set_checked(checks_[squares], settings.cpu_squares);
    set_checked(checks_[temperatures], settings.show_temperatures);
    set_checked(checks_[readout], settings.always_show_readout);
    set_checked(checks_[hover], settings.show_hover_info);
    set_checked(checks_[tooltips], settings.show_tooltips);
    set_checked(checks_[task_manager], settings.open_task_manager_on_click);
    populating_ = false;
    refresh_actions(view);
}
void SettingsWindow::populate_devices(const SettingsView &view, bool committed) {
    const bool was_populating = std::exchange(populating_, true);
    const Settings &settings = view.settings;
    std::array<std::wstring, 2> selected{settings.gpu_id, settings.network_id};
    std::array visible{settings.gpu_visible, settings.network_visible};
    const std::array<GtkWidget *, 2> combos{gpu_, network_};
    if (!committed) {
        // A new catalog keeps the choice of the draft.
        for (std::size_t slot = 0; slot < combos.size(); ++slot) {
            const int index = selection(combos[slot]);
            if (index >= 0 && static_cast<std::size_t>(index) < choice_ids_[slot].size()) {
                selected[slot] = choice_ids_[slot][static_cast<std::size_t>(index)];
                visible[slot] = static_cast<std::size_t>(index) != kHideRow;
            }
        }
    }
    const Catalog &catalog = catalog_of(view.catalog);
    for (std::size_t slot = 0; slot < combos.size(); ++slot) {
        const auto choices = device_choices(slot == 0 ? catalog.gpus : catalog.networks,
                                            selected[slot], visible[slot]);
        std::vector<std::string> texts;
        auto &identities = choice_ids_[slot];
        identities.clear();
        for (const auto &choice : choices.rows) {
            texts.push_back(utf8(choice.label));
            identities.push_back(choice.id);
        }
        std::vector<const char *> rows;
        for (const auto &text : texts) {
            rows.push_back(text.c_str());
        }
        set_rows(combos[slot], rows, choices.selected);
    }
    catalog_ = view.catalog;
    populate_drives(view, committed);
    populating_ = was_populating;
    refresh_actions(view);
}
void SettingsWindow::populate_drives(const SettingsView &view, bool committed) {
    const bool was_populating = std::exchange(populating_, true);
    if (committed) {
        draft_hidden_ = view.settings.hidden_disks;
    }
    const Catalog &catalog = catalog_of(view.catalog);
    const auto rows = drive_rows(catalog.disks, draft_hidden_, view.snapshot.disk_discovery.status);
    // The list is built at the first call, and again when the disks of the catalog change.
    const bool rebuild =
        (drives_empty_ == nullptr && drive_checks_.empty()) ||
        !std::ranges::equal(rows.rows, drive_choices_, [](const auto &row, const auto &choice) {
            return row.id == choice.first && row.label == choice.second;
        });
    GtkWidget *const focus = gtk_window_get_focus(GTK_WINDOW(window_));
    const bool had_focus = focus != nullptr && gtk_widget_is_ancestor(focus, drives_);
    if (rebuild) {
        // The focus stays on the row of the same disk, as on Windows, or on the row at the same
        // place.
        std::wstring focus_id;
        std::size_t focus_row{};
        for (std::size_t index = 0; index < drive_checks_.size(); ++index) {
            if (drive_checks_[index] == focus) {
                focus_id = drive_choices_[index].first;
                focus_row = index;
            }
        }
        for (GtkWidget *const check : drive_checks_) {
            gtk_widget_destroy(check);
        }
        if (drives_empty_ != nullptr) {
            gtk_widget_destroy(drives_empty_);
            drives_empty_ = nullptr;
        }
        drive_checks_.clear();
        drive_choices_.clear();
        for (const auto &row : rows.rows) {
            const auto label = utf8(row.label);
            GtkWidget *const check = gtk_check_button_new_with_label(label.c_str());
            // A long name ends in an ellipsis, and the tooltip has the full name (as the label tips
            // of the drive list on Windows), so the list does not make the window wider.
            gtk_label_set_ellipsize(GTK_LABEL(gtk_bin_get_child(GTK_BIN(check))),
                                    PANGO_ELLIPSIZE_END);
            gtk_widget_set_tooltip_text(check, label.c_str());
            g_signal_connect(check, "toggled", G_CALLBACK(on_drive), this);
            gtk_box_pack_start(GTK_BOX(drives_), check, FALSE, FALSE, 0);
            gtk_widget_show(check);
            if (row.id == focus_id) {
                focus_row = drive_checks_.size();
            }
            drive_checks_.push_back(check);
            drive_choices_.emplace_back(row.id, row.label);
        }
        if (drive_checks_.empty()) {
            drives_empty_ = gtk_label_new(nullptr);
            gtk_label_set_xalign(GTK_LABEL(drives_empty_), 0);
            gtk_box_pack_start(GTK_BOX(drives_), drives_empty_, FALSE, FALSE, 0);
            gtk_widget_show(drives_empty_);
        } else {
            int height{};
            gtk_widget_get_preferred_height(drive_checks_.front(), nullptr, &height);
            gtk_scrolled_window_set_max_content_height(GTK_SCROLLED_WINDOW(drives_scroll_),
                                                       std::max(1, height) * 4);
            if (had_focus) {
                gtk_widget_grab_focus(drive_checks_[std::min(focus_row, drive_checks_.size() - 1)]);
            }
        }
        // The key of the list goes to its first row, or to the Edge field when the list is
        // empty (Windows moves the focus there).
        gtk_label_set_mnemonic_widget(GTK_LABEL(drives_label_),
                                      drive_checks_.empty() ? edge_ : drive_checks_.front());
    }
    if (drives_empty_ != nullptr) {
        gtk_label_set_text(GTK_LABEL(drives_empty_), utf8(rows.empty).c_str());
    }
    for (std::size_t index = 0; index < drive_checks_.size(); ++index) {
        set_checked(drive_checks_[index], rows.rows[index].shown);
    }
    set_enabled(drives_scroll_, !drive_checks_.empty(), edge_);
    populating_ = was_populating;
}
void SettingsWindow::drive_toggled(GtkToggleButton *button) {
    const auto found = std::ranges::find(drive_checks_, GTK_WIDGET(button));
    if (populating_ || found == drive_checks_.end()) {
        return;
    }
    const auto &id = drive_choices_[static_cast<std::size_t>(found - drive_checks_.begin())].first;
    const auto view = actions_.view();
    if (!set_drive_shown(draft_hidden_, id, checked(GTK_WIDGET(button)))) {
        // The disk stays shown.
        populate_drives(view, false);
        message(kDriveTitle, kDriveLimit);
        return;
    }
    refresh_actions(view);
}

void SettingsWindow::refresh_actions(const SettingsView &view) {
    if (window_ == nullptr || populating_) {
        return;
    }
    // The Hide row keeps the identity of the last device that the field showed.
    const std::array<GtkWidget *, 2> combos{gpu_, network_};
    for (std::size_t slot = 0; slot < combos.size(); ++slot) {
        auto &identities = choice_ids_[slot];
        const int index = selection(combos[slot]);
        if (index >= 0 && static_cast<std::size_t>(index) != kHideRow &&
            static_cast<std::size_t>(index) < identities.size() && identities.size() > 1) {
            identities[kHideRow] = identities[static_cast<std::size_t>(index)];
        }
    }
    const auto current = draft(view);
    set_enabled(checks_[hover], !current.always_show_readout, checks_[readout]);
    dirty_ = settings_dirty(current, view.settings);
    set_enabled(apply_, dirty_, network_);
    set_enabled(cancel_, dirty_, network_);
    // Apply is the default button only while the draft has a change.
    gtk_window_set_default(GTK_WINDOW(window_), dirty_ ? apply_ : nullptr);
    refresh_retry(view.recovery);
}
void SettingsWindow::refresh_retry(const Recovery &recovery) {
    const bool visible = recovery.needed();
    const bool enabled = recovery.can_retry();
    if (!visible || !enabled) {
        move_focus(retry_, network_);
    }
    gtk_widget_set_sensitive(retry_, enabled ? TRUE : FALSE);
    gtk_widget_set_visible(retry_, visible ? TRUE : FALSE);
}
void SettingsWindow::refresh_status(const SettingsView &view) {
    auto notice = status_notice(view.recovery, view.save_failed, view.settings, view.catalog.get());
    if (notice != notice_) {
        notice_ = std::move(notice);
        gtk_label_set_text(GTK_LABEL(status_), utf8(notice_).c_str());
        gtk_widget_set_visible(status_, notice_.empty() ? FALSE : TRUE);
    }
    refresh_retry(view.recovery);
}
void SettingsWindow::refresh_readings(const SettingsView &view) {
    // As on Windows, the list follows the snapshots only while the window shows.
    if (!readings_shown()) {
        return;
    }
    auto rows = readings(view.snapshot, view.settings, view.catalog.get(), Clock::now());
    if (rows.keys != reading_keys_) {
        gtk_list_store_clear(readings_store_);
        for (std::size_t index = 0; index < rows.keys.size(); ++index) {
            gtk_list_store_insert_with_values(readings_store_, nullptr, -1, 0,
                                              utf8(rows.keys[index]).c_str(), 1,
                                              utf8(rows.values[index]).c_str(), -1);
        }
    } else {
        // The same rows: only the changed values change, so the selection and the scroll stay.
        GtkTreeIter iterator{};
        gboolean valid = gtk_tree_model_get_iter_first(GTK_TREE_MODEL(readings_store_), &iterator);
        for (std::size_t index = 0; index < rows.values.size() && valid != FALSE; ++index) {
            if (rows.values[index] != reading_values_[index]) {
                gtk_list_store_set(readings_store_, &iterator, 1, utf8(rows.values[index]).c_str(),
                                   -1);
            }
            valid = gtk_tree_model_iter_next(GTK_TREE_MODEL(readings_store_), &iterator);
        }
    }
    reading_keys_ = std::move(rows.keys);
    reading_values_ = std::move(rows.values);
}

SettingsDraft SettingsWindow::draft(const SettingsView &view) const {
    SettingsDraft result;
    // The Monitor field is disabled: the draft keeps the monitor of the settings.
    result.monitor = view.settings.monitor;
    const std::array<GtkWidget *, 2> combos{gpu_, network_};
    for (std::size_t slot = 0; slot < combos.size(); ++slot) {
        const int index = selection(combos[slot]);
        if (index < 0 || static_cast<std::size_t>(index) >= choice_ids_[slot].size()) {
            result.selections_valid = false;
            continue;
        }
        result.device_ids[slot] = choice_ids_[slot][static_cast<std::size_t>(index)];
        const bool visible = static_cast<std::size_t>(index) != kHideRow;
        (slot == 0 ? result.gpu_visible : result.network_visible) = visible;
    }
    result.hidden_disks = draft_hidden_;
    result.cpu_squares = checked(checks_[squares]);
    result.show_temperatures = checked(checks_[temperatures]);
    result.always_show_readout = checked(checks_[readout]);
    result.show_hover_info = checked(checks_[hover]);
    result.show_tooltips = checked(checks_[tooltips]);
    result.open_task_manager_on_click = checked(checks_[task_manager]);
    result.edge = selection(edge_);
    result.alignment = selection(alignment_);
    result.thickness = entry_text(thickness_);
    result.interval = entry_text(interval_);
    return result;
}
void SettingsWindow::apply() {
    if (!dirty_) {
        return;
    }
    const auto view = actions_.view();
    auto desired = settings_from_draft(draft(view));
    if (!desired) {
        message(kInvalidTitle, invalid_settings_text());
        return;
    }
    // A good Apply gives the fields the applied settings. After a failed placement the draft
    // stays.
    if (actions_.apply(std::move(*desired))) {
        populate(actions_.view());
    }
}
void SettingsWindow::cancel() {
    const auto view = actions_.view();
    populate(view);
    refresh_status(view);
}
void SettingsWindow::close() {
    cancel();
    gtk_widget_hide(window_);
    actions_.readings_changed();
}
void SettingsWindow::move_focus(GtkWidget *control, GtkWidget *next) {
    GtkWidget *const focus = gtk_window_get_focus(GTK_WINDOW(window_));
    if (focus != nullptr && (focus == control || gtk_widget_is_ancestor(focus, control))) {
        gtk_widget_grab_focus(next);
    }
}
void SettingsWindow::set_enabled(GtkWidget *control, bool enabled, GtkWidget *next) {
    if (!enabled) {
        move_focus(control, next);
    }
    gtk_widget_set_sensitive(control, enabled ? TRUE : FALSE);
}
void SettingsWindow::forget() noexcept {
    // GTK destroyed the window (for example after a DestroyNotify of the X server). The next
    // show() makes a new one.
    window_ = nullptr;
    monitor_ = gpu_ = network_ = edge_ = thickness_ = interval_ = alignment_ = nullptr;
    drives_label_ = drives_ = drives_scroll_ = drives_empty_ = nullptr;
    checks_ = {};
    readings_view_ = nullptr;
    readings_store_ = nullptr;
    status_ = exit_ = apply_ = cancel_ = retry_ = close_ = nullptr;
    choice_ids_ = {};
    catalog_.reset();
    draft_hidden_.clear();
    drive_choices_.clear();
    drive_checks_.clear();
    reading_keys_.clear();
    reading_values_.clear();
    notice_.clear();
    populating_ = dirty_ = iconified_ = false;
}

void SettingsWindow::on_changed(GtkWidget *, gpointer data) noexcept {
    auto &self = *static_cast<SettingsWindow *>(data);
    if (self.closing_ || self.populating_) {
        return;
    }
    self.actions_.guard([&] { self.refresh_actions(self.actions_.view()); });
}
void SettingsWindow::on_drive(GtkToggleButton *button, gpointer data) noexcept {
    auto &self = *static_cast<SettingsWindow *>(data);
    if (self.closing_ || self.populating_) {
        return;
    }
    self.actions_.guard([&] { self.drive_toggled(button); });
}
void SettingsWindow::on_button(GtkButton *button, gpointer data) noexcept {
    auto &self = *static_cast<SettingsWindow *>(data);
    if (self.closing_) {
        return;
    }
    self.actions_.guard([&] {
        GtkWidget *const widget = GTK_WIDGET(button);
        if (widget == self.exit_) {
            self.actions_.exit();
        } else if (widget == self.apply_) {
            self.apply();
        } else if (widget == self.cancel_) {
            self.cancel();
        } else if (widget == self.retry_) {
            self.actions_.retry();
        } else if (widget == self.close_) {
            self.close();
        }
    });
}
// The close button of the frame: Close.
gboolean SettingsWindow::on_delete(GtkWidget *, GdkEvent *, gpointer data) noexcept {
    auto &self = *static_cast<SettingsWindow *>(data);
    if (!self.closing_) {
        self.actions_.guard([&] { self.close(); });
    }
    return TRUE;
}
// Esc: Close, as IDCANCEL on Windows.
gboolean SettingsWindow::on_key(GtkWidget *, GdkEventKey *event, gpointer data) noexcept {
    auto &self = *static_cast<SettingsWindow *>(data);
    if (self.closing_ || event->keyval != GDK_KEY_Escape) {
        return FALSE;
    }
    self.actions_.guard([&] { self.close(); });
    return TRUE;
}
gboolean SettingsWindow::on_state(GtkWidget *, GdkEventWindowState *event, gpointer data) noexcept {
    auto &self = *static_cast<SettingsWindow *>(data);
    if (self.closing_) {
        return FALSE;
    }
    self.actions_.guard([&] {
        const bool iconified = (event->new_window_state & GDK_WINDOW_STATE_ICONIFIED) != 0;
        if (std::exchange(self.iconified_, iconified) == iconified) {
            return;
        }
        if (!iconified) {
            self.refresh_readings(self.actions_.view());
        }
        self.actions_.readings_changed();
    });
    return FALSE;
}
void SettingsWindow::on_destroyed(GtkWidget *, gpointer data) noexcept {
    auto &self = *static_cast<SettingsWindow *>(data);
    if (!self.closing_) {
        self.forget();
    }
}
} // namespace loadbar::linux_os
#endif
