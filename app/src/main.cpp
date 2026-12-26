#define ENABLE_VERBOSE_LOGS 0

#include <iostream>
#include <stdlib.h>
#include <gtk/gtk.h>
#include <signal.h>
#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <filesystem>
#include <stdint.h>
#include <string>
#include <string_view>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>
#include <vector>
#include <xf86drm.h>
#if defined(__GLIBC__)
#include <malloc.h>
#endif

#include "util/adaptive_refresh.h"
#include "util/adaptive_refresh_gtk.h"

extern "C" {

// Adaptive VRR-friendly vblank pacing for WebKitGTK's DisplayVBlankMonitorDRM:
// - Full native hardware refresh rate (120Hz/240Hz) during active input/gestures/scrolling
//   with zero overhead on drivers that allow drmWaitVBlank (AMD/Intel/Asahi DCP ProMotion VRR)
//   and native CRTC pacing on NVIDIA non-DRM-master EPERM.
// - Smoothly steps down idle/background cadence to save GPU/display power on VRR/ProMotion
//   and battery, waking immediately (<1ms via futex) on the next input event.
__attribute__((visibility("default")))
int drmWaitVBlank(int fd, drmVBlankPtr vbl)
{
    using DrmWaitVBlankFn = int (*)(int, drmVBlankPtr);
    static const DrmWaitVBlankFn real_fn =
        reinterpret_cast<DrmWaitVBlankFn>(dlsym(RTLD_NEXT, "drmWaitVBlank"));
    return dew::adaptive_refresh::drm_wait_vblank(fd, vbl, real_fn);
}

} // extern "C"

#include "app.h"
#include "app_downloader.h"
#include "app_password_storage.h"
#include "webextensions/webview_factory_host.h"
#include "util/webkit_util.h"

#include <core/core_api.h>

#include <common/src/log.h>
#include <common/src/error.h>
#include <common/src/file_system.h>
#include <common/src/defer.h>
#include <common/src/uri.h>
#include <common/src/run_loop.h>

struct UvGSource {
    GSource base;
    orion::RunLoop* run_loop;
    GMainLoop* main_loop;
    gpointer fd_tag;
    gint wakeup_pending;
};

static gboolean
uv_source_prepare(GSource* source, gint* timeout)
{
    auto* s = reinterpret_cast<UvGSource*>(source);
    if (g_atomic_int_get(&s->wakeup_pending)) {
        *timeout = 0;
        return TRUE;
    }
    const int t = s->run_loop->backend_timeout();
    *timeout = t;
    return t == 0 ? TRUE : FALSE;
}

static gboolean
uv_source_check(GSource* source)
{
    auto* s = reinterpret_cast<UvGSource*>(source);
    if (g_atomic_int_get(&s->wakeup_pending)) {
        return TRUE;
    }
    if (s->fd_tag != nullptr) {
        const GIOCondition revents = g_source_query_unix_fd(source, s->fd_tag);
        if (revents != 0) {
            return TRUE;
        }
    }
    return s->run_loop->backend_timeout() == 0 ? TRUE : FALSE;
}

static gboolean
uv_source_dispatch(GSource* source, GSourceFunc, gpointer)
{
    auto* s = reinterpret_cast<UvGSource*>(source);
    g_atomic_int_set(&s->wakeup_pending, 0);
    if (!s->run_loop->pump()) {
        g_main_loop_quit(s->main_loop);
        return G_SOURCE_REMOVE;
    }
    return G_SOURCE_CONTINUE;
}

static GSourceFuncs g_uv_source_funcs = {
    uv_source_prepare,
    uv_source_check,
    uv_source_dispatch,
    nullptr,
    nullptr,
    nullptr,
};

static bool
is_apple_silicon_linux()
{
    struct stat st{};
    if (stat("/sys/bus/platform/drivers/apple-dcp", &st) == 0) {
        return true;
    }
    const int fd = open("/proc/device-tree/compatible", O_RDONLY | O_CLOEXEC);
    if (fd < 0) {
        return false;
    }
    char buf[512];
    const ssize_t n = read(fd, buf, sizeof(buf));
    close(fd);
    if (n <= 0) {
        return false;
    }
    // /proc/device-tree/compatible contains NUL-separated compatible strings.
    return std::string_view(buf, static_cast<size_t>(n)).find("apple,") != std::string_view::npos;
}

