#include <common/src/dispatch.h>
#include <common/src/log.h>
#include <common/src/uri.h>
#include <core/webextensions/extension.h>
#include <core/webextensions/package_inspector.h>
#include <core/webextensions/private/runtime.h>
#include <core/webextensions/runtime_impl.h>
#include <rfl/json.hpp>

#include <algorithm>
#include <cctype>
#include <cerrno>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <sstream>

#if !defined(_WIN32)
#include <fcntl.h>
#include <signal.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>
#endif

namespace WebExtensions {

namespace {

constexpr uint32_t kMaxNativeMessageBytes = 4U * 1024U * 1024U;

bool
is_valid_native_host_name(const std::string& name)
{
    if(name.empty() || name.size() > 256) return false;
    if(name.front() == '.' || name.back() == '.') return false;
    bool prev_dot = false;
    for(unsigned char c : name) {
        if(c == '.') {
            if(prev_dot) return false;
            prev_dot = true;
            continue;
        }
        prev_dot = false;
        if(!std::isalnum(c) && c != '_') {
            return false;
        }
    }
    return true;
}

struct NativeHostManifest {
    std::string name;
    std::string executable_path;
    std::string manifest_path;
    bool is_mozilla = false;
};

const rfl::Generic*
find_json_prop(const rfl::Generic::Object& obj, const std::string& key)
{
    auto it = std::find_if(obj.begin(), obj.end(), [&](const auto& kv) {
        return kv.first == key;
    });
    return it == obj.end() ? nullptr : &it->second;
}

std::optional<NativeHostManifest>
find_native_host_manifest(const std::string& application, std::string& error_out)
{
    if(!is_valid_native_host_name(application)) {
        error_out = "Invalid native messaging host name: " + application;
        return std::nullopt;
    }

    std::vector<std::pair<std::filesystem::path, bool>> search_dirs;
    const char* home = std::getenv("HOME");
    if(home && *home) {
        const std::filesystem::path h(home);
        search_dirs.emplace_back(h / ".config/google-chrome/NativeMessagingHosts", false);
        search_dirs.emplace_back(h / ".config/chromium/NativeMessagingHosts", false);
        search_dirs.emplace_back(h / ".config/BraveSoftware/Brave-Browser/NativeMessagingHosts", false);
        search_dirs.emplace_back(h / ".mozilla/native-messaging-hosts", true);
    }
    search_dirs.emplace_back("/etc/opt/chrome/native-messaging-hosts", false);
    search_dirs.emplace_back("/etc/chromium/native-messaging-hosts", false);
    search_dirs.emplace_back("/etc/brave/native-messaging-hosts", false);
    search_dirs.emplace_back("/usr/lib/mozilla/native-messaging-hosts", true);
    search_dirs.emplace_back("/usr/lib64/mozilla/native-messaging-hosts", true);

    const std::string filename = application + ".json";
    for(const auto& [dir, is_mozilla_dir] : search_dirs) {
        const std::filesystem::path candidate = dir / filename;
        std::error_code ec;
        if(!std::filesystem::is_regular_file(candidate, ec)) {
            continue;
        }
        std::ifstream file(candidate);
        if(!file.is_open()) {
            continue;
        }
        std::stringstream buffer;
        buffer << file.rdbuf();
        auto parsed = rfl::json::read<rfl::Generic>(strip_utf8_bom(buffer.str()));
        if(!parsed) {
            continue;
        }
        const auto* obj = std::get_if<rfl::Generic::Object>(&parsed->get());
        if(!obj) {
            continue;
        }
        if(const auto* type_val = find_json_prop(*obj, "type")) {
            const auto* type_str = std::get_if<std::string>(&type_val->get());
            if(!type_str || *type_str != "stdio") {
                continue;
            }
        }
        const auto* path_val = find_json_prop(*obj, "path");
        if(!path_val) {
            continue;
        }
        const auto* path_str = std::get_if<std::string>(&path_val->get());
        if(!path_str || path_str->empty()) {
            continue;
        }
        std::filesystem::path exe_path(*path_str);
        if(exe_path.is_relative()) {
            exe_path = dir / exe_path;
        }
#if !defined(_WIN32)
        if(::access(exe_path.c_str(), X_OK) != 0) {
            continue;
        }
#endif
        NativeHostManifest manifest;
        manifest.name = application;
        manifest.executable_path = exe_path.string();
        manifest.manifest_path = candidate.string();
        manifest.is_mozilla = is_mozilla_dir || (find_json_prop(*obj, "allowed_extensions") != nullptr
            && find_json_prop(*obj, "allowed_origins") == nullptr);
        return manifest;
    }

    error_out = "Specified native messaging host not found.";
    return std::nullopt;
}

#if !defined(_WIN32)
void
set_cloexec(int fd)
{
    const int flags = ::fcntl(fd, F_GETFD);
    if(flags >= 0) {
        ::fcntl(fd, F_SETFD, flags | FD_CLOEXEC);
    }
}

bool
write_all_fd(int fd, const uint8_t* data, size_t len)
{
    size_t written = 0;
    while(written < len) {
        const ssize_t n = ::write(fd, data + written, len - written);
        if(n > 0) {
            written += static_cast<size_t>(n);
            continue;
        }
        if(n < 0 && errno == EINTR) {
            continue;
        }
        return false;
    }
    return true;
}

bool
read_all_fd(int fd, uint8_t* data, size_t len)
{
    size_t got = 0;
    while(got < len) {
        const ssize_t n = ::read(fd, data + got, len - got);
        if(n > 0) {
            got += static_cast<size_t>(n);
            continue;
        }
        if(n < 0 && errno == EINTR) {
            continue;
        }
        return false;
    }
    return true;
}

bool
write_native_message(int fd, const std::string& json_payload)
{
    if(fd < 0 || json_payload.size() > kMaxNativeMessageBytes) {
        return false;
    }
    const uint32_t len = static_cast<uint32_t>(json_payload.size());
    const uint8_t header[4] = {
        static_cast<uint8_t>(len & 0xFFU),
        static_cast<uint8_t>((len >> 8) & 0xFFU),
        static_cast<uint8_t>((len >> 16) & 0xFFU),
        static_cast<uint8_t>((len >> 24) & 0xFFU),
    };
    if(!write_all_fd(fd, header, sizeof(header))) {
        return false;
    }
    return write_all_fd(
        fd, reinterpret_cast<const uint8_t*>(json_payload.data()), json_payload.size());
}

std::optional<std::string>
read_native_message(int fd)
{
    if(fd < 0) return std::nullopt;
    uint8_t header[4];
    if(!read_all_fd(fd, header, sizeof(header))) {
        return std::nullopt;
    }
    const uint32_t len =
        static_cast<uint32_t>(header[0])
        | (static_cast<uint32_t>(header[1]) << 8)
        | (static_cast<uint32_t>(header[2]) << 16)
        | (static_cast<uint32_t>(header[3]) << 24);
    if(len == 0 || len > kMaxNativeMessageBytes) {
        return std::nullopt;
    }
    std::string payload(len, '\0');
    if(!read_all_fd(fd, reinterpret_cast<uint8_t*>(payload.data()), len)) {
        return std::nullopt;
    }
    return payload;
}

struct SpawnedHost {
    int stdin_fd = -1;
    int stdout_fd = -1;
    pid_t pid = -1;
};

std::optional<SpawnedHost>
spawn_native_host(
    const NativeHostManifest& manifest,
    const std::string& extension_id,
    std::string& error_out)
{
    int in_pipe[2] = {-1, -1};
    int out_pipe[2] = {-1, -1};
    if(::pipe(in_pipe) != 0) {
        error_out = "Failed to create stdin pipe for native messaging host";
        return std::nullopt;
    }
    if(::pipe(out_pipe) != 0) {
        ::close(in_pipe[0]);
        ::close(in_pipe[1]);
        error_out = "Failed to create stdout pipe for native messaging host";
        return std::nullopt;
    }
    set_cloexec(in_pipe[0]);
    set_cloexec(in_pipe[1]);
    set_cloexec(out_pipe[0]);
    set_cloexec(out_pipe[1]);

    const std::string chrome_origin = "chrome-extension://" + extension_id + "/";
    const std::filesystem::path work_dir =
        std::filesystem::path(manifest.executable_path).parent_path();

    const pid_t pid = ::fork();
    if(pid < 0) {
        ::close(in_pipe[0]);
        ::close(in_pipe[1]);
        ::close(out_pipe[0]);
        ::close(out_pipe[1]);
        error_out = "Failed to fork native messaging host process";
        return std::nullopt;
    }
    if(pid == 0) {
        // Child process: wire stdin/stdout and exec the native host.
        ::dup2(in_pipe[0], STDIN_FILENO);
        ::dup2(out_pipe[1], STDOUT_FILENO);
        ::close(in_pipe[0]);
        ::close(in_pipe[1]);
        ::close(out_pipe[0]);
        ::close(out_pipe[1]);
        if(!work_dir.empty()) {
            (void)::chdir(work_dir.c_str());
        }
        std::vector<char*> argv;
        argv.push_back(const_cast<char*>(manifest.executable_path.c_str()));
        if(manifest.is_mozilla) {
            argv.push_back(const_cast<char*>(manifest.manifest_path.c_str()));
            argv.push_back(const_cast<char*>(extension_id.c_str()));
        } else {
            argv.push_back(const_cast<char*>(chrome_origin.c_str()));
        }
        argv.push_back(nullptr);
        ::execv(manifest.executable_path.c_str(), argv.data());
        ::_exit(127);
    }

    ::close(in_pipe[0]);
    ::close(out_pipe[1]);
    return SpawnedHost{in_pipe[1], out_pipe[0], pid};
}
#endif

} // namespace

RuntimeImpl::~RuntimeImpl()
{
    close_all_native_ports();
}

void
RuntimeImpl::close_native_port(const std::shared_ptr<NativePort>& port, bool join_thread)
{
    if(!port) return;
    port->closed.store(true);
#if !defined(_WIN32)
    {
        std::lock_guard<std::mutex> lock(port->write_mutex);
        if(port->stdin_fd >= 0) {
            ::close(port->stdin_fd);
            port->stdin_fd = -1;
        }
    }
    const int64_t child_pid = port->pid.load();
    if(child_pid > 0) {
        ::kill(static_cast<pid_t>(child_pid), SIGTERM);
    }
#endif
    if(port->reader_thread.joinable()) {
        if(join_thread && std::this_thread::get_id() != port->reader_thread.get_id()) {
            port->reader_thread.join();
        } else {
            port->reader_thread.detach();
        }
    }
#if !defined(_WIN32)
    const int remaining_out = port->stdout_fd.exchange(-1);
    if(remaining_out >= 0) {
        ::close(remaining_out);
    }
    const int64_t remaining_pid = port->pid.exchange(-1);
    if(remaining_pid > 0) {
        int status = 0;
        ::waitpid(static_cast<pid_t>(remaining_pid), &status, WNOHANG);
    }
#endif
}

void
RuntimeImpl::close_all_native_ports()
{
    auto ports = std::move(m_native_ports);
    m_native_ports.clear();
    for(auto& [socket, port] : ports) {
        close_native_port(port, true);
    }
}

void
RuntimeImpl::set_profile_world(
    std::weak_ptr<orion::bridge::ProfileWorld> profile_world)
{
    m_profile_world = profile_world;
}

void
RuntimeImpl::setUninstallURL(v2::Promise<void> promise, const std::string*)
{
    // Orion does not currently run an extension-provided URL on uninstall,
    // but accepting the registration preserves the WebExtension API contract.
    promise.resolve();
}

void
RuntimeImpl::reload(v2::Promise<void> promise)
{
    reload_extension(m_profile_world, std::move(promise));
}

void
RuntimeImpl::getPlatformInfo(v2::Promise<v2::PlatformInfo> promise)
{
    v2::PlatformInfoStorage info;
#if defined(_WIN32)
    info.os = "win";
#elif defined(__APPLE__)
    info.os = "mac";
#elif defined(__OpenBSD__)
    info.os = "openbsd";
#else
    info.os = "linux";
#endif

#if defined(__aarch64__) || defined(_M_ARM64)
    info.arch = "arm64";
    info.nacl_arch = "arm";
#elif defined(__arm__) || defined(_M_ARM)
    info.arch = "arm";
    info.nacl_arch = "arm";
#elif defined(__x86_64__) || defined(_M_X64)
    info.arch = "x86-64";
    info.nacl_arch = "x86-64";
#elif defined(__i386__) || defined(_M_IX86)
    info.arch = "x86-32";
    info.nacl_arch = "x86-32";
#elif defined(__riscv) && (__riscv_xlen == 64)
    info.arch = "riscv64";
#else
    info.arch = "x86-64";
    info.nacl_arch = "x86-64";
#endif

    promise.resolve(v2::from_storage(info));
}

void
RuntimeImpl::getBrowserInfo(v2::Promise<v2::BrowserInfo> promise)
{
    v2::BrowserInfoStorage info;
    info.name = "Orion";
    info.vendor = "Kagi";
#ifdef APPLICATION_VERSION
    info.version = APPLICATION_VERSION;
#else
    info.version = "1.0.0";
#endif
    info.buildID = "";
    promise.resolve(v2::from_storage(info));
}

void
RuntimeImpl::send_message_to_tab(
    v2::Promise<rfl::Generic> promise,
    int tab_id,
    const rfl::Generic& message)
{
    const std::string extension_id = promise.extension_id();
    if(!has_extension(extension_id)) {
        promise.reject("No extension with id " + extension_id);
        return;
    }

    auto webview = promise.webview().lock();
    if(!webview) {
        promise.reject("Web view is unavailable");
        return;
    }

    v2::RuntimeInternalMessageSenderStorage sender = sender_for(extension_id, *webview);
    sender.requestId = extension_id + ":" + std::to_string(m_next_request_id++);

    auto matches_target_tab = [tab_id, source = webview, source_world = promise.script_world()](
                                  orion::bridge::WebViewBridge& candidate,
                                  const auto& registration) {
        if(&candidate == source.get() && registration.script_world == source_world) {
            return false;
        }
        const std::optional<int64_t> candidate_tab_id = candidate.web_view_tab_id();
        return candidate_tab_id && *candidate_tab_id == tab_id;
    };

    const size_t listener_count = __onMessage.count_extension_if(extension_id, matches_target_tab);
    if(listener_count == 0) {
        promise.reject("Could not establish connection. Receiving end does not exist.");
        return;
    }

    m_pending_messages.emplace(sender.requestId.value(), PendingMessage {promise, listener_count, extension_id});
    const v2::RuntimeInternalMessageSender sender_view = v2::from_storage(sender);
    __onMessage.notify_extension_if(extension_id, matches_target_tab, message, sender_view);
}

detached_task
RuntimeImpl::reload_extension(
    std::weak_ptr<orion::bridge::ProfileWorld> profile_world,
    v2::Promise<void> promise)
{
    auto world = profile_world.lock();
    if(!world) co_return;
    auto* api = &world->core_api();

    const orion::ExtensionId extension_id(promise.extension_id());
    world.reset();
    const auto clear_error = co_await async(invoke(
        api,
        &orion::CoreApi::extension_session_storage_clear), extension_id);
    world = profile_world.lock();
    auto* runtime = world
        ? static_cast<WebExtensionsRuntimeImpl*>(world->runtime())
        : nullptr;
    if(!runtime) co_return;
    if (clear_error) {
        promise.reject(clear_error.message());
        co_return;
    }

    const auto reload_error = co_await runtime->reload_extension(extension_id);
    if (reload_error) {
        promise.reject(reload_error.message());
        co_return;
    }
    promise.resolve();
}

std::string
RuntimeImpl::script_source_for_extension(WebExtension* extension)
{
    std::optional<WebExtensionResourceData> manifest_data = extension->resources().data_for_path("manifest.json");
    std::string manifest = "{}";
    if(manifest_data) {
        std::string candidate = strip_utf8_bom(std::string_view(
            reinterpret_cast<const char*>(manifest_data->data),
            manifest_data->datalen));
        if(rfl::json::read<rfl::Generic>(candidate)) {
            manifest = std::move(candidate);
        }
    }
    const std::string id = extension->extension_id().value;
    const std::string scheme = extension->resources().scheme();
    const std::string manifest_json_literal = rfl::json::write(manifest);
    std::stringstream ss;
    ss << R"v2runtime(
(function(){
    const implementations = window.__webextensions_v2_implementations__ =
        window.__webextensions_v2_implementations__ || {};

    function consume(operation) {
        if(operation && typeof operation.then === "function") {
            operation.catch((error) => console.error("WebExtensions v2: Runtime operation failed", error));
        }
    }

    function publicSender(sender) {
        if(!sender) return undefined;
        return {id: sender.id, url: sender.url, origin: sender.origin};
    }

    function wrapPortListener(port, target, disconnect, afterDispatch = undefined) {
        const entries = [];
        const wrapped = (sender, message) => {
            if(!sender || sender.socket !== port.__socket) return;
            const arguments = disconnect ? [port] : [message, port];
            try {
                for(const entry of entries.slice()) {
                    entry.callback(...arguments);
                }
            } finally {
                if(afterDispatch !== undefined) afterDispatch();
            }
        };

        // Register before runtime.connect is sent to native code. JavaScript
        // event-loop ordering gives the caller a chance to attach public Port
        // listeners before a peer response can be dispatched.
        target.addListener(wrapped);

        const event = {
            addListener(callback) {
                if(entries.some((entry) => entry.callback === callback)) return;
                entries.push({callback});
            },
            removeListener(callback) {
                const index = entries.findIndex((entry) => entry.callback === callback);
                if(index === -1) return;
                entries.splice(index, 1);
            },
            hasListener(callback) {
                return entries.some((entry) => entry.callback === callback);
            },
            hasListeners() {
                return entries.length !== 0;
            }
        };
        return {
            event,
            dispatch: wrapped,
            dispose() { target.removeListener(wrapped); }
        };
    }

    function createPort(context, socket = crypto.randomUUID(), name = "", sender = undefined) {
        const port = {
            __socket: socket,
            name,
            sender,
            disconnect() {
                consume(context.invokeNative("__portDisconnect", {socket}));
            },
            postMessage(message) {
                consume(context.invokeNative("__portPostMessage", {socket, message}));
            }
        };
        let disconnectListener;
        let messageListener;
        const dispose = () => {
            disconnectListener.dispose();
            messageListener.dispose();
        };
        disconnectListener = wrapPortListener(
            port, context.internal.__portOnDisconnect, true, dispose);
        messageListener = wrapPortListener(
            port, context.internal.__portOnMessage, false);
        port.onDisconnect = disconnectListener.event;
        port.onMessage = messageListener.event;
        if(sender !== undefined) {
            consume(context.invokeNative("__portTakePendingMessages", {socket}).then((messages) => {
                if(!Array.isArray(messages)) return;
                for(const message of messages) {
                    messageListener.dispatch({socket}, message);
                }
            }));
        }
        return port;
    }

    function wrapConnectEvent(context, target, replayExternal = undefined) {
        const entries = [];
        const connectedSockets = new Set();
        let replayStarted = false;
        const wrapped = (sender) => {
            if(!sender || entries.length === 0 || connectedSockets.has(sender.socket)) return;
            const port = createPort(
                context,
                sender.socket,
                sender.name || "",
                publicSender(sender));
            connectedSockets.add(sender.socket);
            for(const entry of entries.slice()) {
                entry.callback(port);
            }
        };

        // Native state is the sole startup buffer. If a foreground page
        // connects before the emulated service worker installs onConnect,
        // replay the still-live native ports when its first listener appears.
        target.addListener(wrapped);
        context.internal.__portOnDisconnect.addListener((sender) => {
            if(!sender) return;
            connectedSockets.delete(sender.socket);
        });

        return {
            addListener(callback) {
                if(entries.some((entry) => entry.callback === callback)) return;
                entries.push({callback});
                if(!replayStarted && replayExternal !== undefined) {
                    replayStarted = true;
                    consume(context.invokeNative("__portReplayConnections", {
                        external: replayExternal
                    }).then((senders) => {
                        if(entries.length === 0) {
                            replayStarted = false;
                            return;
                        }
                        if(!Array.isArray(senders)) return;
                        for(const sender of senders) wrapped(sender);
                    }));
                }
            },
            removeListener(callback) {
                const index = entries.findIndex((entry) => entry.callback === callback);
                if(index === -1) return;
                entries.splice(index, 1);
            },
            hasListener(callback) {
                return entries.some((entry) => entry.callback === callback);
            },
            hasListeners() {
                return entries.length !== 0;
            }
        };
    }

    function wrapMessageEvent(context, target) {
        const entries = [];
        return {
            addListener(callback) {
                if(entries.some((entry) => entry.callback === callback)) return;
                const wrapped = (message, sender) => {
                    let completed = false;
                    const complete = (responded, response, error) => {
                        if(completed) return;
                        completed = true;
                        const args = {requestId: sender.requestId, responded};
                        if(response !== undefined) args.response = response;
                        if(error) args.error = error;
                        consume(context.invokeNative("__sendMessageResponse", args));
                    };
                    const sendResponse = (response) => complete(true, response);
                    let result;
                    try {
                        result = callback(message, publicSender(sender), sendResponse);
                    } catch(error) {
                        complete(false, undefined, error && error.message
                            ? error.message : String(error));
                        return;
                    }
                    if(completed) return;
                    if(result && typeof result.then === "function") {
                        result.then(
                            (response) => complete(true, response),
                            (error) => complete(false, undefined, error && error.message
                                ? error.message : String(error)));
                    } else if(result !== true) {
                        complete(false);
                    }
                };
                entries.push({callback, wrapped});
                target.addListener(wrapped);
            },
            removeListener(callback) {
                const index = entries.findIndex((entry) => entry.callback === callback);
                if(index === -1) return;
                target.removeListener(entries[index].wrapped);
                entries.splice(index, 1);
            },
            hasListener(callback) {
                return entries.some((entry) => entry.callback === callback);
            },
            hasListeners() {
                return entries.length !== 0;
            }
        };
    }

    const emptyEvent = {
        addListener() {},
        removeListener() {},
        hasListener() { return false; },
        hasListeners() { return false; }
    };

    implementations["Runtime.id"] = () => )v2runtime" << rfl::json::write(id) << R"v2runtime(;
    implementations["Runtime.lastError"] = () =>
        window.__bridge_v2__ ? window.__bridge_v2__.lastError : null;
    const __manifestJson = )v2runtime" << manifest_json_literal << R"v2runtime(;
    implementations["Runtime.getManifest"] = () => JSON.parse(__manifestJson);
    implementations["Runtime.getVersion"] = () => {
        const manifest = implementations["Runtime.getManifest"]();
        return manifest && typeof manifest.version === "string" ? manifest.version : "";
    };
    const __extensionBaseURL = )v2runtime" << rfl::json::write(scheme + "://" + id + "/") << R"v2runtime(;
    implementations["Runtime.getURL"] = (context) => {
        const rawPath = String(context.args.path || "").replace(/^\/+/, "");
        return __extensionBaseURL + rawPath;
    };
    implementations["Runtime.getFrameId"] = () => 0;

    implementations["Runtime.connect"] = (context) => {
        const socket = crypto.randomUUID();
        const connectInfo = context.args.connectInfo || {};
        const port = createPort(context, socket, connectInfo.name || "");
        if(context.args.extensionId === undefined) {
            consume(context.invokeNative("__portConnect", {socket, connectInfo}));
        } else {
            consume(context.invokeNative("__portConnectExternal", {
                socket,
                extensionId: context.args.extensionId,
                connectInfo
            }));
        }
        return port;
    };

    implementations["Runtime.connectNative"] = (context) => {
        const socket = crypto.randomUUID();
        const port = createPort(context, socket, context.args.application || "");
        consume(context.invokeNative("__portConnectNative", {
            socket,
            application: context.args.application
        }));
        return port;
    };

    implementations["Runtime.sendMessage"] = (context) => {
        if(context.args.extensionId === undefined) {
            return context.invokeNative("__sendMessageLocal", {
                message: context.args.message,
                options: context.args.options || {}
            });
        }
        return context.invokeNative("__sendMessageExternal", {
            extensionId: context.args.extensionId,
            message: context.args.message,
            options: context.args.options || {}
        });
    };

    implementations["Runtime.sendNativeMessage"] = (context) =>
        context.invokeNative("__sendNativeMessage", {
            application: context.args.application,
            message: context.args.message
        });

    implementations["Runtime.requestUpdateCheck"] = (context) =>
        context.invokeNative("requestUpdateCheck").then((result) => [
            result.status,
            result.version === undefined ? undefined : {version: result.version}
        ]);

    implementations["Runtime.events"] = (context) => {
        switch(context.id) {
        case "onConnect":
            return wrapConnectEvent(context, context.internal.__onConnect, false);
        case "onConnectExternal":
            return wrapConnectEvent(context, context.internal.__onConnectExternal, true);
        case "onUserScriptConnect":
            return wrapConnectEvent(context, context.internal.__onUserScriptConnect);
        case "onMessage":
            return wrapMessageEvent(context, context.internal.__onMessage);
        case "onMessageExternal":
            return wrapMessageEvent(context, context.internal.__onMessageExternal);
        case "onUserScriptMessage":
            return wrapMessageEvent(context, context.internal.__onUserScriptMessage);
        default:
            return emptyEvent;
        }
    };
})();
)v2runtime";
    return ss.str();
}

