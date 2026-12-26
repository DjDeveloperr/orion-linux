#pragma once

#include <cstddef>
#include <cstdint>

namespace cirrus::gtk_egl_compat {

using EglInt = int32_t;
using EglBoolean = unsigned int;
using EglChooseConfigFn = EglBoolean (*)(
    void* display,
    const EglInt* attrib_list,
    void** configs,
    EglInt config_size,
    EglInt* num_config);

inline constexpr EglInt kEglNone = 0x3038;
inline constexpr EglInt kEglRenderableType = 0x3040;
inline constexpr EglInt kEglOpenglEs2Bit = 0x0004;
inline constexpr EglInt kEglOpenglBit = 0x0008;

// GTK < 4.24 (e.g. Fedora 44 GTK 4.22.5) omits EGL_RENDERABLE_TYPE in
// gdk_display_create_egl_config(), causing EGL 1.5 to default to
// EGL_OPENGL_ES_BIT (GLES 1.1). Mesa Zink and >8bpc configs strip GLES 1.1,
// making eglChooseConfig return 0 configs and disabling WebKitGTK HW accel.
bool should_install_for_gtk_version(unsigned int major, unsigned int minor) noexcept;

// Returns true if attrib_list already specifies EGL_RENDERABLE_TYPE.
bool attrib_list_has_renderable_type(const EglInt* attrib_list, std::size_t max_pairs = 64) noexcept;

// Copies attrib_list into out (capacity out_capacity ints) and appends
// {EGL_RENDERABLE_TYPE, renderable_bit, EGL_NONE}. Returns false on overflow
// or malformed input.
bool append_renderable_type(
    const EglInt* attrib_list,
    EglInt* out,
    std::size_t out_capacity,
    EglInt renderable_bit) noexcept;

// Installs the compat wrapper on an arbitrary epoxy_eglChooseConfig function-pointer
// slot (also used directly by unit tests). Handles libepoxy's lazy self-rewriting
// resolver thunk cleanly.
bool install_on_slot(EglChooseConfigFn* slot) noexcept;

// Resets installed slot state (for unit tests).
void uninstall_for_tests() noexcept;

// Installs the shim on libepoxy's global epoxy_eglChooseConfig pointer when
// running under GTK 4.<24 (no-op on GTK 4.24+ or if CIRRUS_DISABLE_GTK_EGL_COMPAT=1).
bool install_if_needed(unsigned int gtk_major, unsigned int gtk_minor) noexcept;

} // namespace cirrus::gtk_egl_compat