static void
configure_platform_gpu_and_media_defaults()
{
    struct stat st{};

    if (is_apple_silicon_linux()) {
        // Apple Silicon Linux (Asahi / Borealis / DCP / Clearstem):
        // Keep WebKitGTK DMABuf renderer, GStreamer DMABuf/GL sinks, and default GSK renderer
        // enabled for zero-copy UMA + DCP overlay scanout and gtk4-clearstem GPU shaders.
        // Boost direct GStreamer v4l2codecs (Apple AVD H.264/HEVC/VP9/AV1 & AVE H.264/HEVC)
        // above software/va wrappers so WebKitGTK decodes/encodes directly with memory:DMABuf.
        setenv(
            "GST_PLUGIN_FEATURE_RANK",
            "v4l2slh264dec:260,v4l2slh265dec:260,v4l2slvp9dec:260,v4l2slav1dec:260,"
            "v4l2h264dec:258,v4l2h265dec:258,v4l2vp9dec:258,v4l2av1dec:258,"
            "v4l2h264enc:260,v4l2h265enc:260",
            0
        );
        return;
    }

    if (stat("/sys/module/nvidia_drm", &st) == 0) {
        // On hybrid-GPU machines (e.g. NVIDIA dGPU + AMD/Intel iGPU), pin EGL/Vulkan ICDs to
        // NVIDIA so WebKitWebProcess does not cross-load Mesa/Radeon alongside libEGL_nvidia.
        constexpr const char* kNvidiaEglVendor = "/usr/share/glvnd/egl_vendor.d/10_nvidia.json";
        if (stat(kNvidiaEglVendor, &st) == 0) {
            setenv("__EGL_VENDOR_LIBRARY_FILENAMES", kNvidiaEglVendor, 0);
        }
        constexpr const char* kNvidiaVulkanIcd = "/usr/share/vulkan/icd.d/nvidia_icd.json";
        if (stat(kNvidiaVulkanIcd, &st) == 0) {
            setenv("VK_DRIVER_FILES", kNvidiaVulkanIcd, 0);
        }
        // GTK 4.24's GL renderer avoids multi-GPU Vulkan probing stalls on NVIDIA Wayland.
        setenv("GSK_RENDERER", "gl", 0);
        // WebKitGTK's GStreamer DMABuf + GL video sinks fail with GL_INVALID_OPERATION on NVIDIA EGL
        // (rendering solid green/white boxes for HTML5 <video>, e.g. github.com hero).
        setenv("WEBKIT_GST_DMABUF_SINK_DISABLED", "1", 0);
        setenv("WEBKIT_GST_DISABLE_GL_SINK", "1", 0);
        // nvcodec fails CUDA init inside WebKit's bwrap sandbox, breaking AV1/H.265 fallback.
        setenv(
            "GST_PLUGIN_FEATURE_RANK",
            "nvh265dec:0,nvh264dec:0,nvav1dec:0,nvvp8dec:0,nvvp9dec:0,nvmpeg2videodec:0,nvmpeg4videodec:0,nvmpegvideodec:0",
            0
        );
        return;
    }

#if defined(__aarch64__)
    // Non-NVIDIA ARM64 Linux (V4L2 stateless/stateful media engines):
    // Prioritize V4L2 hardware video decoders while keeping zero-copy DMA-BUF rendering enabled.
    setenv(
        "GST_PLUGIN_FEATURE_RANK",
        "v4l2slh264dec:260,v4l2slh265dec:260,v4l2slvp9dec:260,v4l2slav1dec:260,"
        "v4l2h264dec:258,v4l2h265dec:258,v4l2vp9dec:258,v4l2av1dec:258,"
        "v4l2h264enc:260,v4l2h265enc:260",
        0
    );
#endif

    // AMD / Intel / non-NVIDIA ARM64: leave Vulkan, DMABuf zero-copy, and HW video decode enabled.
}

