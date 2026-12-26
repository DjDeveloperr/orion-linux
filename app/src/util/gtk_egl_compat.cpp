#include "util/gtk_egl_compat.h"

#include <cstdlib>
#include <cstring>
#include <dlfcn.h>
#include <mutex>

namespace cirrus::gtk_egl_compat {

namespace {

std::mutex g_compat_mutex;
EglChooseConfigFn* g_slot = nullptr;
EglChooseConfigFn g_real_fn = nullptr;

EglBoolean
compat_egl_choose_config(
    void* display,
    const EglInt* attrib_list,
    void** configs,
    EglInt config_size,
    EglInt* num_config)
{
    EglChooseConfigFn fn = nullptr;
    {
        std::lock_guard<std::mutex> lock(g_compat_mutex);
        fn = g_real_fn;
    }
    if (!fn) {
        return 0;
    }

    EglBoolean ok = fn(display, attrib_list, configs, config_size, num_config);

    // libepoxy's initial pointer is a lazy resolver thunk that overwrites *g_slot
    // with the resolved libEGL function on first invocation. Capture that resolved
    // pointer and keep our wrapper installed for subsequent calls.
    {
        std::lock_guard<std::mutex> lock(g_compat_mutex);
        if (g_slot && *g_slot != &compat_egl_choose_config && *g_slot != nullptr) {
            g_real_fn = *g_slot;
            *g_slot = &compat_egl_choose_config;
            fn = g_real_fn;
        }
    }

    if (ok && num_config && *num_config == 0 && attrib_list &&
        !attrib_list_has_renderable_type(attrib_list)) {
        EglInt patched[128];
        if (append_renderable_type(attrib_list, patched, 128, kEglOpenglEs2Bit)) {
            ok = fn(display, patched, configs, config_size, num_config);
        }
        if ((!ok || *num_config == 0) &&
            append_renderable_type(attrib_list, patched, 128, kEglOpenglBit)) {
            ok = fn(display, patched, configs, config_size, num_config);
        }
    }

    return ok;
}

} // namespace

bool
should_install_for_gtk_version(unsigned int major, unsigned int minor) noexcept
{
    return major == 4 && minor < 24;
}

bool
attrib_list_has_renderable_type(const EglInt* attrib_list, std::size_t max_pairs) noexcept
{
    if (!attrib_list) {
        return false;
    }
    for (std::size_t pair = 0; pair < max_pairs; ++pair) {
        const EglInt key = attrib_list[pair * 2];
        if (key == kEglNone) {
            return false;
        }
        if (key == kEglRenderableType) {
            return true;
        }
    }
    return false;
}

bool
append_renderable_type(
    const EglInt* attrib_list,
    EglInt* out,
    std::size_t out_capacity,
    EglInt renderable_bit) noexcept
{
    if (!attrib_list || !out || out_capacity < 3) {
        return false;
    }

    std::size_t idx = 0;
    while (true) {
        if (idx >= out_capacity) {
            return false;
        }
        const EglInt key = attrib_list[idx];
        if (key == kEglNone) {
            break;
        }
        if (idx + 4 >= out_capacity) {
            return false;
        }
        out[idx] = key;
        out[idx + 1] = attrib_list[idx + 1];
        idx += 2;
    }

    if (idx + 3 > out_capacity) {
        return false;
    }
    out[idx] = kEglRenderableType;
    out[idx + 1] = renderable_bit;
    out[idx + 2] = kEglNone;
    return true;
}

bool
install_on_slot(EglChooseConfigFn* slot) noexcept
{
    if (!slot || !*slot) {
        return false;
    }
    std::lock_guard<std::mutex> lock(g_compat_mutex);
    if (*slot == &compat_egl_choose_config) {
        return true;
    }
    g_slot = slot;
    g_real_fn = *slot;
    *slot = &compat_egl_choose_config;
    return true;
}

void
uninstall_for_tests() noexcept
{
    std::lock_guard<std::mutex> lock(g_compat_mutex);
    if (g_slot && g_real_fn) {
        *g_slot = g_real_fn;
    }
    g_slot = nullptr;
    g_real_fn = nullptr;
}

bool
install_if_needed(unsigned int gtk_major, unsigned int gtk_minor) noexcept
{
    if (!should_install_for_gtk_version(gtk_major, gtk_minor)) {
        return false;
    }
    if (const char* disabled = std::getenv("CIRRUS_DISABLE_GTK_EGL_COMPAT");
        disabled && std::strcmp(disabled, "1") == 0) {
        return false;
    }

    void* sym = dlsym(RTLD_DEFAULT, "epoxy_eglChooseConfig");
    if (!sym) {
        if (void* epoxy = dlopen("libepoxy.so.0", RTLD_LAZY | RTLD_NOLOAD)) {
            sym = dlsym(epoxy, "epoxy_eglChooseConfig");
            dlclose(epoxy);
        }
    }
    if (!sym) {
        return false;
    }

    return install_on_slot(reinterpret_cast<EglChooseConfigFn*>(sym));
}

} // namespace cirrus::gtk_egl_compat