void
RuntimeImpl::__sendMessageLocal(
    v2::Promise<rfl::Generic> promise, const rfl::Generic& message,
    const v2::SendMessageOptions* options)
{
    const std::string extension_id = promise.extension_id();
    __sendMessageExternal(promise, extension_id, message, options);
}

void
RuntimeImpl::__sendMessageExternal(
    v2::Promise<rfl::Generic> promise, const std::string& extension_id,
    const rfl::Generic& message, const v2::SendMessageOptions*)
{
    const std::string source_extension_id = promise.extension_id();
    const std::string target = extension_id.empty() ? source_extension_id : extension_id;
    if(!has_extension(target)) {
        promise.reject("No extension with id " + target);
        return;
    }

    auto webview = promise.webview().lock();
    if(!webview) {
        promise.reject("Web view is unavailable");
        return;
    }
    v2::RuntimeInternalMessageSenderStorage sender = sender_for(source_extension_id, *webview);
    sender.requestId = source_extension_id + ":" + std::to_string(m_next_request_id++);
    auto is_not_source_context = [source = webview, source_world = promise.script_world()](
                                     auto& candidate, const auto& registration) {
        return &candidate != source.get() || registration.script_world != source_world;
    };
    auto& listeners = target == source_extension_id ? __onMessage : __onMessageExternal;
    const size_t listener_count = listeners.count_extension_if(target, is_not_source_context);
    if(listener_count == 0) {
        promise.resolve();
        return;
    }

    m_pending_messages.emplace(sender.requestId.value(), PendingMessage {promise, listener_count, target});
    const v2::RuntimeInternalMessageSender sender_view = v2::from_storage(sender);
    listeners.notify_extension_if(target, is_not_source_context, message, sender_view);
}

