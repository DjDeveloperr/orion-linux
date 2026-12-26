#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <format>
#include <fstream>
#include <map>
#include <memory>
#include <set>
#include <sqlite3.h>
#include <sstream>
#include <string>
#include <unistd.h>
#include <unordered_map>
#include <vector>

#include <gtk/gtk.h>
#include <rfl/json.hpp>

#include <common/src/defer.h>
#include <common/src/log.h>
#include <common/src/uri.h>

#include "app.h"
#include "import_from_browser_dialog.h"
#include "util/ref_util.h"
#include "window/main_window/main_window.h"

namespace {

enum class BrowserKind {
    chrome,
    chromium,
    brave,
    firefox,
};

struct DetectedProfile {
    BrowserKind kind = BrowserKind::chrome;
    std::string browser_name;
    std::string profile_name;
    std::string display_label;
    std::filesystem::path dir;
    bool has_bookmarks = false;
    bool has_history = false;
};

struct ImportedBookmark {
    std::string title;
    std::string url;
};

struct ImportedFolder {
    std::string name;
    std::vector<ImportedBookmark> bookmarks;
    std::vector<ImportedFolder> subfolders;

    size_t count_bookmarks() const {
        size_t n = bookmarks.size();
        for (const auto& sub : subfolders) n += sub.count_bookmarks();
        return n;
    }
};

struct ImportedHistoryEntry {
    std::string title;
    std::string url;
    int64_t visited_at = 0;
};

struct ImportDialogCppData {
    std::vector<DetectedProfile> profiles;
    bool importing = false;
};

bool
is_regular_file_noexcept(const std::filesystem::path& p)
{
    std::error_code ec;
    return std::filesystem::is_regular_file(p, ec) && !ec;
}

bool
is_directory_noexcept(const std::filesystem::path& p)
{
    std::error_code ec;
    return std::filesystem::is_directory(p, ec) && !ec;
}

std::vector<DetectedProfile>
detect_installed_profiles()
{
    std::vector<DetectedProfile> result;
    const char* home_cstr = g_get_home_dir();
    if (!home_cstr || !*home_cstr) return result;
    std::filesystem::path home(home_cstr);

    struct ChromiumSpec {
        BrowserKind kind;
        const char* name;
        std::filesystem::path base;
    };
    const std::vector<ChromiumSpec> chromium_specs = {
        {BrowserKind::chrome, "Google Chrome", home / ".config/google-chrome"},
        {BrowserKind::chromium, "Chromium", home / ".config/chromium"},
        {BrowserKind::brave, "Brave", home / ".config/BraveSoftware/Brave-Browser"},
    };

    for (const auto& spec : chromium_specs) {
        if (!is_directory_noexcept(spec.base)) continue;

        std::vector<std::filesystem::path> candidate_dirs;
        std::filesystem::path def = spec.base / "Default";
        if (is_directory_noexcept(def)) {
            candidate_dirs.push_back(def);
        }

        std::error_code ec;
        std::vector<std::filesystem::path> extra_profiles;
        for (const auto& entry : std::filesystem::directory_iterator(spec.base, ec)) {
            if (ec) break;
            if (!entry.is_directory(ec) || ec) continue;
            std::string fname = entry.path().filename().string();
            if (fname.starts_with("Profile ")) {
                extra_profiles.push_back(entry.path());
            }
        }
        std::sort(extra_profiles.begin(), extra_profiles.end());
        candidate_dirs.insert(candidate_dirs.end(), extra_profiles.begin(), extra_profiles.end());

        for (const auto& dir : candidate_dirs) {
            bool has_bm = is_regular_file_noexcept(dir / "Bookmarks");
            bool has_hist = is_regular_file_noexcept(dir / "History");
            if (!has_bm && !has_hist) continue;

            DetectedProfile p;
            p.kind = spec.kind;
            p.browser_name = spec.name;
            p.profile_name = dir.filename().string();
            p.display_label = std::format("{} — {}", p.browser_name, p.profile_name);
            p.dir = dir;
            p.has_bookmarks = has_bm;
            p.has_history = has_hist;
            result.push_back(std::move(p));
        }
    }

    // Mozilla Firefox
    std::filesystem::path ff_base = home / ".mozilla/firefox";
    if (is_directory_noexcept(ff_base)) {
        std::vector<std::filesystem::path> ff_default_dirs;
        std::vector<std::filesystem::path> ff_other_dirs;
        std::error_code ec;
        for (const auto& entry : std::filesystem::directory_iterator(ff_base, ec)) {
            if (ec) break;
            if (!entry.is_directory(ec) || ec) continue;
            if (!is_regular_file_noexcept(entry.path() / "places.sqlite")) continue;
            std::string fname = entry.path().filename().string();
            if (fname.find(".default") != std::string::npos) {
                ff_default_dirs.push_back(entry.path());
            } else {
                ff_other_dirs.push_back(entry.path());
            }
        }
        std::sort(ff_default_dirs.begin(), ff_default_dirs.end());
        std::sort(ff_other_dirs.begin(), ff_other_dirs.end());
        ff_default_dirs.insert(ff_default_dirs.end(), ff_other_dirs.begin(), ff_other_dirs.end());

        for (const auto& dir : ff_default_dirs) {
            DetectedProfile p;
            p.kind = BrowserKind::firefox;
            p.browser_name = "Mozilla Firefox";
            p.profile_name = dir.filename().string();
            p.display_label = std::format("{} — {}", p.browser_name, p.profile_name);
            p.dir = dir;
            p.has_bookmarks = true;
            p.has_history = true;
            result.push_back(std::move(p));
        }
    }

    return result;
}

const rfl::Generic*
json_get(const rfl::Object<rfl::Generic>& obj, std::string_view key)
{
    for (const auto& [k, v] : obj) {
        if (k == key) return &v;
    }
    return nullptr;
}

std::string
json_get_string(const rfl::Object<rfl::Generic>& obj, std::string_view key)
{
    const rfl::Generic* v = json_get(obj, key);
    if (!v) return "";
    if (const auto* s = std::get_if<std::string>(&v->variant())) {
        return *s;
    }
    return "";
}

void
parse_chrome_bookmark_node(const rfl::Object<rfl::Generic>& node, ImportedFolder& out_folder)
{
    std::string type = json_get_string(node, "type");
    if (type == "url") {
        std::string url = json_get_string(node, "url");
        std::string name = json_get_string(node, "name");
        if (!url.empty() && (url.starts_with("http://") || url.starts_with("https://") || url.starts_with("ftp://"))) {
            out_folder.bookmarks.push_back(ImportedBookmark{
                .title = name.empty() ? url : name,
                .url = std::move(url),
            });
        }
        return;
    }

    if (type == "folder") {
        const rfl::Generic* children_val = json_get(node, "children");
        if (!children_val) return;
        const auto* children = std::get_if<rfl::Generic::Array>(&children_val->variant());
        if (!children) return;

        ImportedFolder sub;
        sub.name = json_get_string(node, "name");
        if (sub.name.empty()) sub.name = "Bookmarks";

        for (const auto& child : *children) {
            if (const auto* child_obj = std::get_if<rfl::Object<rfl::Generic>>(&child.variant())) {
                parse_chrome_bookmark_node(*child_obj, sub);
            }
        }
        if (sub.count_bookmarks() > 0) {
            out_folder.subfolders.push_back(std::move(sub));
        }
    }
}

ImportedFolder
read_chrome_bookmarks(const std::filesystem::path& bookmarks_file, const std::string& browser_name)
{
    ImportedFolder root;
    root.name = std::format("Imported from {}", browser_name);

    std::ifstream ifs(bookmarks_file, std::ios::binary);
    if (!ifs) return root;
    std::ostringstream ss;
    ss << ifs.rdbuf();
    std::string content = ss.str();
    if (content.empty()) return root;

    auto parsed = rfl::json::read<rfl::Generic>(content);
    if (!parsed) {
        orion::log_warning("ImportFromBrowser: failed to parse Chrome bookmarks JSON: %s", bookmarks_file.c_str());
        return root;
    }
    const auto* top_obj = std::get_if<rfl::Object<rfl::Generic>>(&parsed->variant());
    if (!top_obj) return root;
    const rfl::Generic* roots_val = json_get(*top_obj, "roots");
    if (!roots_val) return root;
    const auto* roots_obj = std::get_if<rfl::Object<rfl::Generic>>(&roots_val->variant());
    if (!roots_obj) return root;

    for (const char* root_key : {"bookmark_bar", "other", "synced"}) {
        const rfl::Generic* section = json_get(*roots_obj, root_key);
        if (!section) continue;
        if (const auto* sec_obj = std::get_if<rfl::Object<rfl::Generic>>(&section->variant())) {
            parse_chrome_bookmark_node(*sec_obj, root);
        }
    }
    return root;
}

// Copies a SQLite database (plus optional -wal/-shm sidecars) into a private temp directory
// so opening it never contends with a running browser lock.
struct TempSqliteCopy {
    std::filesystem::path temp_dir;
    std::filesystem::path db_path;