// On Linux distros whose Fontconfig rules (e.g. 50-omarchy.conf) assign a `binding="strong"`
// sans-serif alias after 49-sansserif.conf, WebKitGTK's FreeType font selector mistakes an
// uninstalled CSS font-family (like GitHub's "Monaspace Neon" before ui-monospace, monospace)
// for a strong explicit match to sans-serif and stops walking the CSS fallback stack.
// Generating a runtime Fontconfig wrapper that preserves every system & user conf.d rule
// except 49-sansserif.conf restores spec-compliant CSS font fallback (monospace stays mono!).
static void
configure_webkit_fontconfig_fallback()
{
    const char* existing_fc = std::getenv("FONTCONFIG_FILE");
    if (existing_fc && existing_fc[0] != '\0') {
        return;
    }

    std::error_code ec;
    const std::filesystem::path conf_d("/etc/fonts/conf.d");
    if (!std::filesystem::exists(conf_d / "49-sansserif.conf", ec)) {
        return;
    }

    std::vector<std::string> conf_files;
    for (const auto& entry : std::filesystem::directory_iterator(conf_d, ec)) {
        if (ec) break;
        const std::string name = entry.path().filename().string();
        if (name == "49-sansserif.conf") continue;
        if (name.size() > 5 && name.compare(name.size() - 5, 5, ".conf") == 0) {
            conf_files.push_back(entry.path().string());
        }
    }
    if (conf_files.empty()) {
        return;
    }
    std::sort(conf_files.begin(), conf_files.end());

    const char* data_dir = g_get_user_data_dir();
    if (!data_dir || data_dir[0] == '\0') {
        return;
    }
    std::filesystem::path dew_dir = std::filesystem::path(data_dir) / APPLICATION_COMMAND;
    std::filesystem::create_directories(dew_dir, ec);
    if (ec) {
        return;
    }

    std::filesystem::path out_path = dew_dir / "webkit-fonts.conf";
    std::string xml =
        "<?xml version=\"1.0\"?>\n"
        "<!DOCTYPE fontconfig SYSTEM \"urn:fontconfig:fonts.dtd\">\n"
        "<fontconfig>\n"
        "  <dir>/usr/share/fonts</dir>\n"
        "  <dir>/usr/local/share/fonts</dir>\n"
        "  <dir prefix=\"xdg\">fonts</dir>\n"
        "  <dir>~/.fonts</dir>\n"
        "  <cachedir>/var/cache/fontconfig</cachedir>\n"
        "  <cachedir prefix=\"xdg\">fontconfig</cachedir>\n";
    for (const auto& path : conf_files) {
        xml += "  <include ignore_missing=\"yes\">";
        xml += path;
        xml += "</include>\n";
    }
    xml += "</fontconfig>\n";

    // Avoid rewriting webkit-fonts.conf on every startup if contents are unchanged.
    {
        if (FILE* existing = std::fopen(out_path.c_str(), "rb")) {
            std::string cur;
            char buf[4096];
            size_t n = 0;
            while ((n = std::fread(buf, 1, sizeof(buf), existing)) > 0) {
                cur.append(buf, n);
            }
            std::fclose(existing);
            if (cur == xml) {
                setenv("FONTCONFIG_FILE", out_path.c_str(), 1);
                return;
            }
        }
    }

    std::filesystem::path tmp_path = dew_dir / "webkit-fonts.conf.tmp";
    FILE* f = std::fopen(tmp_path.c_str(), "wb");
    if (!f) {
        return;
    }
    const size_t written = std::fwrite(xml.data(), 1, xml.size(), f);
    const int close_rc = std::fclose(f);
    if (written != xml.size() || close_rc != 0) {
        std::filesystem::remove(tmp_path, ec);
        return;
    }
    std::filesystem::rename(tmp_path, out_path, ec);
    if (ec) {
        std::filesystem::remove(tmp_path, ec);
        return;
    }

    setenv("FONTCONFIG_FILE", out_path.c_str(), 1);
}

