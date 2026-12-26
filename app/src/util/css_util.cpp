#include "app.h"

#include "css_util.h"

#include <core/settings.h>

#include <common/src/string_util.h>

namespace orion {
    
std::string
font_name_to_css_class_name(orion::settings::Font font)
{
    switch(font)
    {
        case orion::settings::Font::Merriweather:
        case orion::settings::Font::Charter:
        case orion::settings::Font::Gelasio:
        case orion::settings::Font::TeXGyrePagella:
        case orion::settings::Font::Ubuntu:
        case orion::settings::Font::Vollkorn:
        case orion::settings::Font::LiberationSerif:
            {
                std::string name = rfl::enum_to_string(font);
                std::string result{};
                result.reserve(name.size());
                for(unsigned char c : name)
                {
                    result.push_back(std::tolower(c));
                }
                return result;
            }
        case orion::settings::Font::NewYork:
            return "uiserif";
        case orion::settings::Font::Dyslexic:
            return "dyslectic";
        case orion::settings::Font::not_set:
        case orion::settings::Font::System:
            return "system";
    }
    return "system";
}

std::string
font_name_to_css_font_family(orion::settings::Font font)
{
    switch(font)
    {
        case orion::settings::Font::Merriweather:
        case orion::settings::Font::Charter:
        case orion::settings::Font::Gelasio:
        case orion::settings::Font::Ubuntu:
        case orion::settings::Font::Vollkorn:
            return rfl::enum_to_string(font);
        case orion::settings::Font::TeXGyrePagella:
            return "TeX Gyre Pagella";
        case orion::settings::Font::NewYork:
            return "ui-serif";
        case orion::settings::Font::LiberationSerif:
            return "Liberation Serif";
        case orion::settings::Font::Dyslexic:
            return "OpenDyslexic3";
        case orion::settings::Font::not_set:
        case orion::settings::Font::System:
            return "";
    }
    return "";
}

std::string
reader_mode_width_script(int64_t new_width)
{
    //orion::log_debug("%li", new_width);
    std::string script = std::format(R"(
        document.getElementById('article').style.maxWidth = '{}px';
        reader.layOutContent();
    )", new_width);
    return script;
}

bool
is_monochrome_theme(orion::settings::Theme theme)
{
    switch (theme) {
        case orion::settings::Theme::monochrome_black:
        case orion::settings::Theme::monochrome_graphite:
        case orion::settings::Theme::monochrome_ash:
        case orion::settings::Theme::monochrome_light:
            return true;
        default:
            return false;
    }
}

const char*
theme_css_class_name(orion::settings::Theme theme)
{
    switch (theme) {
        case orion::settings::Theme::monochrome_black:
            return "orion-theme-mono-black";
        case orion::settings::Theme::monochrome_graphite:
            return "orion-theme-mono-graphite";
        case orion::settings::Theme::monochrome_ash:
            return "orion-theme-mono-ash";
        case orion::settings::Theme::monochrome_light:
            return "orion-theme-mono-light";
        default:
            return "";
    }
}

std::string
tint_preset_to_hex(std::string_view tint_setting)
{
    if (tint_setting.empty() || tint_setting == "none") return "";
    if (tint_setting == "blue") return "#2648de";
    if (tint_setting == "purple") return "#871ad6";
    if (tint_setting == "pink") return "#e05bb2";
    if (tint_setting == "red") return "#d93b3b";
    if (tint_setting == "orange") return "#e07d2b";
    if (tint_setting == "yellow") return "#c9a83a";
    if (tint_setting == "green") return "#3fa31f";
    if (tint_setting == "gray") return "#858585";
    if (tint_setting == "light-blue") return "#6e88ec";
    if (tint_setting == "light-purple") return "#b072e6";
    if (tint_setting == "light-pink") return "#eb99ce";
    if (tint_setting == "light-red") return "#e67c7c";
    if (tint_setting == "light-orange") return "#eba96c";
    if (tint_setting == "light-yellow") return "#e0cb73";
    if (tint_setting == "light-green") return "#7cc963";

    // Validate custom #rrggbb hex string
    if (tint_setting.size() == 7 && tint_setting[0] == '#') {
        bool valid = true;
        for (size_t i = 1; i < 7; ++i) {
            if (!std::isxdigit(static_cast<unsigned char>(tint_setting[i]))) {
                valid = false;
                break;
            }
        }
        if (valid) return std::string(tint_setting);
    }
    return "";
}

namespace {

struct MonoPalette {
    const char* canvas;        // page / canvas background
    const char* chrome;        // window base / headerbar / sidebar
    const char* surface;       // elevated surfaces / address bar / cards / active tab / dialogs
    const char* surface_hover; // hovered surface / input focus
    const char* surface_active;// active / pressed / selected row
    const char* border;        // subtle 1px borders & dividers
    const char* border_strong; // active tile / focused input border
    const char* text_primary;
    const char* text_secondary;
    const char* text_tertiary;
    const char* accent;        // neutral accent & focus ring
    const char* accent_fg;     // foreground on accent controls
    const char* badge_bg;      // monochrome monogram badge background
    const char* badge_fg;      // monochrome monogram badge foreground
    const char* row_hover;
    const char* row_pressed;
    const char* scrollbar;
    const char* scrollbar_hover;
    const char* shadow;
};

std::string
build_monochrome_css(const MonoPalette& p)
{
    // 0:canvas 1:chrome 2:surface 3:surface_hover 4:surface_active 5:border 6:border_strong
    // 7:text_primary 8:text_secondary 9:text_tertiary 10:accent 11:accent_fg
    // 12:badge_bg 13:badge_fg 14:row_hover 15:row_pressed 16:scrollbar 17:scrollbar_hover 18:shadow
    return std::format(R"CSS(
@define-color accent_bg_color {10};
@define-color accent_fg_color {11};
@define-color accent_color {10};
@define-color window_bg_color {1};
@define-color window_fg_color {7};
@define-color view_bg_color {0};
@define-color view_fg_color {7};
@define-color headerbar_bg_color {1};
@define-color headerbar_fg_color {7};
@define-color headerbar_border_color {5};
@define-color headerbar_backdrop_color {1};
@define-color sidebar_bg_color {1};
@define-color sidebar_fg_color {7};
@define-color sidebar_backdrop_color {1};
@define-color sidebar_border_color {5};
@define-color secondary_sidebar_bg_color {1};
@define-color secondary_sidebar_fg_color {7};
@define-color card_bg_color {2};
@define-color card_fg_color {7};
@define-color dialog_bg_color {2};
@define-color dialog_fg_color {7};
@define-color popover_bg_color {2};
@define-color popover_fg_color {7};

:root {{
  --accent-bg-color: {10};
  --accent-fg-color: {11};
  --accent-color: {10};
  --window-bg-color: {1};
  --window-fg-color: {7};
  --view-bg-color: {0};
  --view-fg-color: {7};
  --headerbar-bg-color: {1};
  --headerbar-fg-color: {7};
  --headerbar-border-color: {5};
  --headerbar-backdrop-color: {1};
  --headerbar-shade-color: {18};
  --sidebar-bg-color: {1};
  --sidebar-fg-color: {7};
  --sidebar-backdrop-color: {1};
  --sidebar-border-color: {5};
  --sidebar-shade-color: {18};
  --secondary-sidebar-bg-color: {1};
  --secondary-sidebar-fg-color: {7};
  --card-bg-color: {2};
  --card-fg-color: {7};
  --card-shade-color: {18};
  --dialog-bg-color: {2};
  --dialog-fg-color: {7};
  --popover-bg-color: {2};
  --popover-fg-color: {7};
  --popover-shade-color: {18};
  --thumbnail-bg-color: {2};
  --thumbnail-fg-color: {7};
  --shade-color: {18};
  --scrollbar-outline-color: {5};
  --border-color: {5};
  --highlight-outline-color: color-mix(in srgb, {10} 55%, transparent);
}}

#main-window,
#main-window.orion-dark {{
  --orion-window-base: {1};
  --orion-sidebar-surface: {1};
  --orion-window-tint: {1};
  --orion-space-color: {10};
  --orion-chrome-fill: {2};
  --orion-chrome-fill-hover: {3};
  --orion-chrome-stroke: {5};
  --orion-chrome-stroke-focus: {6};
  --orion-tile-fill: {2};
  --orion-tile-hover-overlay: {14};
  --orion-tile-pressed-overlay: {15};
  --orion-tile-open-fill: {3};
  --orion-tile-open-stroke: {6};
  --orion-tile-active-fill: {4};
  --orion-tile-active-stroke: {6};
  --orion-row-hover: {14};
  --orion-row-pressed: {15};
  --orion-row-selected: {4};
  --orion-divider: {5};
  --orion-frame-stroke: {5};
  --orion-page-surface: {0};
  --orion-text-primary: {7};
  --orion-text-secondary: {8};
  --orion-text-tertiary: {9};
  --orion-icon-default: {8};
  --orion-icon-disabled: {9};
}}

#main-window .orion-space-dot,
#main-window .orion-command-bar-space-dot {{
  --orion-space-color: {10};
}}