void
RuntimeImpl::__sendMessageResponse(
    v2::Promise<void> promise, const std::string& request_id, const bool& responded,
    const rfl::Generic* response, const std::string* error)
{
    if(request_id.empty()) {
        promise.reject("Missing runtime message request id");
        return;
    }

    auto it = m_pending_messages.find(request_id);
    if(it == m_pending_messages.end()) {
        promise.resolve();
        return;
    }

    PendingMessage& pending = it->second;
    if(promise.extension_id() != pending.target_extension_id) {
        promise.reject("Runtime message response came from the wrong extension");
        return;
    }
    if(error && !error->empty()) {
        pending.promise.reject(*error);
        m_pending_messages.erase(it);
    } else if(responded) {
        if(response) {
            pending.promise.resolve(*response);
        } else {
            pending.promise.resolve();
        }
        m_pending_messages.erase(it);
    } else if(--pending.remaining_listeners == 0) {
        pending.promise.resolve();
        m_pending_messages.erase(it);
    }
    promise.resolve();
}

void
RuntimeImpl::__sendNativeMessage(
    v2::Promise<rfl::Generic> promise, const std::string& application,
    const rfl::Generic& message)
{
    // Preserve Safari-Bitwarden local clipboard fallback when the message is a
    // clipboard command; all other messages (including Bitwarden desktop
    // biometric unlock, 1Password, KeePassXC-Browser, etc.) route through the
    // standard Linux Native Messaging Host protocol.
    if(application == "com.bitwarden.desktop") {
        if(const auto* object = std::get_if<rfl::Generic::Object>(&message.get())) {
            if(const auto* command_val = find_json_prop(*object, "command")) {
                if(const auto* command = std::get_if<std::string>(&command_val->get())) {
                    if(*command == "copyToClipboard") {
                        auto profile_world = m_profile_world.lock();
                        const auto* data_val = find_json_prop(*object, "data");
                        const auto* text = data_val ? std::get_if<std::string>(&data_val->get()) : nullptr;
                        if(!text) {
                            promise.reject("Invalid clipboard text");
                            return;
                        }
                        auto bridge = profile_world ? profile_world->clipboard_bridge().lock() : nullptr;
                        const auto error = bridge
                            ? bridge->write_from_core(*text)
                            : std::optional<std::string>("clipboard is unavailable");
                        if(error) promise.reject(*error);
                        else promise.resolve();
                        return;
                    }
                    if(*command == "readFromClipboard") {
                        auto profile_world = m_profile_world.lock();
                        auto bridge = profile_world ? profile_world->clipboard_bridge().lock() : nullptr;
                        if(!bridge) {
                            promise.reject("clipboard is unavailable");
                        } else {
                            bridge->read_from_core(
                                [promise](std::optional<std::string> text, std::optional<std::string> error) mutable {
                                    if(error) promise.reject(*error);
                                    else promise.resolve(rfl::Generic(text.value_or("")));
                                });
                        }
                        return;
                    }
                }
            }
        }
    }

#if defined(_WIN32)
    promise.reject("Native messaging is not supported on this platform");
    return;
#else
    std::string error;
    auto manifest = find_native_host_manifest(application, error);
    if(!manifest) {
        promise.reject(error);
        return;
    }

    const std::string extension_id = promise.extension_id();
    const std::string payload_json = rfl::json::write(message);
    std::thread([manifest = std::move(*manifest), extension_id, payload_json, promise]() mutable {
        std::string spawn_error;
        auto host = spawn_native_host(manifest, extension_id, spawn_error);
        if(!host) {
            orion::dispatch(orion::on_main_thread(), [promise, spawn_error]() mutable {
                promise.reject(spawn_error);
            }, "native-messaging-spawn-error");
            return;
        }

        const bool wrote = write_native_message(host->stdin_fd, payload_json);
        ::close(host->stdin_fd);
        host->stdin_fd = -1;

        std::optional<std::string> reply_json;
        if(wrote) {
            reply_json = read_native_message(host->stdout_fd);
        }
        ::close(host->stdout_fd);
        host->stdout_fd = -1;

        int status = 0;
        ::waitpid(host->pid, &status, 0);

        orion::dispatch(orion::on_main_thread(), [promise, wrote, reply_json = std::move(reply_json)]() mutable {
            if(!wrote) {
                promise.reject("Failed to write message to native messaging host");
                return;
            }
            if(!reply_json) {
                promise.reject("Native host has exited.");
                return;
            }
            auto parsed = rfl::json::read<rfl::Generic>(*reply_json);
            if(!parsed) {
                promise.reject("Native messaging host returned invalid JSON");
                return;
            }
            promise.resolve(*parsed);
        }, "native-messaging-reply");
    }).detach();
#endif
}