    bool copy_from(const std::filesystem::path& src_db) {
        static std::atomic<uint64_t> s_seq{0};
        const char* tmp_base = g_get_tmp_dir();
        if (!tmp_base || !*tmp_base) return false;

        temp_dir = std::filesystem::path(tmp_base) /
            std::format("dew-import-{}-{}", static_cast<long long>(getpid()), static_cast<unsigned long long>(++s_seq));
        std::error_code ec;
        std::filesystem::create_directories(temp_dir, ec);
        if (ec) return false;

        db_path = temp_dir / src_db.filename();
        std::filesystem::copy_file(src_db, db_path, std::filesystem::copy_options::overwrite_existing, ec);
        if (ec) return false;

        for (const char* suffix : {"-wal", "-shm"}) {
            std::filesystem::path sidecar = src_db.string() + suffix;
            if (is_regular_file_noexcept(sidecar)) {
                std::filesystem::path dst_sidecar = db_path.string() + suffix;
                std::error_code sec;
                std::filesystem::copy_file(sidecar, dst_sidecar, std::filesystem::copy_options::overwrite_existing, sec);
            }
        }
        return true;
    }

    ~TempSqliteCopy() {
        if (!temp_dir.empty()) {
            std::error_code ec;
            std::filesystem::remove_all(temp_dir, ec);
        }
    }
};

std::string
sqlite_text(sqlite3_stmt* stmt, int col)
{
    const unsigned char* s = sqlite3_column_text(stmt, col);
    return s ? std::string(reinterpret_cast<const char*>(s)) : std::string();
}

std::vector<ImportedHistoryEntry>
read_chrome_history(const std::filesystem::path& history_file)
{
    std::vector<ImportedHistoryEntry> entries;
    TempSqliteCopy copy;
    if (!copy.copy_from(history_file)) return entries;

    sqlite3* db = nullptr;
    if (sqlite3_open_v2(copy.db_path.c_str(), &db, SQLITE_OPEN_READONLY, nullptr) != SQLITE_OK) {
        if (db) sqlite3_close(db);
        return entries;
    }
    defer([db] { sqlite3_close(db); });

    static constexpr const char* k_sql =
        "SELECT url, COALESCE(title, ''), COALESCE(last_visit_time, 0) "
        "FROM urls "
        "WHERE url LIKE 'http://%' OR url LIKE 'https://%' "
        "ORDER BY last_visit_time DESC "
        "LIMIT 2000;";

    sqlite3_stmt* stmt = nullptr;
    if (sqlite3_prepare_v2(db, k_sql, -1, &stmt, nullptr) != SQLITE_OK) {
        return entries;
    }
    defer([stmt] { sqlite3_finalize(stmt); });

    int64_t now_sec = std::chrono::duration_cast<std::chrono::seconds>(
        std::chrono::system_clock::now().time_since_epoch()).count();

    while (sqlite3_step(stmt) == SQLITE_ROW) {
        std::string url = sqlite_text(stmt, 0);
        std::string title = sqlite_text(stmt, 1);
        int64_t webkit_us = sqlite3_column_int64(stmt, 2);
        if (url.empty()) continue;

        // Chrome stores microseconds since 1601-01-01 00:00:00 UTC
        constexpr int64_t k_webkit_to_unix_sec = 11644473600LL;
        int64_t unix_sec = (webkit_us > 0) ? ((webkit_us / 1000000LL) - k_webkit_to_unix_sec) : now_sec;
        if (unix_sec <= 0 || unix_sec > now_sec + 86400) unix_sec = now_sec;

        entries.push_back(ImportedHistoryEntry{
            .title = title.empty() ? url : title,
            .url = std::move(url),
            .visited_at = unix_sec,
        });
    }
    return entries;
}

void
read_firefox_places(
    const std::filesystem::path& places_file,
    bool want_bookmarks,
    bool want_history,
    ImportedFolder& out_bookmarks,
    std::vector<ImportedHistoryEntry>& out_history)
{
    out_bookmarks.name = "Imported from Mozilla Firefox";

    TempSqliteCopy copy;
    if (!copy.copy_from(places_file)) return;

    sqlite3* db = nullptr;
    if (sqlite3_open_v2(copy.db_path.c_str(), &db, SQLITE_OPEN_READONLY, nullptr) != SQLITE_OK) {
        if (db) sqlite3_close(db);
        return;
    }
    defer([db] { sqlite3_close(db); });

    if (want_bookmarks) {
        struct FfRow {
            int64_t id = 0;
            int type = 0;
            int64_t parent = 0;
            std::string title;
            std::string url;
        };
        std::unordered_map<int64_t, FfRow> rows_by_id;
        std::unordered_map<int64_t, std::vector<int64_t>> children_by_parent;

        static constexpr const char* k_bm_sql =
            "SELECT b.id, b.type, b.parent, COALESCE(b.title, ''), COALESCE(p.url, '') "
            "FROM moz_bookmarks b "
            "LEFT JOIN moz_places p ON b.fk = p.id "
            "WHERE b.type IN (1, 2) "
            "ORDER BY b.parent, b.position;";

        sqlite3_stmt* stmt = nullptr;
        if (sqlite3_prepare_v2(db, k_bm_sql, -1, &stmt, nullptr) == SQLITE_OK) {
            defer([stmt] { sqlite3_finalize(stmt); });
            while (sqlite3_step(stmt) == SQLITE_ROW) {
                FfRow r;
                r.id = sqlite3_column_int64(stmt, 0);
                r.type = sqlite3_column_int(stmt, 1);
                r.parent = sqlite3_column_int64(stmt, 2);
                r.title = sqlite_text(stmt, 3);
                r.url = sqlite_text(stmt, 4);
                children_by_parent[r.parent].push_back(r.id);
                rows_by_id[r.id] = std::move(r);
            }
        }

        std::set<int64_t> visited;
        std::function<void(int64_t, ImportedFolder&)> build_tree = [&](int64_t folder_id, ImportedFolder& dst) {
            if (!visited.insert(folder_id).second) return;
            auto it = children_by_parent.find(folder_id);
            if (it == children_by_parent.end()) return;
            for (int64_t child_id : it->second) {
                auto rit = rows_by_id.find(child_id);
                if (rit == rows_by_id.end()) continue;
                const FfRow& row = rit->second;
                if (row.type == 1) {
                    if (!row.url.empty() &&
                        (row.url.starts_with("http://") || row.url.starts_with("https://") || row.url.starts_with("ftp://"))) {
                        dst.bookmarks.push_back(ImportedBookmark{
                            .title = row.title.empty() ? row.url : row.title,
                            .url = row.url,
                        });
                    }
                } else if (row.type == 2) {
                    ImportedFolder sub;
                    sub.name = row.title.empty() ? "Folder" : row.title;
                    build_tree(row.id, sub);
                    if (sub.count_bookmarks() > 0) {
                        dst.subfolders.push_back(std::move(sub));
                    }
                }
            }
        };

        // Standard Firefox root folders: 2=Toolbar, 3=Menu, 5=Other Bookmarks
        const std::pair<int64_t, const char*> ff_roots[] = {
            {2, "Bookmarks Toolbar"},
            {3, "Bookmarks Menu"},
            {5, "Other Bookmarks"},
        };
        for (const auto& [root_id, label] : ff_roots) {
            ImportedFolder sec;
            sec.name = label;
            build_tree(root_id, sec);
            if (sec.count_bookmarks() > 0) {
                out_bookmarks.subfolders.push_back(std::move(sec));
            }
        }
    }

    if (want_history) {
        static constexpr const char* k_hist_sql =
            "SELECT url, COALESCE(title, ''), COALESCE(last_visit_date, 0) "
            "FROM moz_places "
            "WHERE (url LIKE 'http://%' OR url LIKE 'https://%') AND visit_count > 0 "
            "ORDER BY last_visit_date DESC "
            "LIMIT 2000;";

        sqlite3_stmt* stmt = nullptr;
        if (sqlite3_prepare_v2(db, k_hist_sql, -1, &stmt, nullptr) == SQLITE_OK) {
            defer([stmt] { sqlite3_finalize(stmt); });
            int64_t now_sec = std::chrono::duration_cast<std::chrono::seconds>(
                std::chrono::system_clock::now().time_since_epoch()).count();

            while (sqlite3_step(stmt) == SQLITE_ROW) {
                std::string url = sqlite_text(stmt, 0);
                std::string title = sqlite_text(stmt, 1);
                int64_t visit_us = sqlite3_column_int64(stmt, 2);
                if (url.empty()) continue;

                int64_t unix_sec = (visit_us > 0) ? (visit_us / 1000000LL) : now_sec;
                if (unix_sec <= 0 || unix_sec > now_sec + 86400) unix_sec = now_sec;

                out_history.push_back(ImportedHistoryEntry{
                    .title = title.empty() ? url : title,
                    .url = std::move(url),
                    .visited_at = unix_sec,
                });
            }
        }
    }
}

} // namespace