#main-window,
#main-window.orion-sidebar-layout,
#main-window.orion-sidebar-layout overlay-split-view > .content-pane {{
  background-color: {1};
  background-image: none;
  border: none;
  box-shadow: none;
  color: {7};
}}

#main-window.orion-sidebar-layout .sidebar-pane,
#main-window.orion-sidebar-layout overlay-split-view > .sidebar-pane,
#main-window.orion-sidebar-layout #sidebar,
#main-window.orion-sidebar-layout #sidebar scrolledwindow,
#main-window.orion-sidebar-layout #sidebar listview,
#main-window.orion-sidebar-layout #sidebar .navigation-sidebar,
#main-window.orion-sidebar-layout .orion-sidebar-topbar {{
  background-color: transparent;
  background-image: none;
  border: none;
  box-shadow: none;
  color: {7};
}}

#main-window.orion-sidebar-layout.orion-sidebar-shown overlay-split-view > .sidebar-pane {{
  border-right: 1px solid {5};
}}

#main-window #header-bar,
#main-window.orion-sidebar-layout #header-bar,
#main-window.orion-sidebar-layout .window-bg-color-background {{
  background-color: transparent;
  background-image: none;
  border: none;
  box-shadow: none;
  color: {7};
}}

#main-window .orion-page-frame,
#main-window.orion-sidebar-layout .orion-page-frame {{
  background-color: {0};
  border: none;
  border-radius: 0;
  margin: 0;
  padding: 0;
  box-shadow: none;
}}