void
RuntimeImpl::__portConnect(
    v2::Promise<void> promise, const std::string& socket, const v2::ConnectInfo* connect_info)
{
    const std::string extension_id = promise.extension_id();
    __portConnectExternal(promise, socket, extension_id, connect_info);
}

void
RuntimeImpl::__portConnectExternal(
    v2::Promise<void> promise, const std::string& socket, const std::string& extension_id,
    const v2::ConnectInfo* connect_info)
{
    if(socket.empty()) {
        promise.reject("runtime.connect requires a socket id");
        return;
    }
    const std::string source_extension_id = promise.extension_id();
    const std::string target = extension_id.empty() ? source_extension_id : extension_id;
    if(!has_extension(target)) {
        promise.reject("No extension with id " + target);
        return;
    }
    if(m_ports.contains(socket)) {
        promise.reject("Port socket is already connected");
        return;
    }

    auto webview = promise.webview().lock();
    if(!webview) {
        promise.reject("Web view is unavailable");
        return;
    }
    v2::RuntimeInternalMessageSenderStorage sender = sender_for(source_extension_id, *webview);
    sender.socket = socket;
    sender.name = connect_info && connect_info->name ? *connect_info->name : "";
    auto [port_it, inserted] = m_ports.emplace(
        socket,
        PortConnection {
            source_extension_id,
            target,
            webview->weak_from_this(),
            promise.script_world(),
            std::move(sender),
            {},
        });
    if(!inserted) {
        promise.reject("Port socket is already connected");
        return;
    }

    const v2::RuntimeInternalMessageSender sender_view = v2::from_storage(port_it->second.sender);
    auto is_not_source_context = [source = webview, source_world = promise.script_world()](
                                     auto& candidate, const auto& registration) {
        return &candidate != source.get() || registration.script_world != source_world;
    };
    if(target == source_extension_id) {
        __onConnect.notify_extension_if(target, is_not_source_context, sender_view);
    } else {
        __onConnectExternal.notify_extension_if(target, is_not_source_context, sender_view);
    }
    promise.resolve();
}