struct _ImportFromBrowserDialog
{
    AdwDialog parent;

    GtkLabel* browser_title_label;
    GtkLabel* browser_subtitle_label;
    GtkDropDown* profile_dropdown;
    GtkCheckButton* bookmarks_check;
    GtkCheckButton* history_check;
    GtkLabel* status_label;
    GtkButton* cancel_button;
    GtkButton* import_button;

    ImportDialogCppData* cpp_data;
};

G_DEFINE_TYPE(ImportFromBrowserDialog, import_from_browser_dialog, ADW_TYPE_DIALOG)

static void
update_ui_for_selection(ImportFromBrowserDialog* self)
{
    if (!self->cpp_data || self->cpp_data->profiles.empty()) {
        gtk_widget_set_sensitive(GTK_WIDGET(self->profile_dropdown), FALSE);
        gtk_widget_set_sensitive(GTK_WIDGET(self->bookmarks_check), FALSE);
        gtk_widget_set_sensitive(GTK_WIDGET(self->history_check), FALSE);
        gtk_widget_set_sensitive(GTK_WIDGET(self->import_button), FALSE);
        gtk_label_set_text(self->status_label,
            _("No installed Chrome, Chromium, Brave, or Firefox profiles were detected."));
        gtk_widget_set_visible(GTK_WIDGET(self->status_label), TRUE);
        return;
    }

    guint sel = gtk_drop_down_get_selected(self->profile_dropdown);
    if (sel >= self->cpp_data->profiles.size()) sel = 0;
    const DetectedProfile& prof = self->cpp_data->profiles[sel];

    gtk_label_set_text(self->browser_title_label, prof.browser_name.c_str());
    gtk_label_set_text(self->browser_subtitle_label, prof.dir.c_str());

    gtk_widget_set_sensitive(GTK_WIDGET(self->bookmarks_check), prof.has_bookmarks && !self->cpp_data->importing);
    gtk_widget_set_sensitive(GTK_WIDGET(self->history_check), prof.has_history && !self->cpp_data->importing);
    if (!prof.has_bookmarks) gtk_check_button_set_active(self->bookmarks_check, FALSE);
    if (!prof.has_history) gtk_check_button_set_active(self->history_check, FALSE);

    bool any_checked =
        (prof.has_bookmarks && gtk_check_button_get_active(self->bookmarks_check)) ||
        (prof.has_history && gtk_check_button_get_active(self->history_check));
    gtk_widget_set_sensitive(GTK_WIDGET(self->import_button), any_checked && !self->cpp_data->importing);
}