static void
migrate_legacy_dew_data_if_needed()
{
    if (std::string_view(APPLICATION_COMMAND) == "dew") {
        return;
    }

    const std::filesystem::path new_datadir = orion::get_data_directory_path(APPLICATION_COMMAND, {});
    const std::filesystem::path old_datadir = orion::get_data_directory_path("dew", {});
    if (new_datadir.empty() || old_datadir.empty() || new_datadir == old_datadir) {
        return;
    }

    std::error_code ec;
    const std::filesystem::path old_db = old_datadir / "profiles.db";
    const std::filesystem::path new_db = new_datadir / "profiles.db";
    if (!std::filesystem::is_regular_file(old_db, ec) || std::filesystem::is_regular_file(new_db, ec)) {
        return;
    }

    // Fast atomic directory rename when the new data directory does not exist yet.
    if (!std::filesystem::exists(new_datadir, ec)) {
        std::filesystem::create_directories(new_datadir.parent_path(), ec);
        ec.clear();
        std::filesystem::rename(old_datadir, new_datadir, ec);
        if (!ec) {
            orion::log_info("Migrated legacy profile data %s -> %s", old_datadir.c_str(), new_datadir.c_str());
        } else {
            orion::log_warning("Directory rename %s -> %s failed (%s); falling back to entry migration",
                old_datadir.c_str(), new_datadir.c_str(), ec.message().c_str());
        }
    }

    // Fallback entry-by-entry migration if target directory already existed (e.g. webkit-fonts.conf).
    if (!std::filesystem::is_regular_file(new_db, ec) && std::filesystem::is_regular_file(old_db, ec)) {
        std::filesystem::create_directories(new_datadir, ec);
        // Move WAL/SHM sidecars before the main SQLite database so the DB state stays consistent.
        for (const char* name : {"profiles.db-shm", "profiles.db-wal", "profiles.db"}) {
            const auto src = old_datadir / name;
            const auto dst = new_datadir / name;
            ec.clear();
            if (std::filesystem::is_regular_file(src, ec) && !std::filesystem::exists(dst, ec)) {
                std::filesystem::rename(src, dst, ec);
            }
        }
        ec.clear();
        for (const auto& entry : std::filesystem::directory_iterator(old_datadir, ec)) {
            if (ec) break;
            const auto dst = new_datadir / entry.path().filename();
            std::error_code move_ec;
            if (!std::filesystem::exists(dst, move_ec)) {
                std::filesystem::rename(entry.path(), dst, move_ec);
            }
        }
        orion::log_info("Migrated legacy Dew data into %s", new_datadir.c_str());
    }

    // Also migrate cache directory (~/.cache/dew -> ~/.cache/cirrus) when clean.
    if (const char* cache_dir = g_get_user_cache_dir(); cache_dir && cache_dir[0] != '\0') {
        const std::filesystem::path old_cache = std::filesystem::path(cache_dir) / "dew";
        const std::filesystem::path new_cache = std::filesystem::path(cache_dir) / APPLICATION_COMMAND;
        ec.clear();
        if (std::filesystem::is_directory(old_cache, ec) && !std::filesystem::exists(new_cache, ec)) {
            std::filesystem::rename(old_cache, new_cache, ec);
        }
    }
}