void
RuntimeImpl::__portConnectNative(
    v2::Promise<void> promise, const std::string& socket, const std::string& application)
{
    if(socket.empty()) {
        promise.reject("runtime.connectNative requires a socket id");
        return;
    }
    if(m_native_ports.contains(socket) || m_ports.contains(socket)) {
        promise.reject("Native port socket is already connected");
        return;
    }

#if defined(_WIN32)
    promise.reject("runtime.connectNative is not supported on this platform");
    return;
#else
    const std::string extension_id = promise.extension_id();
    std::string error;
    auto manifest = find_native_host_manifest(application, error);
    if(!manifest) {
        v2::RuntimeInternalMessageSenderStorage sender;
        sender.socket = socket;
        __portOnDisconnect.notify_extension(extension_id, v2::from_storage(sender));
        promise.reject(error);
        return;
    }

    auto host = spawn_native_host(*manifest, extension_id, error);
    if(!host) {
        v2::RuntimeInternalMessageSenderStorage sender;
        sender.socket = socket;
        __portOnDisconnect.notify_extension(extension_id, v2::from_storage(sender));
        promise.reject(error);
        return;
    }

    auto port = std::make_shared<NativePort>();
    port->socket = socket;
    port->extension_id = extension_id;
    port->application = application;
    port->stdin_fd = host->stdin_fd;
    port->stdout_fd.store(host->stdout_fd);
    port->pid.store(static_cast<int64_t>(host->pid));

    m_native_ports.emplace(socket, port);

    const std::weak_ptr<orion::bridge::ProfileWorld> profile_world = m_profile_world;
    const int stdout_fd = host->stdout_fd;
    port->reader_thread = std::thread([profile_world, port, stdout_fd]() {
        while(!port->closed.load()) {
            auto msg_json = read_native_message(stdout_fd);
            if(!msg_json) {
                break;
            }
            auto parsed = rfl::json::read<rfl::Generic>(*msg_json);
            if(!parsed) {
                continue;
            }
            orion::dispatch(
                orion::on_main_thread(),
                [profile_world, socket = port->socket, ext_id = port->extension_id, msg = std::move(*parsed)]() {
                    auto world = profile_world.lock();
                    auto* runtime = world
                        ? static_cast<WebExtensionsRuntimeImpl*>(world->runtime())
                        : nullptr;
                    if(!runtime) return;
                    auto* rt = static_cast<RuntimeImpl*>(runtime);
                    if(!rt->m_native_ports.contains(socket)) return;
                    v2::RuntimeInternalMessageSenderStorage sender;
                    sender.socket = socket;
                    rt->__portOnMessage.notify_extension(ext_id, v2::from_storage(sender), msg);
                },
                "native-port-message");
        }

        const bool was_closed = port->closed.exchange(true);
        const int out_fd = port->stdout_fd.exchange(-1);
        if(out_fd >= 0) {
            ::close(out_fd);
        }
        const int64_t child_pid = port->pid.exchange(-1);
        if(child_pid > 0) {
            int status = 0;
            ::waitpid(static_cast<pid_t>(child_pid), &status, 0);
        }
        if(!was_closed) {
            orion::dispatch(
                orion::on_main_thread(),
                [profile_world, socket = port->socket, ext_id = port->extension_id]() {
                    auto world = profile_world.lock();
                    auto* runtime = world
                        ? static_cast<WebExtensionsRuntimeImpl*>(world->runtime())
                        : nullptr;
                    if(!runtime) return;
                    auto* rt = static_cast<RuntimeImpl*>(runtime);
                    auto it = rt->m_native_ports.find(socket);
                    if(it != rt->m_native_ports.end()) {
                        auto p = it->second;
                        rt->m_native_ports.erase(it);
                        rt->close_native_port(p, true);
                    }
                    v2::RuntimeInternalMessageSenderStorage sender;
                    sender.socket = socket;
                    rt->__portOnDisconnect.notify_extension(ext_id, v2::from_storage(sender));
                },
                "native-port-disconnect");
        }
    });

    promise.resolve();
#endif
}