#main-window.orion-sidebar-layout.fullscreen .orion-page-frame,
#main-window.orion-sidebar-layout.focus-mode-enabled .orion-page-frame {{
  border: none;
}}

#main-window #header-bar-box #address-entry,
#main-window .orion-address-host #address-entry {{
  background-color: color-mix(in srgb, {7} 8%, transparent);
  border: 1px solid {5};
  color: {7};
  box-shadow: none;
}}

#main-window #header-bar-box #address-entry:hover,
#main-window .orion-address-host #address-entry:hover {{
  background-color: color-mix(in srgb, {7} 13%, transparent);
  border-color: color-mix(in srgb, {7} 16%, transparent);
  box-shadow: none;
}}

#main-window #header-bar-box #address-entry:focus-within,
#main-window .orion-address-host #address-entry:focus-within {{
  background-color: color-mix(in srgb, {0} 82%, transparent);
  border-color: {6};
  box-shadow: none;
}}

#tab-bar {{
  background-color: {1};
  border-bottom: 1px solid {5};
}}

#tab-bar .unpinned-view row > box {{
  border-left: 1px solid {5};
}}

#tab-bar .unpinned-view row:hover .tab {{
  background-color: {14};
}}

#tab-bar .unpinned-view row:selected .tab {{
  background-color: {2};
  box-shadow: inset 0 0 0 1px {5};
}}