AdwDialog*
import_from_browser_dialog_new()
{
    return ADW_DIALOG(g_object_new(IMPORT_FROM_BROWSER_DIALOG_TYPE, NULL));
}

static void
on_profile_selected(GtkDropDown* dropdown, GParamSpec* pspec, gpointer user_data)
{
    update_ui_for_selection(IMPORT_FROM_BROWSER_DIALOG(user_data));
}

static void
on_option_toggled(GtkCheckButton* check, gpointer user_data)
{
    update_ui_for_selection(IMPORT_FROM_BROWSER_DIALOG(user_data));
}

static void
on_cancel_clicked(GtkButton* button, gpointer user_data)
{
    adw_dialog_close(ADW_DIALOG(user_data));
}

namespace {

struct ImportProgress {
    orion::gtk::WeakRefWrapper dialog_weak;
    orion::gtk::WeakRefWrapper win_weak;
    size_t pending_ops = 0;
    size_t bookmarks_imported = 0;
    size_t history_imported = 0;

    void finish_one() {
        if (pending_ops > 0) --pending_ops;
        if (pending_ops > 0) return;

        if (auto w = win_weak.lock()) {
            main_window_invalidate_command_bar_library(MAIN_WINDOW(w.get()));
        }
        if (auto d = dialog_weak.lock()) {
            ImportFromBrowserDialog* dlg = IMPORT_FROM_BROWSER_DIALOG(d.get());
            if (dlg->cpp_data) dlg->cpp_data->importing = false;
            std::string summary = std::format(
                "Imported {} bookmarks and {} history entries.",
                bookmarks_imported, history_imported);
            gtk_label_set_text(dlg->status_label, summary.c_str());
            gtk_widget_set_visible(GTK_WIDGET(dlg->status_label), TRUE);
            gtk_button_set_label(dlg->import_button, _("Import"));
            update_ui_for_selection(dlg);
        }
    }
};

void
import_folder_contents(
    orion::ProfileId profile_id,
    orion::BookmarkFolderId parent_folder_id,
    ImportedFolder folder,
    std::shared_ptr<ImportProgress> progress)
{
    for (const ImportedBookmark& bm : folder.bookmarks) {
        progress->pending_ops++;
        orion::CreateBookmarkQuery q{};
        q.profile_id = profile_id;
        q.name = bm.title;
        q.address = bm.url;
        q.parent_folder_id = parent_folder_id;
        global_core_api->create_bookmark(q, [progress](orion::CreateBookmarkReply reply) {
            if (!reply.err) {
                progress->bookmarks_imported++;
            } else {
                VERIFY_LOG(reply.err);
            }
            progress->finish_one();
        });
    }

    for (ImportedFolder& sub : folder.subfolders) {
        progress->pending_ops++;
        orion::CreateBookmarkFolderQuery fq{};
        fq.profile_id = profile_id;
        fq.name = sub.name;
        fq.parent_folder_id = parent_folder_id;
        auto sub_ptr = std::make_shared<ImportedFolder>(std::move(sub));
        global_core_api->create_bookmark_folder(fq, [profile_id, sub_ptr, progress](orion::CreateBookmarkFolderReply reply) {
            if (!reply.err) {
                import_folder_contents(profile_id, reply.folder_id, std::move(*sub_ptr), progress);
            } else {
                VERIFY_LOG(reply.err);
            }
            progress->finish_one();
        });
    }
}

} // namespace