void
RuntimeImpl::__portReplayConnections(
    v2::Promise<std::vector<v2::RuntimeInternalMessageSender>> promise, const bool& external)
{
    const std::string& extension_id = promise.extension_id();
    auto webview = promise.webview().lock();
    if(!webview) {
        promise.resolve({});
        return;
    }
    std::vector<v2::RuntimeInternalMessageSender> connections;
    for(const auto& [socket, connection] : m_ports) {
        const bool is_external = connection.source_extension_id != connection.target_extension_id;
        if(connection.target_extension_id != extension_id
            || (connection.source_webview.lock() == webview
                && connection.source_script_world == promise.script_world())
            || is_external != external) {
            continue;
        }
        connections.push_back(v2::from_storage(connection.sender));
    }
    promise.resolve(connections);
}

void
RuntimeImpl::__portTakePendingMessages(
    v2::Promise<std::vector<rfl::Generic>> promise, const std::string& socket)
{
    auto it = m_ports.find(socket);
    if(it == m_ports.end()) {
        promise.resolve({});
        return;
    }

    PortConnection& connection = it->second;
    auto webview = promise.webview().lock();
    if(!webview) {
        promise.reject("Web view is unavailable");
        return;
    }
    if(connection.target_extension_id != promise.extension_id()
        || (connection.source_webview.lock() == webview
            && connection.source_script_world == promise.script_world())) {
        promise.reject("Port does not belong to this receiving context");
        return;
    }

    std::vector<rfl::Generic> messages = std::move(connection.pending_messages);
    connection.pending_messages.clear();
    promise.resolve(messages);
}

