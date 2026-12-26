#include "window/task_manager_dialog.h"

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <dirent.h>
#include <optional>
#include <queue>
#include <string>
#include <unistd.h>
#include <unordered_set>
#include <vector>

#if defined(__GLIBC__)
#include <malloc.h>
#endif

#if defined(ENABLE_WEBKIT) && ENABLE_WEBKIT
#include <webkit/webkit.h>
#endif

#include "cirruskit/cirrus_controls.h"
#include "util/apple_silicon.h"
#include "window/orion_webview_tabview_widgets/orion_webview_tab_container.h"
#include "window/orion_webview_tabview_widgets/orion_webview_tab_content.h"
#include "window/orion_webview_tabview_widgets/orion_webview_tab_view.h"

struct _CirrusTaskManagerDialog {
    AdwDialog parent_instance;

    GWeakRef main_window_weak;
    GtkWidget* chrome_card;
    GtkLabel* total_pss_value_label;
    GtkLabel* active_procs_value_label;
    GtkLabel* sleeping_tabs_value_label;
    GtkWidget* sleep_all_button;
    GtkScrolledWindow* scrolled_window;
    GtkBox* process_rows_box;
    GtkBox* tab_rows_box;

    guint refresh_timer_id;
    guint followup_timer_id;
};

G_DEFINE_TYPE(CirrusTaskManagerDialog, cirrus_task_manager_dialog, ADW_TYPE_DIALOG)