#tab-bar .unpinned-view row:selected:hover .tab {{
  background-color: {3};
  box-shadow: inset 0 0 0 1px {6};
}}

#main-window .orion-command-bar-card,
#main-window.orion-dark .orion-command-bar-card {{
  background-color: {2};
  border: 1px solid {6};
  color: {7};
}}

#main-window .orion-command-bar-row.selected,
#main-window.orion-dark .orion-command-bar-row.selected {{
  background-color: {4};
  border-color: {6};
}}

#main-window .orion-command-bar-scope-chip,
#main-window.orion-dark .orion-command-bar-scope-chip {{
  background-color: {3};
  border-color: {6};
}}

#main-window .orion-site-badge:not(.has-favicon) {{
  background-color: {12};
  color: {13};
  border: 1px solid {5};
}}

#main-window:not(.orion-compositor-glass) popover:not(.cirrus-popover) > contents {{
  background-color: {2};
  color: {7};
  border: 1px solid {5};
}}

#main-window.orion-compositor-glass popover:not(.cirrus-popover) > contents,
#main-window.orion-compositor-glass popover.menu:not(.cirrus-popover) > contents,
#main-window.orion-compositor-glass popover.background:not(.cirrus-popover) > contents,
#main-window.orion-compositor-glass popover.orion-downloads-popover:not(.cirrus-popover) > contents,
#main-window.orion-compositor-glass popover.orion-omnibox-popover:not(.cirrus-popover) > contents,
#main-window.orion-compositor-glass popover.orion-autofill-popover:not(.cirrus-popover) > contents {{
  background-color: color-mix(in srgb, {2} 16%, transparent);
  background-image: none;
  color: {7};
  border: 1px solid {5};
  box-shadow: none;
}}

popover,
popover > contents,
#main-window popover,
#main-window popover > contents {{
  --view-bg-color: transparent;
  --window-bg-color: transparent;
}}

popover > contents stack,
popover > contents scrolledwindow,
popover > contents viewport,
popover > contents listview,
popover > contents list,
popover > contents .view,
popover.menu > contents box,
#main-window popover > contents stack,
#main-window popover > contents scrolledwindow,
#main-window popover > contents viewport,
#main-window popover > contents listview,
#main-window popover > contents list,
#main-window popover > contents .view,
#main-window popover.menu > contents box {{
  background: none;
  background-color: transparent;
  background-image: none;
  box-shadow: none;
}}

window.dialog,
dialog,
sheet {{
  background-color: {2};
  color: {7};
}}

scrollbar slider {{
  background-color: {16};
}}

scrollbar slider:hover,
scrollbar slider:active {{
  background-color: {17};
}}

*:focus-visible {{
  outline-color: color-mix(in srgb, {10} 65%, transparent);
}}

selection {{
  background-color: color-mix(in srgb, {10} 28%, transparent);
  color: {7};
}}
)CSS",
        p.canvas,
        p.chrome,
        p.surface,
        p.surface_hover,
        p.surface_active,
        p.border,
        p.border_strong,
        p.text_primary,
        p.text_secondary,
        p.text_tertiary,
        p.accent,
        p.accent_fg,
        p.badge_bg,
        p.badge_fg,
        p.row_hover,
        p.row_pressed,
        p.scrollbar,
        p.scrollbar_hover,
        p.shadow
    );
}

} // namespace