static orion::Error
init(int argc, char** argv, char** envp, int* exit_status)
{
    migrate_legacy_dew_data_if_needed();
    configure_platform_gpu_and_media_defaults();
    configure_webkit_fontconfig_fallback();

    bool debug_mode = false;
    for (int i = 1; i < argc; ++i) {
        if (std::string_view(argv[i]) == "--debug") {
            debug_mode = true;
            break;
        }
    }

    const char* force_sw = std::getenv("CIRRUS_FORCE_SOFTWARE_GL");
    if (!force_sw || !force_sw[0]) {
        force_sw = std::getenv("DEW_FORCE_SOFTWARE_GL");
    }
    if (force_sw && std::string_view(force_sw) == "1") {
        setenv("GSK_RENDERER", "opengl", 0);
        setenv("LIBGL_ALWAYS_SOFTWARE", "1", 0);
        setenv("GALLIUM_DRIVER", "llvmpipe", 0);
        setenv("LIBGL_DEBUG", "quiet", 0);
        setenv("MESA_DEBUG", "0", 0);
    }

	orion::log_info("orion-linux is starting");
    orion::log_info("App version: %s (WebKit %s)", APPLICATION_VERSION, orion::webkit::get_webkit_version().c_str());
    orion::log_info("App is beta: %s", APPLICATION_IS_BETA ? "true" : "false");
    if (debug_mode) {
        orion::log_info("Debug mode: %s", debug_mode ? "true" : "false");
    }
    
	orion::log_debug("CommandLine:");
	for (int i = 0; i < argc; ++i) {
		orion::log_debug("\t%s", argv[i]);
	}
	orion::log_debug("Environment:");
	for (char** env = envp; *env != 0; ++env) {
		orion::log_debug("\t%s", *env);
	}

#ifndef NDEBUG
    // visually separate environment variables from the rest of the output
    printf("------------------------------------------------------------------------------------------------------------------------\n");
#endif

    // do not abort the program if SIGPIPE (broken pipe) signal is received
    signal(SIGPIPE, SIG_IGN);

    //flatpak specific migration to move existing dbs in wrong location
#if defined(FLATPAK_BUILD) && FLATPAK_BUILD
    std::filesystem::path datadir = orion::get_data_directory_path(APPLICATION_COMMAND, {});
    std::filesystem::path old_datadir = std::filesystem::path(std::getenv("HOME")) / ".var" / "app" / "com.kagi.Orion" / "data";

    //checks whether new db exists, if not, checks for old db,
    //if old db exists first moves the wal and shm, then moves old db
    //renames are atomic and our condition is a new db existing and 
    if(datadir != old_datadir)
    {
        std::filesystem::path old_db_path = old_datadir / "profiles.db";
        std::filesystem::path new_db_path = datadir / "profiles.db";

        std::error_code ec;

        if(!std::filesystem::is_regular_file(new_db_path, ec) && std::filesystem::is_regular_file(old_db_path, ec))
        {
            VERIFY(orion::ensure_parent_directories(new_db_path));
            orion::log_info("found profiles database in old path but not new, moving to new path...");

            std::filesystem::path old_shm_path = old_datadir / "profiles.db-shm";
            std::filesystem::path new_shm_path = datadir / "profiles.db-shm";
            if(std::filesystem::is_regular_file(old_shm_path, ec))
            {
                std::filesystem::rename(old_shm_path, new_shm_path, ec);
                if(ec)
                {
                    orion::log_error("failed to move %s to %s: %s", old_shm_path.c_str(), new_shm_path.c_str(), ec.message().c_str());
                    RAISE(orion::ErrorCode::io, "failed to move %s to %s: %s", old_shm_path.c_str(), new_shm_path.c_str(), ec.message().c_str());
                }
                else
                {
                    orion::log_info("moved %s to %s", old_shm_path.c_str(), (new_shm_path).c_str());
                }
            }
            std::filesystem::path old_wal_path = old_datadir / "profiles.db-wal";
            std::filesystem::path new_wal_path = datadir / "profiles.db-wal";
            if(std::filesystem::is_regular_file(old_wal_path, ec))
            {
                std::filesystem::rename(old_wal_path, new_wal_path, ec);
                if(ec)
                {
                    orion::log_error("failed to move %s to %s: %s", old_wal_path.c_str(), new_wal_path.c_str(), ec.message().c_str());
                    RAISE(orion::ErrorCode::io, "failed to move %s to %s: %s", old_wal_path.c_str(), new_wal_path.c_str(), ec.message().c_str());
                }
                else
                {
                    orion::log_info("moved %s to %s", old_wal_path.c_str(), new_wal_path.c_str());
                }
            }

            std::filesystem::rename(old_db_path, new_db_path, ec);

            if(ec)
            {
                orion::log_error("failed to move %s to %s: %s", old_db_path.c_str(), new_db_path.c_str(), ec.message().c_str());
                RAISE(orion::ErrorCode::io, "failed to move %s to %s: %s", old_db_path.c_str(), new_db_path.c_str(), ec.message().c_str());
            }
            else
            {
                orion::log_info("moved %s to %s", old_db_path.c_str(), new_db_path.c_str());
            }
        }
    }
#endif

    // Sets the ref count to 1
	GApplication* app = G_APPLICATION(orion_app_new());
    orion::log_verbose("main: app_ref_count=%u", G_OBJECT(app)->ref_count);

    // We have to replace GLib's g_application_run(app, argc, argv) call with
    // our custom setup because we want to use our own run loop that controls
    // the UI GLib loop. By default, GLib application does not need argc or
    // argv parameters so there is no need to pass them to GLib at the moment.

    // The issue is that g_application_run is the only method that unregisters
    // the application and which sets private is_registered flag to FALSE.
    // That is probably the only way to reset this flag after g_application_register
    // call sets it to TRUE. Also, g_object_new sets ref count to 1. Calling
    // g_application_register increments GObject ref count, setting it to 2.
    // Now, when trying to g_object_unref 2 times to destroy the application
    // (and calling its finalize method), a warning is emitted because
    // the internal is_registered flag is still TRUE.

    // Initialize the application (mimics g_application_run's startup).
    // This bumps the ref count by 1 only if the app object is a primary instance
    GError* err = NULL;
    gboolean success = g_application_register(app, NULL /* cancellable */, &err);
    if (!success) {
        orion::log_error("%s", err->message);
        g_clear_pointer(&err, g_error_free);
        RAISE(orion::ErrorCode::io, "failed to register application to d-bus");
    }

    // Canonicalize any local filesystem paths relative to the caller's working directory
    // before handing args off over D-Bus or into cold-start startup.
    std::vector<std::string> launch_args;
    launch_args.reserve(static_cast<size_t>(argc) + 1);
    bool positional_only = false;
    for (int i = 0; i < argc; ++i) {
        std::string arg = argv[i] ? argv[i] : "";
        if (i == 0) {
            launch_args.push_back(std::move(arg));
            continue;
        }
        if (!positional_only && arg == "--") {
            positional_only = true;
            launch_args.push_back(std::move(arg));
            continue;
        }
        if (positional_only || (!arg.empty() && arg[0] != '-')) {
            if (char* scheme = g_uri_parse_scheme(arg.c_str())) {
                g_free(scheme);
            } else {
                std::error_code ec;
                if (std::filesystem::exists(arg, ec)) {
                    char* canonical = g_canonicalize_filename(arg.c_str(), nullptr);
                    if (canonical) {
                        GError* uri_err = nullptr;
                        char* uri = g_filename_to_uri(canonical, nullptr, &uri_err);
                        if (uri) {
                            arg = uri;
                            g_free(uri);
                        }
                        g_clear_error(&uri_err);
                        g_free(canonical);
                    }
                }
            }
        }
        launch_args.push_back(std::move(arg));
    }

    if(g_application_get_is_remote(app))
    {
        const char* activation_token = g_getenv("XDG_ACTIVATION_TOKEN");
        if (!activation_token || !activation_token[0]) {
            activation_token = g_getenv("DESKTOP_STARTUP_ID");
        }
        if (activation_token && activation_token[0]) {
            launch_args.push_back(std::string("--orion-activation-token=") + activation_token);
        }

        std::vector<const char*> strv;
        strv.reserve(launch_args.size());
        for (const auto& s : launch_args) {
            strv.push_back(s.c_str());
        }

        GVariant* args = g_variant_ref_sink(g_variant_new_strv(strv.data(), static_cast<gssize>(strv.size())));
        defer([args]{ g_variant_unref(args); });

#if NDEBUG
        g_action_group_activate_action(G_ACTION_GROUP(app), "remote-activate", args);
        if (GDBusConnection* conn = g_application_get_dbus_connection(app)) {
            g_dbus_connection_flush_sync(conn, nullptr, nullptr);
        }
#else
        RAISE(orion::ErrorCode::assert, "attempted debug launch but another instance of the app was already running,\n"
            "close that to ensure you're interacting with a new instance");
#endif
    }
    else
    {
        defer([app]{
            orion::log_verbose("main: app_ref_count=%u", G_OBJECT(app)->ref_count);
            g_object_unref(app);
            // Mostly vanity, the app object will still leak because we would need to call
            // another g_object_unref to destroy it here.
        });

        global_core_api = orion::CoreApi::create(APPLICATION_COMMAND); //intentionally passing APPLICATION_COMMAND for a more natural data path inside webkit
        auto core_api = global_core_api;
        core_api->set_debug_mode(debug_mode);
        core_api->set_password_storage(orion::app_password_storage());
        core_api->set_downloader_factory(orion::app_downloader_factory());

        VERIFY(core_api->init());

        orion_app_set_startup_args(ORION_APP(app), std::move(launch_args));
        orion_app_startup(ORION_APP(app));
        dew::adaptive_refresh::attach_to_application(GTK_APPLICATION(app));
        // Emits "activate" signal
        g_application_activate(app);

        if (exit_status) {
            *exit_status = EXIT_SUCCESS; // hard-coded at the moment
        }

        // Drive libuv natively inside GLib's GMainLoop via its epoll fd + wakeup hook.
        // This eliminates the 1ms polling timer and preserves native Wayland frame pacing.
        GMainContext* context = g_main_context_default();
        GMainLoop* main_loop = g_main_loop_new(context, FALSE);
        orion::RunLoop* run_loop = orion::tls_run_loop();

        auto* uv_source = reinterpret_cast<UvGSource*>(
            g_source_new(&g_uv_source_funcs, sizeof(UvGSource)));
        uv_source->run_loop = run_loop;
        uv_source->main_loop = main_loop;
        uv_source->fd_tag = nullptr;
        g_atomic_int_set(&uv_source->wakeup_pending, 1);

        const int uv_fd = run_loop->backend_fd();
        if (uv_fd >= 0) {
            uv_source->fd_tag = g_source_add_unix_fd(
                &uv_source->base,
                uv_fd,
                static_cast<GIOCondition>(G_IO_IN | G_IO_OUT | G_IO_ERR | G_IO_HUP));
        }

        run_loop->set_wakeup_hook([uv_source, context]() {
            g_atomic_int_set(&uv_source->wakeup_pending, 1);
            g_main_context_wakeup(context);
        });

        g_source_attach(&uv_source->base, context);
        core_api->prepare_run_loop();

        g_main_loop_run(main_loop);

        run_loop->set_wakeup_hook(nullptr);
        g_source_destroy(&uv_source->base);
        g_source_unref(&uv_source->base);

        while (g_main_context_pending(context)) {
            g_main_context_iteration(context, FALSE);
        }
        g_main_loop_unref(main_loop);

        dew::adaptive_refresh::detach_from_application(GTK_APPLICATION(app));
        orion_app_cleanup(ORION_APP(app));
    }

    

    SUCCEED();
}