namespace {

struct ProcessEntry {
    pid_t pid = 0;
    std::string display_name;
    std::string role;
    uint64_t pss_kb = 0;
    int sort_group = 3; // 0 = Main UI, 1 = GPU/Network, 2 = WebProcess, 3 = other
};

std::string
read_proc_comm(pid_t pid)
{
    char path[64];
    std::snprintf(path, sizeof(path), "/proc/%d/comm", static_cast<int>(pid));
    FILE* fp = std::fopen(path, "r");
    if (!fp) return {};

    char buf[128] = {};
    std::string result;
    if (std::fgets(buf, sizeof(buf), fp)) {
        size_t len = std::strlen(buf);
        while (len > 0 && (buf[len - 1] == '\n' || buf[len - 1] == '\r')) {
            buf[--len] = '\0';
        }
        result.assign(buf, len);
    }
    std::fclose(fp);
    return result;
}

std::optional<uint64_t>
read_proc_pss_kb(pid_t pid)
{
    char path[64];
    std::snprintf(path, sizeof(path), "/proc/%d/smaps_rollup", static_cast<int>(pid));
    if (FILE* fp = std::fopen(path, "r")) {
        char line[256];
        std::optional<uint64_t> pss_kb;
        while (std::fgets(line, sizeof(line), fp)) {
            if (std::strncmp(line, "Pss:", 4) == 0) {
                unsigned long long val = 0;
                if (std::sscanf(line + 4, "%llu", &val) == 1) {
                    pss_kb = static_cast<uint64_t>(val);
                }
                break;
            }
        }
        std::fclose(fp);
        if (pss_kb.has_value()) {
            return pss_kb;
        }
    }

    // Fallback to resident pages from /proc/<pid>/statm if smaps_rollup is unavailable.
    std::snprintf(path, sizeof(path), "/proc/%d/statm", static_cast<int>(pid));
    FILE* fp = std::fopen(path, "r");
    if (!fp) return std::nullopt;
    unsigned long long size_pages = 0;
    unsigned long long rss_pages = 0;
    const int parsed = std::fscanf(fp, "%llu %llu", &size_pages, &rss_pages);
    std::fclose(fp);
    if (parsed < 2) return std::nullopt;

    const long page_size = sysconf(_SC_PAGESIZE);
    if (page_size <= 0) return std::nullopt;
    return (static_cast<uint64_t>(rss_pages) * static_cast<uint64_t>(page_size)) / 1024ULL;
}

std::vector<pid_t>
read_direct_children(pid_t pid)
{
    std::vector<pid_t> children;
    char task_dir_path[64];
    std::snprintf(task_dir_path, sizeof(task_dir_path), "/proc/%d/task", static_cast<int>(pid));

    DIR* dir = opendir(task_dir_path);
    if (!dir) return children;

    std::unordered_set<pid_t> seen;
    while (struct dirent* ent = readdir(dir)) {
        if (ent->d_name[0] < '0' || ent->d_name[0] > '9') continue;

        char child_path[512];
        std::snprintf(
            child_path, sizeof(child_path), "/proc/%d/task/%s/children",
            static_cast<int>(pid), ent->d_name);
        FILE* fp = std::fopen(child_path, "r");
        if (!fp) continue;

        long child_pid = 0;
        while (std::fscanf(fp, "%ld", &child_pid) == 1) {
            if (child_pid > 0 && seen.insert(static_cast<pid_t>(child_pid)).second) {
                children.push_back(static_cast<pid_t>(child_pid));
            }
        }
        std::fclose(fp);
    }
    closedir(dir);
    return children;
}

std::vector<ProcessEntry>
collect_cirrus_processes(int* out_web_process_count)
{
    std::vector<ProcessEntry> entries;
    int web_process_count = 0;

    const pid_t self_pid = getpid();
    {
        ProcessEntry main_entry;
        main_entry.pid = self_pid;
        main_entry.display_name = "Cirrus Browser (Main UI)";
        main_entry.role = "Main UI & GPU chrome";
        main_entry.pss_kb = read_proc_pss_kb(self_pid).value_or(0);
        main_entry.sort_group = 0;
        entries.push_back(std::move(main_entry));
    }

    std::unordered_set<pid_t> visited;
    visited.insert(self_pid);
    std::queue<std::pair<pid_t, int>> bfs;
    bfs.emplace(self_pid, 0);

    while (!bfs.empty()) {
        const auto [cur_pid, depth] = bfs.front();
        bfs.pop();
        if (depth >= 5) continue;

        for (pid_t child : read_direct_children(cur_pid)) {
            if (!visited.insert(child).second) continue;
            bfs.emplace(child, depth + 1);

            const std::string comm = read_proc_comm(child);
            if (comm.empty() || comm == "bwrap" || comm == "xdg-dbus-proxy") {
                // Transparent sandbox wrapper: keep descending to its WebKit child without cluttering the list.
                continue;
            }

            ProcessEntry entry;
            entry.pid = child;
            entry.pss_kb = read_proc_pss_kb(child).value_or(0);

            if (comm.find("WebKitWeb") != std::string::npos) {
                entry.display_name = "WebKit Web Process";
                entry.role = "Sandboxed web content";
                entry.sort_group = 2;
                ++web_process_count;
            } else if (comm.find("WebKitNetwork") != std::string::npos) {
                entry.display_name = "WebKit Network Process";
                entry.role = "Networking, cache & cookies";
                entry.sort_group = 1;
            } else if (comm.find("WebKitGPU") != std::string::npos) {
                entry.display_name = "WebKit GPU Process";
                entry.role = "Compositing & media decode";
                entry.sort_group = 1;
            } else {
                entry.display_name = comm;
                entry.role = "Helper process";
                entry.sort_group = 3;
            }

            entries.push_back(std::move(entry));
        }
    }

    std::sort(entries.begin(), entries.end(), [](const ProcessEntry& a, const ProcessEntry& b) {
        if (a.sort_group != b.sort_group) return a.sort_group < b.sort_group;
        if (a.pss_kb != b.pss_kb) return a.pss_kb > b.pss_kb;
        return a.pid < b.pid;
    });

    if (out_web_process_count) {
        *out_web_process_count = web_process_count;
    }
    return entries;
}

std::string
format_mib(uint64_t kb)
{
    if (kb == 0) return "0 MiB";
    const uint64_t tenths_mib = (kb * 10ULL + 512ULL) / 1024ULL;
    const uint64_t whole = tenths_mib / 10ULL;
    const uint64_t frac = tenths_mib % 10ULL;
    if (whole >= 100ULL) {
        return std::to_string(whole) + " MiB";
    }
    return std::to_string(whole) + "." + std::to_string(frac) + " MiB";
}

std::string
truncate_utf8(const std::string& s, size_t max_chars)
{
    if (s.empty()) return s;
    if (g_utf8_validate(s.c_str(), -1, nullptr)) {
        const glong len = g_utf8_strlen(s.c_str(), -1);
        if (len <= static_cast<glong>(max_chars)) return s;
        const char* end = g_utf8_offset_to_pointer(s.c_str(), static_cast<glong>(max_chars));
        return std::string(s.c_str(), static_cast<size_t>(end - s.c_str())) + "…";
    }
    if (s.size() <= max_chars) return s;
    return s.substr(0, max_chars) + "…";
}

void
clear_box_children(GtkBox* box)
{
    if (!box) return;
    GtkWidget* child = gtk_widget_get_first_child(GTK_WIDGET(box));
    while (child) {
        GtkWidget* next = gtk_widget_get_next_sibling(child);
        gtk_box_remove(box, child);
        child = next;
    }
}

GtkWidget*
make_badge_label(const std::string& text)
{
    GtkWidget* lbl = gtk_label_new(text.c_str());
    gtk_widget_add_css_class(lbl, "cirrus-mono-badge");
    gtk_widget_set_valign(lbl, GTK_ALIGN_CENTER);
    return lbl;
}

GtkWidget*
make_metric_tile(const char* caption, GtkLabel** out_value_label)
{
    GtkWidget* box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 2);
    gtk_widget_set_hexpand(box, TRUE);
    gtk_widget_set_valign(box, GTK_ALIGN_CENTER);