void
RuntimeImpl::__portDisconnect(v2::Promise<void> promise, const std::string& socket)
{
    auto native_it = m_native_ports.find(socket);
    if(native_it != m_native_ports.end()) {
        auto port = native_it->second;
        if(promise.extension_id() != port->extension_id) {
            promise.reject("Port does not belong to this extension");
            return;
        }
        m_native_ports.erase(native_it);
        close_native_port(port, false);
        v2::RuntimeInternalMessageSenderStorage sender;
        sender.socket = socket;
        __portOnDisconnect.notify_extension(port->extension_id, v2::from_storage(sender));
        promise.resolve();
        return;
    }

    auto it = m_ports.find(socket);
    if(it == m_ports.end()) {
        promise.resolve();
        return;
    }

    const PortConnection connection = it->second;
    const std::string& extension_id = promise.extension_id();
    if(extension_id != connection.source_extension_id && extension_id != connection.target_extension_id) {
        promise.reject("Port does not belong to this extension");
        return;
    }
    m_ports.erase(it);

    v2::RuntimeInternalMessageSenderStorage sender;
    sender.socket = socket;
    const v2::RuntimeInternalMessageSender sender_view = v2::from_storage(sender);
    __portOnDisconnect.notify_extension(connection.source_extension_id, sender_view);
    if(connection.target_extension_id != connection.source_extension_id) {
        __portOnDisconnect.notify_extension(connection.target_extension_id, sender_view);
    }
    promise.resolve();
}