static void
check_dispatch_arg_leaks()
{
    int count = orion::global_dispatch_arg_count.load(std::memory_order_relaxed);
    if (count != 0) {
        // This means that DispatchArg objects in orion RunLoop were not destroyed properly.
        orion::log_error("reamining DispatchArg objects count: %d (but 0 expected)", count);
    } else {
        orion::log_verbose("remaining DispatchArg objects count: %d", count);
    }
}

static void
check_core_api_leaks()
{
    int count = orion::global_core_api_count.load(std::memory_order_relaxed);
    if (count != 0) {
        // This means that CoreApi objects were not destroyed properly.
        orion::log_error("remaining CoreApi objects count: %d (but 0 expected)", count);
    } else {
        orion::log_verbose("remaining CoreApi objects count: %d", count);
    }
}

static void
check_run_loop_leaks()
{
    int count = orion::global_run_loop_count.load(std::memory_order_relaxed);
    if (count != 0) {
        // This means that RunLoop objects were not destroyed properly.
        orion::log_error("remaining RunLoop objects count: %d (but 0 expected)", count);
    } else {
        orion::log_verbose("remaining RunLoop objects count: %d", count);
    }
}

static void
check_webview_factory_leaks()
{
    int count = WebExtensions::global_webview_factory_count.load(std::memory_order_relaxed);
    if (count != 0) {
        // This means that WebExtensionWebViewFactoryImpl objects were not destroyed properly.
        orion::log_error("remaining WebExtensionWebViewFactoryImpl objects count: %d (but 0 expected)", count);
    } else {
        orion::log_verbose("remaining WebExtensionWebViewFactoryImpl objects count: %d", count);
    }
}