    GtkWidget* cap = gtk_label_new(caption);
    gtk_label_set_xalign(GTK_LABEL(cap), 0.0f);
    gtk_widget_add_css_class(cap, "cirrus-row-subtitle");
    gtk_box_append(GTK_BOX(box), cap);

    GtkWidget* val = gtk_label_new("—");
    gtk_label_set_xalign(GTK_LABEL(val), 0.0f);
    gtk_widget_add_css_class(val, "cirrus-row-title");
    gtk_box_append(GTK_BOX(box), val);

    if (out_value_label) {
        *out_value_label = GTK_LABEL(val);
    }
    return box;
}

struct TabActionData {
    GWeakRef dialog_weak;
    GWeakRef content_weak;
    bool wake = false;
};

void
tab_action_data_free(gpointer data, GClosure* /*closure*/)
{
    auto* d = static_cast<TabActionData*>(data);
    g_weak_ref_clear(&d->dialog_weak);
    g_weak_ref_clear(&d->content_weak);
    delete d;
}

void refresh_task_manager(CirrusTaskManagerDialog* self);

void
schedule_followup_refresh(CirrusTaskManagerDialog* self)
{
    if (self->followup_timer_id != 0) {
        g_source_remove(self->followup_timer_id);
        self->followup_timer_id = 0;
    }
    self->followup_timer_id = g_timeout_add(
        350,
        +[](gpointer user_data) -> gboolean {
            auto* dlg = CIRRUS_TASK_MANAGER_DIALOG(user_data);
            dlg->followup_timer_id = 0;
            refresh_task_manager(dlg);
            return G_SOURCE_REMOVE;
        },
        self);
}

void
on_tab_action_button_clicked(CirrusButton* /*button*/, gpointer user_data)
{
    auto* data = static_cast<TabActionData*>(user_data);
    auto* dlg = static_cast<CirrusTaskManagerDialog*>(g_weak_ref_get(&data->dialog_weak));
    auto* content = static_cast<OrionWebviewTabContent*>(g_weak_ref_get(&data->content_weak));

    if (content) {
        if (data->wake) {
            orion_webview_tab_content_wake(content);
        } else {
            orion_webview_tab_content_suspend_webview(content);
        }
        g_object_unref(content);
    }
    if (dlg) {
        refresh_task_manager(dlg);
        schedule_followup_refresh(dlg);
        g_object_unref(dlg);
    }
}

void
on_sleep_all_clicked(CirrusButton* /*button*/, gpointer user_data)
{
    auto* self = CIRRUS_TASK_MANAGER_DIALOG(user_data);
    auto* win = static_cast<MainWindow*>(g_weak_ref_get(&self->main_window_weak));
    if (win) {
        if (OrionWebviewTabView* tab_view = main_window_get_webview_tab_view(win)) {
            orion_webview_tab_view_sleep_inactive_tabs(tab_view);
        }
        g_object_unref(win);
    }
#if defined(__GLIBC__)
    malloc_trim(0);
#endif
    refresh_task_manager(self);
    schedule_followup_refresh(self);
}