static void
on_import_clicked(GtkButton* button, gpointer user_data)
{
    ImportFromBrowserDialog* self = IMPORT_FROM_BROWSER_DIALOG(user_data);
    if (!self->cpp_data || self->cpp_data->profiles.empty() || self->cpp_data->importing) return;

    guint sel = gtk_drop_down_get_selected(self->profile_dropdown);
    if (sel >= self->cpp_data->profiles.size()) return;
    const DetectedProfile prof = self->cpp_data->profiles[sel];

    bool want_bookmarks = prof.has_bookmarks && gtk_check_button_get_active(self->bookmarks_check);
    bool want_history = prof.has_history && gtk_check_button_get_active(self->history_check);
    if (!want_bookmarks && !want_history) return;

    MainWindow* win = orion::gtk::get_root_main_window(GTK_WIDGET(self));
    if (!win) {
        if (GtkApplication* app = GTK_APPLICATION(g_application_get_default())) {
            if (GtkWindow* active = gtk_application_get_active_window(app)) {
                if (MAIN_IS_WINDOW(active)) win = MAIN_WINDOW(active);
            }
        }
    }
    if (!win) {
        gtk_label_set_text(self->status_label, _("Could not determine active browser profile."));
        gtk_widget_set_visible(GTK_WIDGET(self->status_label), TRUE);
        return;
    }

    orion::ProfileId profile_id = main_window_get_current_profile_id(win);

    self->cpp_data->importing = true;
    gtk_button_set_label(self->import_button, _("Importing…"));
    gtk_label_set_text(self->status_label, _("Reading browser data…"));
    gtk_widget_set_visible(GTK_WIDGET(self->status_label), TRUE);
    update_ui_for_selection(self);

    ImportedFolder bookmarks_tree;
    std::vector<ImportedHistoryEntry> history_entries;

    if (prof.kind == BrowserKind::firefox) {
        read_firefox_places(prof.dir / "places.sqlite", want_bookmarks, want_history, bookmarks_tree, history_entries);
    } else {
        if (want_bookmarks) {
            bookmarks_tree = read_chrome_bookmarks(prof.dir / "Bookmarks", prof.browser_name);
        }
        if (want_history) {
            history_entries = read_chrome_history(prof.dir / "History");
        }
    }

    size_t total_bm = bookmarks_tree.count_bookmarks();
    if (total_bm == 0 && history_entries.empty()) {
        self->cpp_data->importing = false;
        gtk_button_set_label(self->import_button, _("Import"));
        gtk_label_set_text(self->status_label, _("No bookmarks or history entries found in this profile."));
        update_ui_for_selection(self);
        return;
    }

    auto progress = std::make_shared<ImportProgress>();
    progress->dialog_weak.reset(G_OBJECT(self));
    progress->win_weak.reset(G_OBJECT(win));
    // Guard op so finish_one() cannot fire prematurely while queueing async calls
    progress->pending_ops = 1;

    if (total_bm > 0) {
        progress->pending_ops++;
        orion::CreateBookmarkFolderQuery root_fq{};
        root_fq.profile_id = profile_id;
        root_fq.name = bookmarks_tree.name;
        root_fq.parent_folder_id = orion::BookmarkFolderId(0);
        auto tree_ptr = std::make_shared<ImportedFolder>(std::move(bookmarks_tree));
        global_core_api->create_bookmark_folder(root_fq, [profile_id, tree_ptr, progress](orion::CreateBookmarkFolderReply reply) {
            if (!reply.err) {
                import_folder_contents(profile_id, reply.folder_id, std::move(*tree_ptr), progress);
            } else {
                VERIFY_LOG(reply.err);
            }
            progress->finish_one();
        });
    }

    for (const ImportedHistoryEntry& entry : history_entries) {
        progress->pending_ops++;
        orion::CreateHistoryEntryQuery hq{};
        hq.profile_id = profile_id;
        hq.visited_at = orion::UnixTimeUtc64(entry.visited_at);
        hq.website = entry.title;
        hq.address = entry.url;
        global_core_api->create_history_entry(hq, [progress](orion::CreateHistoryEntryReply reply) {
            if (!reply.err) {
                progress->history_imported++;
            } else {
                VERIFY_LOG(reply.err);
            }
            progress->finish_one();
        });
    }

    progress->finish_one();
}