static void
check_object_leaks()
{
    check_dispatch_arg_leaks();
    check_core_api_leaks();
    check_run_loop_leaks();
    check_webview_factory_leaks();
}

int
main(int argc, char** argv, char** envp)
{
    // Cap glibc malloc arenas and tighten trim threshold before GTK/GLib/WebKit threads spawn.
    // Cuts RSS/PSS overhead dramatically on 16 KiB-page ARM64 (Apple Silicon) and multi-threaded GTK4,
    // and propagates MALLOC_ARENA_MAX=2 to spawned WebKit child processes.
    setenv("MALLOC_ARENA_MAX", "2", 0);
#if defined(__GLIBC__)
    mallopt(M_ARENA_MAX, 2);
    mallopt(M_TRIM_THRESHOLD, 64 * 1024);
#endif

    int exit_status = 0;
    orion::Error err = init(argc, argv, envp, &exit_status);
    if (err) {
        orion::log_error("unhandled error (%s): %s", err.code_name().c_str(), err.to_string().c_str());
        return EXIT_FAILURE;
    }
    orion::log_verbose("orion exiting gracefully with exist status %d", exit_status);

    // This reset may still be needed to ensure that the global CoreApi is properly destroyed.
    // But it is probably unnecessary.
    global_core_api = nullptr;

    check_object_leaks();

	return exit_status;
}