void
refresh_task_manager(CirrusTaskManagerDialog* self)
{
    if (!self || !self->process_rows_box || !self->tab_rows_box) return;

    double saved_scroll = 0.0;
    GtkAdjustment* vadj = self->scrolled_window
        ? gtk_scrolled_window_get_vadjustment(self->scrolled_window)
        : nullptr;
    if (vadj) {
        saved_scroll = gtk_adjustment_get_value(vadj);
    }

    int web_process_count = 0;
    const std::vector<ProcessEntry> processes = collect_cirrus_processes(&web_process_count);

    uint64_t total_pss_kb = 0;
    for (const auto& proc : processes) {
        total_pss_kb += proc.pss_kb;
    }

    clear_box_children(self->process_rows_box);
    for (const auto& proc : processes) {
        const std::string sub =
            "PID " + std::to_string(static_cast<int>(proc.pid)) + " · " + proc.role;
        GtkWidget* badge = make_badge_label(format_mib(proc.pss_kb) + " PSS");
        GtkWidget* row = cirrus_setting_row_new(proc.display_name.c_str(), sub.c_str(), badge);
        cirrus_section_card_append_row(self->process_rows_box, row);
    }

    clear_box_children(self->tab_rows_box);
    int sleeping_tabs = 0;
    int sleepable_tabs = 0;
    int total_tabs = 0;

    auto* win = static_cast<MainWindow*>(g_weak_ref_get(&self->main_window_weak));
    if (win) {
        OrionWebviewTabView* tab_view = main_window_get_webview_tab_view(win);
        AdwTabView* adw_tv = tab_view ? orion_webview_tab_view_get_actual_view(tab_view) : nullptr;
        if (adw_tv) {
            AdwTabPage* selected_page = adw_tab_view_get_selected_page(adw_tv);
            const int n_pages = adw_tab_view_get_n_pages(adw_tv);
            total_tabs = n_pages;

            for (int i = 0; i < n_pages; ++i) {
                AdwTabPage* page = adw_tab_view_get_nth_page(adw_tv, i);
                if (!page) continue;

                const bool is_selected = (page == selected_page);
                const bool is_pinned = adw_tab_page_get_pinned(page) != FALSE;

                GtkWidget* child = adw_tab_page_get_child(page);
                OrionWebviewTabContainer* container =
                    (child && ORION_IS_WEBVIEW_TAB_CONTAINER(child)) ? ORION_WEBVIEW_TAB_CONTAINER(child) : nullptr;
                OrionWebviewTabContent* content =
                    container ? orion_webview_tab_container_get_content(container) : nullptr;

                std::string title;
                if (content) {
                    title = orion_webview_tab_content_get_title(content);
                }
                if (title.empty()) {
                    if (const char* page_title = adw_tab_page_get_title(page); page_title && *page_title) {
                        title = page_title;
                    }
                }

                std::string uri_text;
                if (content) {
                    const orion::Uri uri = orion_webview_tab_content_get_uri(content);
                    uri_text = !uri.authority().empty() ? uri.authority() : uri.uri();
                }
                if (title.empty()) {
                    title = !uri_text.empty() ? uri_text : "Untitled Tab";
                }
                title = truncate_utf8(title, 52);

                std::string subtitle = truncate_utf8(uri_text, 48);
                if (is_pinned) {
                    subtitle = subtitle.empty() ? "Pinned" : (subtitle + " · Pinned");
                }

                const bool is_suspended = content ? (orion_webview_tab_content_get_is_suspended(content) != FALSE) : true;
                const bool is_custom = content ? (orion_webview_tab_content_is_on_custom_widget(content) != FALSE) : false;
                const bool is_audio = content
                    ? (orion_webview_tab_content_get_is_playing_audio(content) != FALSE &&
                       !orion_webview_tab_content_get_is_muted(content))
                    : false;
                const bool is_capturing = content
                    ? (orion_webview_tab_content_get_is_capturing_media(content) != FALSE)
                    : false;

                if (is_suspended && !is_custom) {
                    ++sleeping_tabs;
                }

                std::string state_badge;
                bool show_sleep_btn = false;
                bool show_wake_btn = false;

                if (is_selected) {
                    state_badge = is_custom ? "Active · Native" : "Active";
                } else if (is_custom) {
                    state_badge = "Native UI";
                } else if (is_suspended) {
                    state_badge = "Sleeping";
                    show_wake_btn = (content != nullptr);
                } else if (is_capturing) {
                    state_badge = "Capturing";
                } else if (is_audio) {
                    state_badge = "Audio";
                } else {
                    state_badge = "Awake";
#if defined(ENABLE_WEBKIT) && ENABLE_WEBKIT
                    if (content) {
                        if (WebKitWebView* wv = orion_webview_tab_content_get_webview(content)) {
                            state_badge = "Awake · #" +
                                std::to_string(static_cast<unsigned long long>(webkit_web_view_get_page_id(wv)));
                        }
                    }
#endif
                    show_sleep_btn = (content != nullptr);
                    if (!is_pinned) {
                        ++sleepable_tabs;
                    }
                }

                GtkWidget* trailing = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
                gtk_widget_set_valign(trailing, GTK_ALIGN_CENTER);
                gtk_box_append(GTK_BOX(trailing), make_badge_label(state_badge));

                if (show_sleep_btn || show_wake_btn) {
                    GtkWidget* btn = cirrus_button_new(
                        show_wake_btn ? "Wake" : "Sleep", CK_BUTTON_SECONDARY);
                    auto* action_data = new TabActionData{};
                    g_weak_ref_init(&action_data->dialog_weak, self);
                    g_weak_ref_init(&action_data->content_weak, content);
                    action_data->wake = show_wake_btn;
                    g_signal_connect_data(
                        btn,
                        "clicked",
                        G_CALLBACK(on_tab_action_button_clicked),
                        action_data,
                        tab_action_data_free,
                        G_CONNECT_DEFAULT);
                    gtk_box_append(GTK_BOX(trailing), btn);
                }

                GtkWidget* row = cirrus_setting_row_new(
                    title.c_str(),
                    subtitle.empty() ? nullptr : subtitle.c_str(),
                    trailing);
                cirrus_section_card_append_row(self->tab_rows_box, row);
            }
        }
        g_object_unref(win);
    }

    if (total_tabs == 0) {
        GtkWidget* empty_row = cirrus_setting_row_new("No open tabs", nullptr, nullptr);
        cirrus_section_card_append_row(self->tab_rows_box, empty_row);
    }

    const std::string total_pss_str = format_mib(total_pss_kb);
    gtk_label_set_text(self->total_pss_value_label, total_pss_str.c_str());

    const std::string procs_str =
        std::to_string(web_process_count) + (web_process_count == 1 ? " process" : " processes");
    gtk_label_set_text(self->active_procs_value_label, procs_str.c_str());

    const std::string sleep_str =
        std::to_string(sleeping_tabs) + " / " + std::to_string(total_tabs);
    gtk_label_set_text(self->sleeping_tabs_value_label, sleep_str.c_str());

    if (self->sleep_all_button) {
        gtk_widget_set_sensitive(self->sleep_all_button, sleepable_tabs > 0 ? TRUE : FALSE);
    }

    if (vadj && saved_scroll > 0.0) {
        const double max_scroll = std::max(
            0.0, gtk_adjustment_get_upper(vadj) - gtk_adjustment_get_page_size(vadj));
        gtk_adjustment_set_value(vadj, std::min(saved_scroll, max_scroll));
    }
}