void
RuntimeImpl::__portPostMessage(
    v2::Promise<void> promise, const std::string& socket, const rfl::Generic& message)
{
    auto native_it = m_native_ports.find(socket);
    if(native_it != m_native_ports.end()) {
        auto port = native_it->second;
        if(promise.extension_id() != port->extension_id) {
            promise.reject("Port does not belong to this extension");
            return;
        }
#if defined(_WIN32)
        promise.reject("Native messaging is not supported on this platform");
        return;
#else
        const std::string payload = rfl::json::write(message);
        bool ok = false;
        {
            std::lock_guard<std::mutex> lock(port->write_mutex);
            if(!port->closed.load() && port->stdin_fd >= 0) {
                ok = write_native_message(port->stdin_fd, payload);
            }
        }
        if(!ok) {
            m_native_ports.erase(native_it);
            close_native_port(port, false);
            v2::RuntimeInternalMessageSenderStorage sender;
            sender.socket = socket;
            __portOnDisconnect.notify_extension(port->extension_id, v2::from_storage(sender));
            promise.reject("Attempting to use a disconnected native messaging port");
            return;
        }
        promise.resolve();
        return;
#endif
    }

    auto it = m_ports.find(socket);
    if(it == m_ports.end()) {
        promise.reject("Attempting to use a disconnected port object");
        return;
    }
    PortConnection& connection = it->second;
    const std::string& extension_id = promise.extension_id();
    if(extension_id != connection.source_extension_id && extension_id != connection.target_extension_id) {
        promise.reject("Port does not belong to this extension");
        return;
    }

    v2::RuntimeInternalMessageSenderStorage sender;
    sender.socket = socket;
    const v2::RuntimeInternalMessageSender sender_view = v2::from_storage(sender);
    auto webview = promise.webview().lock();
    if(!webview) {
        promise.reject("Web view is unavailable");
        return;
    }
    auto is_not_source_context = [source = webview, source_world = promise.script_world()](
                                     auto& candidate, const auto& registration) {
        return &candidate != source.get() || registration.script_world != source_world;
    };
    size_t notified = __portOnMessage.notify_extension_if(
        connection.source_extension_id, is_not_source_context, sender_view, message);
    if(connection.target_extension_id != connection.source_extension_id) {
        notified += __portOnMessage.notify_extension_if(
            connection.target_extension_id, is_not_source_context, sender_view, message);
    }
    if(notified == 0) {
        connection.pending_messages.push_back(message);
    }
    promise.resolve();
}

bool
RuntimeImpl::has_extension(const std::string& extension_id) const
{
    auto profile_world = m_profile_world.lock();
    if(!profile_world) return false;
    auto* runtime = profile_world->runtime();
    if(!runtime) return false;
    for(const auto& weak_extension : runtime->get_extensions().value_or(WebExtensionList())) {
        auto extension = weak_extension.lock();
        if(extension && extension->extension_id().value == extension_id) {
            return true;
        }
    }
    return false;
}

v2::RuntimeInternalMessageSenderStorage
RuntimeImpl::sender_for(
    const std::string& extension_id,
    orion::bridge::WebViewBridge& webview_bridge) const
{
    v2::RuntimeInternalMessageSenderStorage sender;
    sender.id = extension_id;
    if(!m_profile_world.expired()) {
        sender.url = webview_bridge.web_view_uri();
        const orion::Uri uri = orion::Uri::parse_strict(sender.url->c_str());
        if(!uri.scheme().empty() && !uri.authority().empty()) {
            sender.origin = uri.scheme() + "://" + uri.authority();
        }
    }
    return sender;
}

} // namespace WebExtensions