std::string
theme_override_css(orion::settings::Theme theme, const std::string& tint_setting)
{
    switch (theme) {
        case orion::settings::Theme::monochrome_black:
            return build_monochrome_css({
                .canvas = "#000000",
                .chrome = "#000000",
                .surface = "#0a0a0c",
                .surface_hover = "#141418",
                .surface_active = "#1c1c21",
                .border = "rgba(255, 255, 255, 0.11)",
                .border_strong = "rgba(255, 255, 255, 0.26)",
                .text_primary = "#f5f5f7",
                .text_secondary = "#a1a1aa",
                .text_tertiary = "#71717a",
                .accent = "#f4f4f5",
                .accent_fg = "#000000",
                .badge_bg = "#121215",
                .badge_fg = "#f5f5f7",
                .row_hover = "rgba(255, 255, 255, 0.065)",
                .row_pressed = "rgba(255, 255, 255, 0.115)",
                .scrollbar = "rgba(255, 255, 255, 0.20)",
                .scrollbar_hover = "rgba(255, 255, 255, 0.36)",
                .shadow = "rgba(0, 0, 0, 0.85)",
            });

        case orion::settings::Theme::monochrome_graphite:
            return build_monochrome_css({
                .canvas = "#111111",
                .chrome = "#181818",
                .surface = "#222222",
                .surface_hover = "#2a2a2a",
                .surface_active = "#323232",
                .border = "#2e2e2e",
                .border_strong = "#454545",
                .text_primary = "#ececec",
                .text_secondary = "#b0b0b0",
                .text_tertiary = "#888888",
                .accent = "#d8d8d8",
                .accent_fg = "#111111",
                .badge_bg = "#2a2a2a",
                .badge_fg = "#ececec",
                .row_hover = "rgba(255, 255, 255, 0.065)",
                .row_pressed = "rgba(255, 255, 255, 0.115)",
                .scrollbar = "rgba(255, 255, 255, 0.24)",
                .scrollbar_hover = "rgba(255, 255, 255, 0.42)",
                .shadow = "rgba(0, 0, 0, 0.50)",
            });

        case orion::settings::Theme::monochrome_ash:
            return build_monochrome_css({
                .canvas = "#1e1e1e",
                .chrome = "#262626",
                .surface = "#303030",
                .surface_hover = "#3a3a3a",
                .surface_active = "#444444",
                .border = "#424242",
                .border_strong = "#5a5a5a",
                .text_primary = "#f0f0f0",
                .text_secondary = "#bcbcbc",
                .text_tertiary = "#969696",
                .accent = "#e0e0e0",
                .accent_fg = "#1a1a1a",
                .badge_bg = "#383838",
                .badge_fg = "#f0f0f0",
                .row_hover = "rgba(255, 255, 255, 0.07)",
                .row_pressed = "rgba(255, 255, 255, 0.12)",
                .scrollbar = "rgba(255, 255, 255, 0.26)",
                .scrollbar_hover = "rgba(255, 255, 255, 0.46)",
                .shadow = "rgba(0, 0, 0, 0.42)",
            });

        case orion::settings::Theme::monochrome_light:
            return build_monochrome_css({
                .canvas = "#fafafa",
                .chrome = "#f0f0f0",
                .surface = "#ffffff",
                .surface_hover = "#e8e8e8",
                .surface_active = "#dedede",
                .border = "#dcdcdc",
                .border_strong = "#bdbdbd",
                .text_primary = "#141414",
                .text_secondary = "#4d4d4d",
                .text_tertiary = "#737373",
                .accent = "#262626",
                .accent_fg = "#ffffff",
                .badge_bg = "#e8e8e8",
                .badge_fg = "#141414",
                .row_hover = "rgba(0, 0, 0, 0.045)",
                .row_pressed = "rgba(0, 0, 0, 0.085)",
                .scrollbar = "rgba(0, 0, 0, 0.22)",
                .scrollbar_hover = "rgba(0, 0, 0, 0.40)",
                .shadow = "rgba(0, 0, 0, 0.10)",
            });

        default: {
            std::string tint_hex = tint_preset_to_hex(tint_setting);
            if (tint_hex.empty()) return "";
            return std::format(R"CSS(
#main-window,
#main-window.orion-dark {{
  --orion-space-color: {0};
}}
)CSS", tint_hex);
        }
    }
}



std::string page_tweaks_element_blocker_css_from_selectors_setting(const std::string& setting)
{
    if(setting.length() <= 1)
    {
        return "";
    }
    
    const std::string_view rule = R"(
        {
            display: none !important;
        }
    )";
    std::string result;

    result.reserve(setting.length() + rule.length());
    result.append(setting);
    result.append(rule);
    return result;
}