gboolean
on_refresh_timer_tick(gpointer user_data)
{
    auto* self = CIRRUS_TASK_MANAGER_DIALOG(user_data);
    refresh_task_manager(self);
    return G_SOURCE_CONTINUE;
}

void
stop_timers(CirrusTaskManagerDialog* self)
{
    if (self->refresh_timer_id != 0) {
        g_source_remove(self->refresh_timer_id);
        self->refresh_timer_id = 0;
    }
    if (self->followup_timer_id != 0) {
        g_source_remove(self->followup_timer_id);
        self->followup_timer_id = 0;
    }
}

void
on_dialog_closed(AdwDialog* dialog, gpointer /*user_data*/)
{
    stop_timers(CIRRUS_TASK_MANAGER_DIALOG(dialog));
}

} // namespace

static void
cirrus_task_manager_dialog_dispose(GObject* object)
{
    auto* self = CIRRUS_TASK_MANAGER_DIALOG(object);
    stop_timers(self);
    g_weak_ref_clear(&self->main_window_weak);
    G_OBJECT_CLASS(cirrus_task_manager_dialog_parent_class)->dispose(object);
}

static void
cirrus_task_manager_dialog_class_init(CirrusTaskManagerDialogClass* klass)
{
    GObjectClass* object_class = G_OBJECT_CLASS(klass);
    object_class->dispose = cirrus_task_manager_dialog_dispose;
}