static void
import_from_browser_dialog_finalize(GObject* object)
{
    ImportFromBrowserDialog* self = IMPORT_FROM_BROWSER_DIALOG(object);
    delete self->cpp_data;
    self->cpp_data = nullptr;
    G_OBJECT_CLASS(import_from_browser_dialog_parent_class)->finalize(object);
}

static void
import_from_browser_dialog_init(ImportFromBrowserDialog* self)
{
    self->cpp_data = new ImportDialogCppData();
    gtk_widget_init_template(GTK_WIDGET(self));

    self->cpp_data->profiles = detect_installed_profiles();

    GtkStringList* model = gtk_string_list_new(nullptr);
    if (self->cpp_data->profiles.empty()) {
        gtk_string_list_append(model, _("No browser profiles detected"));
    } else {
        for (const DetectedProfile& p : self->cpp_data->profiles) {
            gtk_string_list_append(model, p.display_label.c_str());
        }
    }
    gtk_drop_down_set_model(self->profile_dropdown, G_LIST_MODEL(model));
    g_object_unref(model);

    update_ui_for_selection(self);
}

static void
import_from_browser_dialog_class_init(ImportFromBrowserDialogClass* klass)
{
    GObjectClass* object_class = G_OBJECT_CLASS(klass);
    object_class->finalize = import_from_browser_dialog_finalize;

    GtkWidgetClass* widget_class = GTK_WIDGET_CLASS(klass);
    gtk_widget_class_set_template_from_resource(widget_class, GRESOURCE_PREFIX "/src/window/import_from_browser_dialog.ui");

    gtk_widget_class_bind_template_child(widget_class, ImportFromBrowserDialog, browser_title_label);
    gtk_widget_class_bind_template_child(widget_class, ImportFromBrowserDialog, browser_subtitle_label);
    gtk_widget_class_bind_template_child(widget_class, ImportFromBrowserDialog, profile_dropdown);
    gtk_widget_class_bind_template_child(widget_class, ImportFromBrowserDialog, bookmarks_check);
    gtk_widget_class_bind_template_child(widget_class, ImportFromBrowserDialog, history_check);
    gtk_widget_class_bind_template_child(widget_class, ImportFromBrowserDialog, status_label);
    gtk_widget_class_bind_template_child(widget_class, ImportFromBrowserDialog, cancel_button);
    gtk_widget_class_bind_template_child(widget_class, ImportFromBrowserDialog, import_button);

    gtk_widget_class_bind_template_callback(widget_class, on_profile_selected);
    gtk_widget_class_bind_template_callback(widget_class, on_option_toggled);
    gtk_widget_class_bind_template_callback(widget_class, on_cancel_clicked);
    gtk_widget_class_bind_template_callback(widget_class, on_import_clicked);
}