std::string_view
page_tweaks_font_size_css_from_font_size_setting(orion::settings::PageZoom setting_val)
{
    //return R"(main, article, .post-content {zoom: calc((" #val " / 100.0)); })"
#define RETURN_STRING_CASE(val)                                                             \
case orion::settings::PageZoom::zoom_##val:                                                 \
    return                                                                                  \
        "p, h1, h2, h3, h4, h5, h6, li, blockquote, td, th, figcaption, label, button {\n"  \
        "   zoom:" #val "%;\n"                                                              \
        "}\n"                                                                               \
        "img, video, iframe, table {\n"                                                     \
        "   max-width: 100% !important;\n"                                                  \
        "   height: auto;\n"                                                                \
        "}\n"                                                                               \
        "body {\n"                                                                          \
        "   overflow-wrap: break-word;\n"                                                   \
        "   word-wrap: break-word;\n"                                                       \
        "}\n"                                                                               \
        "li li, li p {\n"                                                                   \
        "   zoom: 1 !important;\n"                                                          \
        "}"

    switch(setting_val)
    {
        RETURN_STRING_CASE(50);
        RETURN_STRING_CASE(75);
        RETURN_STRING_CASE(80);
        RETURN_STRING_CASE(85);
        RETURN_STRING_CASE(90);
        RETURN_STRING_CASE(95);
        //RETURN_STRING_CASE(100);
        RETURN_STRING_CASE(115);
        RETURN_STRING_CASE(125);
        RETURN_STRING_CASE(150);
        RETURN_STRING_CASE(175);
        RETURN_STRING_CASE(200);
        RETURN_STRING_CASE(250);
        RETURN_STRING_CASE(300);
        case orion::settings::PageZoom::zoom_100:
        case orion::settings::PageZoom::not_set:
            return "";
    }

#undef RETURN_STRING_CASE

    return "";
}

std::string
page_tweaks_font_family_css_from_font_family_setting(const std::string& val)
{
    if(val.length())
    {
        return std::format("* {{ font-family: {}; }}", val);
    }
    else
    {
        return "";
    }
}



std::vector<char*>
webkit_allow_list_for_hostname_vec(const std::vector<std::string>& hostnames, const std::vector<std::string>& disabled_hostnames)
{
    
    std::vector<char*> actual_filter;
    actual_filter.reserve((hostnames.size()) * 2 + 1);
    for(const std::string& website : hostnames)
    {
        auto it = std::find(disabled_hostnames.cbegin(), disabled_hostnames.cend(), website);
        if(it == disabled_hostnames.cend())
        {
            orion::log_verbose("website: %s", website.c_str());
            actual_filter.push_back(g_strdup_printf("*://%s/*", website.c_str()));
            actual_filter.push_back(g_strdup_printf("*://*.%s/*", website.c_str()));
        }
    }

    actual_filter.push_back(NULL);
    return actual_filter;
}

void
webkit_allow_list_free(std::vector<char*>& allow_list)
{
    for(auto it = allow_list.begin(); it != allow_list.end()-1; ++it)
    {
        g_free(*it);
    }
}



unsigned long count_css_selectors(std::string_view sel)
{
    //TODO: FIXME: implement handling parenthesis and such
    return orion::str::count_occurences_of_char(sel, ',') + ((sel.length())?1:0);
}





CssClass::CssClass(std::string id, std::string css) : m_id(id), m_css(css) {
}

CssClass::CssClass(const CssClass& other) {
    m_id = other.m_id;
    m_css = other.m_css;
}

CssClass::CssClass(CssClass&& other) {
    m_id = std::move(other.m_id);
    m_css = std::move(other.m_css);
}

CssClass::~CssClass() {

}

std::string CssClass::id() {
    return m_id;
}

std::string CssClass::css() {
    return m_css;
}

std::string CssClass::full_class() {
    return std::format(R"(
        <style id="{}">
        {}
        </style>
    )", m_id, m_css);
}

} // namespace orion