static void
cirrus_task_manager_dialog_init(CirrusTaskManagerDialog* self)
{
    g_weak_ref_init(&self->main_window_weak, nullptr);
    self->refresh_timer_id = 0;
    self->followup_timer_id = 0;

    gtk_widget_add_css_class(GTK_WIDGET(self), "cirrus-sheet-host");
    adw_dialog_set_follows_content_size(ADW_DIALOG(self), TRUE);
    adw_dialog_set_can_close(ADW_DIALOG(self), TRUE);

    GtkWidget* body = gtk_box_new(GTK_ORIENTATION_VERTICAL, 12);
    gtk_widget_set_margin_start(body, 16);
    gtk_widget_set_margin_end(body, 16);
    gtk_widget_set_margin_top(body, 12);
    gtk_widget_set_margin_bottom(body, 16);

    std::string subtitle_text = "Live memory & process monitor";
    if (const std::string badge = cirrus::apple_silicon::format_compact_badge(cirrus::apple_silicon::detect_profile());
        !badge.empty()) {
        subtitle_text += " · " + badge;
    }
    GtkWidget* subtitle = gtk_label_new(subtitle_text.c_str());
    gtk_label_set_xalign(GTK_LABEL(subtitle), 0.0f);
    gtk_widget_add_css_class(subtitle, "cirrus-sheet-subtitle");
    gtk_box_append(GTK_BOX(body), subtitle);

    // Top GPU Glass Summary Card
    GtkWidget* summary_card = cirrus_glass_card_new(CK_CARD_SECTION, 14.0f);
    cirrus_glass_card_set_padding(CIRRUS_GLASS_CARD(summary_card), 12, 14, 12, 14);
    gtk_widget_set_hexpand(summary_card, TRUE);

    GtkWidget* summary_row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 16);
    gtk_widget_set_hexpand(summary_row, TRUE);
    gtk_box_append(GTK_BOX(summary_row), make_metric_tile("Total PSS", &self->total_pss_value_label));
    gtk_box_append(GTK_BOX(summary_row), make_metric_tile("Web Processes", &self->active_procs_value_label));
    gtk_box_append(GTK_BOX(summary_row), make_metric_tile("Sleeping Tabs", &self->sleeping_tabs_value_label));

    self->sleep_all_button = cirrus_button_new("Sleep Inactive Tabs", CK_BUTTON_GLASS);
    gtk_widget_set_valign(self->sleep_all_button, GTK_ALIGN_CENTER);
    g_signal_connect(self->sleep_all_button, "clicked", G_CALLBACK(on_sleep_all_clicked), self);
    gtk_box_append(GTK_BOX(summary_row), self->sleep_all_button);

    cirrus_glass_card_set_child(CIRRUS_GLASS_CARD(summary_card), summary_row);
    gtk_box_append(GTK_BOX(body), summary_card);

    // Scrollable Live Process & Tab List
    GtkWidget* scrolled = gtk_scrolled_window_new();
    gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(scrolled), GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
    gtk_scrolled_window_set_propagate_natural_height(GTK_SCROLLED_WINDOW(scrolled), TRUE);
    gtk_scrolled_window_set_min_content_height(GTK_SCROLLED_WINDOW(scrolled), 240);
    gtk_scrolled_window_set_max_content_height(GTK_SCROLLED_WINDOW(scrolled), 440);
    gtk_widget_set_hexpand(scrolled, TRUE);
    self->scrolled_window = GTK_SCROLLED_WINDOW(scrolled);

    GtkWidget* list_box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 14);
    gtk_widget_set_hexpand(list_box, TRUE);

    GtkWidget* proc_section = cirrus_section_card_new("Browser & Engine Processes", &self->process_rows_box);
    gtk_box_append(GTK_BOX(list_box), proc_section);

    GtkWidget* tab_section = cirrus_section_card_new("Open Tabs", &self->tab_rows_box);
    gtk_box_append(GTK_BOX(list_box), tab_section);

    gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(scrolled), list_box);
    gtk_box_append(GTK_BOX(body), scrolled);

    self->chrome_card = cirrus_sheet_chrome_new("Task Manager", body, 580, ADW_DIALOG(self));
    adw_dialog_set_child(ADW_DIALOG(self), self->chrome_card);

    g_signal_connect(self, "closed", G_CALLBACK(on_dialog_closed), nullptr);
}

AdwDialog*
cirrus_task_manager_dialog_new(MainWindow* main_window)
{
    auto* self = CIRRUS_TASK_MANAGER_DIALOG(g_object_new(CIRRUS_TYPE_TASK_MANAGER_DIALOG, nullptr));
    g_weak_ref_set(&self->main_window_weak, main_window);

    refresh_task_manager(self);
    self->refresh_timer_id = g_timeout_add_seconds(2, on_refresh_timer_tick, self);

    if (self->chrome_card) {
        cirrus_glass_card_animate_entrance(CIRRUS_GLASS_CARD(self->chrome_card));
    }
    return ADW_DIALOG(self);
}
