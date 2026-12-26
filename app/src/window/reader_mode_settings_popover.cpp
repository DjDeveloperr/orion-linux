#include <adwaita.h>
#include <glib/gi18n.h>
#include <gtk/gtk.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <string>

#include <common/src/defer.h>
#include <core/settings.h>

#include "app.h"
#include "cirruskit/cirrus_controls.h"
#include "data_item/int64_item.h"
#include "reader_mode_settings_popover.h"
#include "util/action_util.h"
#include "util/css_util.h"
#include "window/main_window/main_window.h"

namespace {

template <auto Min, auto Max, auto Step>
constexpr auto
make_range_array()
{
    static_assert(Max >= Min, "Max must be greater than or equal to Min");
    static_assert(Step > 0, "Step must be greater than zero");

    constexpr std::size_t size = (Max - Min) / Step + 1;
    using T = decltype(Min);

    std::array<T, size> arr{};
    for (std::size_t i = 0; i < size; ++i) {
        arr[i] = Min + (static_cast<T>(i) * Step);
    }
    return arr;
}

constexpr int64_t kMinPaperWidth = 800;
constexpr int64_t kMaxPaperWidth = 1300;
constexpr int64_t kPaperWidthStep = 250;
constexpr auto kPaperWidthValues = make_range_array<kMinPaperWidth, kMaxPaperWidth, kPaperWidthStep>();

MainWindow*
get_host_main_window(GtkWidget* widget)
{
    GtkRoot* root = gtk_widget_get_root(widget);
    return (root && MAIN_IS_WINDOW(root)) ? MAIN_WINDOW(root) : nullptr;
}

std::string
format_paper_width_badge(size_t index)
{
    const size_t clamped = std::min(index, kPaperWidthValues.size() - 1);
    char buf[32];
    std::snprintf(buf, sizeof(buf), "%lld px", static_cast<long long>(kPaperWidthValues[clamped]));
    return std::string(buf);
}

} // namespace

struct _ReaderModeSettingsPopover
{
    GtkPopover parent;

    CirrusGlassCard* glass_card;
    CirrusSegmented* background_type_segmented;
    GtkListView* font_list_view;
    CirrusSlider* paper_width_slider;
    GtkLabel* paper_width_value_label;
    CirrusSegmented* text_justify_segmented;
    CirrusSegmented* border_shadow_segmented;

    size_t last_paper_width_index;
    gboolean syncing_ui;
};

G_DEFINE_TYPE(ReaderModeSettingsPopover, reader_mode_settings_popover, GTK_TYPE_POPOVER)

GtkPopover*
reader_mode_settings_popover_new()
{
    return GTK_POPOVER(g_object_new(APP_TYPE_READER_MODE_SETTINGS_POPOVER, nullptr));
}

static void
font_row_bind(GtkSignalListItemFactory*, GObject* object, gpointer)
{
    GtkListItem* list_item = GTK_LIST_ITEM(object);
    Int64Item* item = APP_INT64_ITEM(gtk_list_item_get_item(list_item));
    if (!item) return;

    const int64_t value = int64_item_get_value(item);
    const auto font = orion::settings::Font(value);

    std::string name = "System";
    switch (font) {
        case orion::settings::Font::Merriweather:
        case orion::settings::Font::Charter:
        case orion::settings::Font::Gelasio:
        case orion::settings::Font::Ubuntu:
        case orion::settings::Font::Vollkorn:
            name = rfl::enum_to_string(font);
            break;
        case orion::settings::Font::TeXGyrePagella:
            name = "TeX Gyre Pagella";
            break;
        case orion::settings::Font::NewYork:
            name = "New York";
            break;
        case orion::settings::Font::LiberationSerif:
            name = "Liberation Serif";
            break;
        case orion::settings::Font::Dyslexic:
            name = "Dyslexic";
            break;
        case orion::settings::Font::not_set:
        case orion::settings::Font::System:
            name = "System";
            break;
    }

    GtkWidget* label = gtk_label_new(name.c_str());
    gtk_label_set_xalign(GTK_LABEL(label), 0.0f);
    gtk_widget_set_margin_start(label, 6);
    gtk_widget_set_margin_end(label, 6);
    gtk_widget_set_margin_top(label, 3);
    gtk_widget_set_margin_bottom(label, 3);
    gtk_widget_add_css_class(label, orion::font_name_to_css_class_name(font).c_str());

    gtk_list_item_set_child(list_item, label);
}

static void
on_decrease_font_size_clicked(CirrusButton*, ReaderModeSettingsPopover* popover)
{
    MainWindow* win = get_host_main_window(GTK_WIDGET(popover));
    if (!win) return;

    GActionMap* map = G_ACTION_MAP(win);
    const int64_t current = orion::gtk::get_int64_action_state(map, "reader-mode-font-size-index");
    const int64_t new_val = std::clamp<int64_t>(current - 1, 0, 11);

    global_core_api->set_setting(
        main_window_get_current_profile_id(win),
        orion::settings::reader_mode::font_size_index,
        new_val,
        [](orion::SetSettingReply<int64_t> reply) {
            VERIFY_LOG(reply.err);
        });
}

static void
on_increase_font_size_clicked(CirrusButton*, ReaderModeSettingsPopover* popover)
{
    MainWindow* win = get_host_main_window(GTK_WIDGET(popover));
    if (!win) return;

    GActionMap* map = G_ACTION_MAP(win);
    const int64_t current = orion::gtk::get_int64_action_state(map, "reader-mode-font-size-index");
    const int64_t new_val = std::clamp<int64_t>(current + 1, 0, 11);

    global_core_api->set_setting(
        main_window_get_current_profile_id(win),
        orion::settings::reader_mode::font_size_index,
        new_val,
        [](orion::SetSettingReply<int64_t> reply) {
            VERIFY_LOG(reply.err);
        });
}

static void
on_background_type_changed(CirrusSegmented*, guint pos, ReaderModeSettingsPopover* popover)
{
    if (popover->syncing_ui) return;

    MainWindow* win = get_host_main_window(GTK_WIDGET(popover));
    if (!win) return;

    orion::settings::ReaderModeBackgroundType type = orion::settings::ReaderModeBackgroundType::white;
    switch (pos) {
        case 0:
            type = orion::settings::ReaderModeBackgroundType::white;
            break;
        case 1:
            type = orion::settings::ReaderModeBackgroundType::sepia;
            break;
        case 2:
            type = orion::settings::ReaderModeBackgroundType::gray;
            break;
        case 3:
            type = orion::settings::ReaderModeBackgroundType::night;
            break;
        default:
            break;
    }

    global_core_api->set_setting(
        main_window_get_current_profile_id(win),
        orion::settings::reader_mode::background_type,
        type,
        [](orion::SetSettingReply<orion::settings::ReaderModeBackgroundType> reply) {
            VERIFY_LOG(reply.err);
        });
}

static void
font_selection_changed(GtkSingleSelection* self, guint, guint, ReaderModeSettingsPopover* popover)
{
    if (popover->syncing_ui) return;

    MainWindow* win = get_host_main_window(GTK_WIDGET(popover));
    if (!win) return;

    Int64Item* item = APP_INT64_ITEM(gtk_single_selection_get_selected_item(self));
    if (!item) return;

    const orion::settings::Font font = orion::settings::Font(int64_item_get_value(item));
    global_core_api->set_setting(
        main_window_get_current_profile_id(win),
        orion::settings::reader_mode::font_name,
        font,
        [](orion::SetSettingReply<orion::settings::Font> reply) {
            VERIFY_LOG(reply.err);
        });
}

static void
on_paper_width_slider_changed(CirrusSlider*, double val, ReaderModeSettingsPopover* popover)
{
    const long long rounded = std::llround(val);
    const size_t index = static_cast<size_t>(
        std::clamp<long long>(rounded, 0, static_cast<long long>(kPaperWidthValues.size() - 1)));

    const std::string badge = format_paper_width_badge(index);
    gtk_label_set_text(popover->paper_width_value_label, badge.c_str());

    if (popover->syncing_ui || index == popover->last_paper_width_index) return;
    popover->last_paper_width_index = index;

    MainWindow* win = get_host_main_window(GTK_WIDGET(popover));
    if (!win) return;

    global_core_api->set_setting(
        main_window_get_current_profile_id(win),
        orion::settings::reader_mode::document_width,
        kPaperWidthValues[index],
        [](orion::SetSettingReply<int64_t> reply) {
            VERIFY_LOG(reply.err);
        });
}

static void
on_text_justify_changed(CirrusSegmented*, guint pos, ReaderModeSettingsPopover* popover)
{
    if (popover->syncing_ui) return;

    MainWindow* win = get_host_main_window(GTK_WIDGET(popover));
    if (!win) return;

    const orion::settings::TextAlignment alignment = (pos == 0)
        ? orion::settings::TextAlignment::left
        : orion::settings::TextAlignment::justify;

    global_core_api->set_setting(
        main_window_get_current_profile_id(win),
        orion::settings::reader_mode::text_alignment,
        alignment,
        [](orion::SetSettingReply<orion::settings::TextAlignment> reply) {
            VERIFY_LOG(reply.err);
        });
}

static void
on_border_shadow_changed(CirrusSegmented*, guint pos, ReaderModeSettingsPopover* popover)
{
    if (popover->syncing_ui) return;

    MainWindow* win = get_host_main_window(GTK_WIDGET(popover));
    if (!win) return;

    const orion::settings::ReaderModeBorderShadowEnabled enabled = (pos == 0)
        ? orion::settings::ReaderModeBorderShadowEnabled::off
        : orion::settings::ReaderModeBorderShadowEnabled::on;

    global_core_api->set_setting(
        main_window_get_current_profile_id(win),
        orion::settings::reader_mode::border_shadow_enabled,
        enabled,
        [](orion::SetSettingReply<orion::settings::ReaderModeBorderShadowEnabled> reply) {
            VERIFY_LOG(reply.err);
        });
}

static void
reader_mode_settings_popover_init(ReaderModeSettingsPopover* popover)
{
    popover->last_paper_width_index = 1;
    popover->syncing_ui = FALSE;

    gtk_widget_init_template(GTK_WIDGET(popover));

    GtkWidget* glass_card = cirrus_glass_card_new(CK_CARD_POPOVER, 16.0f);
    gtk_widget_set_size_request(glass_card, 310, -1);
    cirrus_glass_card_set_padding(CIRRUS_GLASS_CARD(glass_card), 14, 14, 14, 14);
    popover->glass_card = CIRRUS_GLASS_CARD(glass_card);

    GtkWidget* root_box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 12);
    gtk_widget_set_hexpand(root_box, TRUE);

    // 1. Header row: Title + A− / A+ CirrusButtons
    GtkWidget* header_row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
    gtk_widget_set_hexpand(header_row, TRUE);

    GtkWidget* title_label = gtk_label_new(_("Reader Appearance"));
    gtk_label_set_xalign(GTK_LABEL(title_label), 0.0f);
    gtk_widget_set_hexpand(title_label, TRUE);
    gtk_widget_set_valign(title_label, GTK_ALIGN_CENTER);
    gtk_widget_add_css_class(title_label, "cirrus-sheet-title");
    gtk_box_append(GTK_BOX(header_row), title_label);

    GtkWidget* dec_btn = cirrus_button_new("A\xE2\x88\x92", CK_BUTTON_SECONDARY);
    gtk_widget_set_tooltip_text(dec_btn, _("Decrease text size"));
    g_signal_connect(dec_btn, "clicked", G_CALLBACK(on_decrease_font_size_clicked), popover);
    gtk_box_append(GTK_BOX(header_row), dec_btn);

    GtkWidget* inc_btn = cirrus_button_new("A+", CK_BUTTON_SECONDARY);
    gtk_widget_set_tooltip_text(inc_btn, _("Increase text size"));
    g_signal_connect(inc_btn, "clicked", G_CALLBACK(on_increase_font_size_clicked), popover);
    gtk_box_append(GTK_BOX(header_row), inc_btn);

    gtk_box_append(GTK_BOX(root_box), header_row);

    // 2. Paper Theme segmented control (White / Sepia / Gray / Night)
    GtkWidget* theme_group = gtk_box_new(GTK_ORIENTATION_VERTICAL, 6);
    GtkWidget* theme_hdr = gtk_label_new(_("Theme"));
    gtk_label_set_xalign(GTK_LABEL(theme_hdr), 0.0f);
    gtk_widget_set_margin_start(theme_hdr, 4);
    gtk_widget_add_css_class(theme_hdr, "cirrus-section-title");
    gtk_box_append(GTK_BOX(theme_group), theme_hdr);

    GtkWidget* bg_seg = cirrus_segmented_new();
    gtk_widget_set_hexpand(bg_seg, TRUE);
    cirrus_segmented_append(CIRRUS_SEGMENTED(bg_seg), _("White"));
    cirrus_segmented_append(CIRRUS_SEGMENTED(bg_seg), _("Sepia"));
    cirrus_segmented_append(CIRRUS_SEGMENTED(bg_seg), _("Gray"));
    cirrus_segmented_append(CIRRUS_SEGMENTED(bg_seg), _("Night"));
    cirrus_segmented_set_selected_immediate(CIRRUS_SEGMENTED(bg_seg), 0);
    g_signal_connect(bg_seg, "selected-changed", G_CALLBACK(on_background_type_changed), popover);
    popover->background_type_segmented = CIRRUS_SEGMENTED(bg_seg);
    gtk_box_append(GTK_BOX(theme_group), bg_seg);

    gtk_box_append(GTK_BOX(root_box), theme_group);

    // 3. Font family list inside frosted section card
    GtkWidget* font_group = gtk_box_new(GTK_ORIENTATION_VERTICAL, 6);
    GtkWidget* font_hdr = gtk_label_new(_("Font"));
    gtk_label_set_xalign(GTK_LABEL(font_hdr), 0.0f);
    gtk_widget_set_margin_start(font_hdr, 4);
    gtk_widget_add_css_class(font_hdr, "cirrus-section-title");
    gtk_box_append(GTK_BOX(font_group), font_hdr);

    GtkWidget* font_card = cirrus_glass_card_new(CK_CARD_SECTION, 12.0f);
    cirrus_glass_card_set_padding(CIRRUS_GLASS_CARD(font_card), 4, 4, 4, 4);
    gtk_widget_set_hexpand(font_card, TRUE);

    GtkWidget* font_scroll = gtk_scrolled_window_new();
    gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(font_scroll), GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
    gtk_scrolled_window_set_propagate_natural_height(GTK_SCROLLED_WINDOW(font_scroll), TRUE);
    gtk_scrolled_window_set_max_content_height(GTK_SCROLLED_WINDOW(font_scroll), 184);

    GtkWidget* list_view = gtk_list_view_new(nullptr, nullptr);
    gtk_widget_add_css_class(list_view, "navigation-sidebar");
    popover->font_list_view = GTK_LIST_VIEW(list_view);

    GtkListItemFactory* factory = gtk_signal_list_item_factory_new();
    g_signal_connect(factory, "bind", G_CALLBACK(font_row_bind), nullptr);
    gtk_list_view_set_factory(popover->font_list_view, factory);
    g_object_unref(factory);

    GListStore* store = g_list_store_new(APP_TYPE_INT64_ITEM);
    auto font_name_vals = enchantum::values<orion::settings::Font>;
    for (orion::settings::Font val : font_name_vals) {
        if (val != orion::settings::Font::not_set) {
            Int64Item* item = int64_item_new(int64_t(val));
            g_list_store_append(store, item);
            g_object_unref(item);
        }
    }
    GtkSingleSelection* selection = gtk_single_selection_new(G_LIST_MODEL(store));
    g_signal_connect(selection, "selection-changed", G_CALLBACK(font_selection_changed), popover);
    gtk_list_view_set_model(popover->font_list_view, GTK_SELECTION_MODEL(selection));
    g_object_unref(selection);

    gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(font_scroll), list_view);
    cirrus_glass_card_set_child(CIRRUS_GLASS_CARD(font_card), font_scroll);
    gtk_box_append(GTK_BOX(font_group), font_card);
    gtk_box_append(GTK_BOX(root_box), font_group);

    // 4. Layout & Width section card
    GtkBox* layout_rows = nullptr;
    GtkWidget* layout_section = cirrus_section_card_new(_("Page Layout"), &layout_rows);

    // Width slider row
    GtkWidget* width_row = gtk_box_new(GTK_ORIENTATION_VERTICAL, 6);
    gtk_widget_set_margin_start(width_row, 14);
    gtk_widget_set_margin_end(width_row, 14);
    gtk_widget_set_margin_top(width_row, 10);
    gtk_widget_set_margin_bottom(width_row, 10);

    GtkWidget* width_hdr_row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
    GtkWidget* width_title = gtk_label_new(_("Page Width"));
    gtk_label_set_xalign(GTK_LABEL(width_title), 0.0f);
    gtk_widget_set_hexpand(width_title, TRUE);
    gtk_widget_add_css_class(width_title, "cirrus-row-title");
    gtk_box_append(GTK_BOX(width_hdr_row), width_title);

    const std::string init_badge = format_paper_width_badge(popover->last_paper_width_index);
    GtkWidget* width_badge = gtk_label_new(init_badge.c_str());
    gtk_widget_add_css_class(width_badge, "cirrus-mono-badge");
    popover->paper_width_value_label = GTK_LABEL(width_badge);
    gtk_box_append(GTK_BOX(width_hdr_row), width_badge);
    gtk_box_append(GTK_BOX(width_row), width_hdr_row);

    GtkWidget* width_slider = cirrus_slider_new(
        0.0,
        static_cast<double>(kPaperWidthValues.size() - 1),
        static_cast<double>(popover->last_paper_width_index));
    gtk_widget_set_hexpand(width_slider, TRUE);
    g_signal_connect(width_slider, "value-changed", G_CALLBACK(on_paper_width_slider_changed), popover);
    popover->paper_width_slider = CIRRUS_SLIDER(width_slider);
    gtk_box_append(GTK_BOX(width_row), width_slider);

    cirrus_section_card_append_row(layout_rows, width_row);

    // Alignment segmented control
    GtkWidget* align_seg = cirrus_segmented_new();
    cirrus_segmented_append(CIRRUS_SEGMENTED(align_seg), _("Left"));
    cirrus_segmented_append(CIRRUS_SEGMENTED(align_seg), _("Justify"));
    cirrus_segmented_set_selected_immediate(CIRRUS_SEGMENTED(align_seg), 0);
    g_signal_connect(align_seg, "selected-changed", G_CALLBACK(on_text_justify_changed), popover);
    popover->text_justify_segmented = CIRRUS_SEGMENTED(align_seg);

    cirrus_section_card_append_row(
        layout_rows,
        cirrus_setting_row_new(_("Alignment"), nullptr, align_seg));

    // Page Border Shadow segmented control
    GtkWidget* border_seg = cirrus_segmented_new();
    cirrus_segmented_append(CIRRUS_SEGMENTED(border_seg), _("Off"));
    cirrus_segmented_append(CIRRUS_SEGMENTED(border_seg), _("On"));
    cirrus_segmented_set_selected_immediate(CIRRUS_SEGMENTED(border_seg), 0);
    g_signal_connect(border_seg, "selected-changed", G_CALLBACK(on_border_shadow_changed), popover);
    popover->border_shadow_segmented = CIRRUS_SEGMENTED(border_seg);

    cirrus_section_card_append_row(
        layout_rows,
        cirrus_setting_row_new(_("Page Shadow"), nullptr, border_seg));

    gtk_box_append(GTK_BOX(root_box), layout_section);

    cirrus_glass_card_set_child(CIRRUS_GLASS_CARD(glass_card), root_box);
    gtk_popover_set_child(GTK_POPOVER(popover), glass_card);

    gtk_widget_set_font_map(GTK_WIDGET(popover), orion_app_get_reader_mode_font_map());
}

static void
reader_mode_settings_popover_dispose(GObject* object)
{
    gtk_widget_dispose_template(GTK_WIDGET(object), APP_TYPE_READER_MODE_SETTINGS_POPOVER);
    G_OBJECT_CLASS(reader_mode_settings_popover_parent_class)->dispose(object);
}

static void
reader_mode_settings_popover_map(GtkWidget* widget)
{
    GTK_WIDGET_CLASS(reader_mode_settings_popover_parent_class)->map(widget);

    ReaderModeSettingsPopover* self = APP_READER_MODE_SETTINGS_POPOVER(widget);
    if (self->glass_card) {
        cirrus_glass_card_animate_entrance(self->glass_card);
    }

    MainWindow* win = get_host_main_window(widget);
    if (!win) return;
    const orion::ProfileId profile_id = main_window_get_current_profile_id(win);

    orion::gtk::WeakRefWrapper self_weak(self);

    global_core_api->get_setting(
        profile_id,
        orion::settings::reader_mode::background_type,
        [self_weak](orion::GetSettingReply<orion::settings::ReaderModeBackgroundType> reply) {
            VERIFY_LOG(reply.err);
            auto self_strong = self_weak.lock();
            if (!self_strong) return;
            ReaderModeSettingsPopover* s = APP_READER_MODE_SETTINGS_POPOVER(self_strong.get());

            guint pos = 0;
            switch (reply.value) {
                case orion::settings::ReaderModeBackgroundType::not_set:
                case orion::settings::ReaderModeBackgroundType::white:
                    pos = 0;
                    break;
                case orion::settings::ReaderModeBackgroundType::sepia:
                    pos = 1;
                    break;
                case orion::settings::ReaderModeBackgroundType::gray:
                    pos = 2;
                    break;
                case orion::settings::ReaderModeBackgroundType::night:
                    pos = 3;
                    break;
            }
            s->syncing_ui = TRUE;
            cirrus_segmented_set_selected_immediate(s->background_type_segmented, pos);
            s->syncing_ui = FALSE;
        });

    global_core_api->get_setting(
        profile_id,
        orion::settings::reader_mode::font_name,
        [self_weak](orion::GetSettingReply<orion::settings::Font> reply) {
            VERIFY_LOG(reply.err);
            auto self_strong = self_weak.lock();
            if (!self_strong) return;
            ReaderModeSettingsPopover* s = APP_READER_MODE_SETTINGS_POPOVER(self_strong.get());

            GtkSelectionModel* selection_model = gtk_list_view_get_model(s->font_list_view);
            if (!selection_model) return;

            GListModel* model = G_LIST_MODEL(selection_model);
            const guint n_items = g_list_model_get_n_items(model);
            for (guint i = 0; i < n_items; ++i) {
                Int64Item* item = APP_INT64_ITEM(g_list_model_get_item(model, i));
                defer([item] { g_object_unref(item); });
                if (orion::settings::Font(int64_item_get_value(item)) == reply.value) {
                    s->syncing_ui = TRUE;
                    gtk_single_selection_set_selected(GTK_SINGLE_SELECTION(selection_model), i);
                    s->syncing_ui = FALSE;
                    break;
                }
            }
        });

    global_core_api->get_setting(
        profile_id,
        orion::settings::reader_mode::document_width,
        [self_weak](orion::GetSettingReply<int64_t> reply) {
            VERIFY_LOG(reply.err);
            auto self_strong = self_weak.lock();
            if (!self_strong) return;
            ReaderModeSettingsPopover* s = APP_READER_MODE_SETTINGS_POPOVER(self_strong.get());

            const double raw = static_cast<double>(reply.value - kMinPaperWidth) / static_cast<double>(kPaperWidthStep);
            const long long rounded = std::llround(raw);
            const size_t index = static_cast<size_t>(
                std::clamp<long long>(rounded, 0, static_cast<long long>(kPaperWidthValues.size() - 1)));

            s->syncing_ui = TRUE;
            s->last_paper_width_index = index;
            cirrus_slider_set_value(s->paper_width_slider, static_cast<double>(index));
            const std::string badge = format_paper_width_badge(index);
            gtk_label_set_text(s->paper_width_value_label, badge.c_str());
            s->syncing_ui = FALSE;
        });

    global_core_api->get_setting(
        profile_id,
        orion::settings::reader_mode::text_alignment,
        [self_weak](orion::GetSettingReply<orion::settings::TextAlignment> reply) {
            VERIFY_LOG(reply.err);
            auto self_strong = self_weak.lock();
            if (!self_strong) return;
            ReaderModeSettingsPopover* s = APP_READER_MODE_SETTINGS_POPOVER(self_strong.get());

            s->syncing_ui = TRUE;
            cirrus_segmented_set_selected_immediate(
                s->text_justify_segmented,
                reply.value == orion::settings::TextAlignment::justify ? 1 : 0);
            s->syncing_ui = FALSE;
        });

    global_core_api->get_setting(
        profile_id,
        orion::settings::reader_mode::border_shadow_enabled,
        [self_weak](orion::GetSettingReply<orion::settings::ReaderModeBorderShadowEnabled> reply) {
            VERIFY_LOG(reply.err);
            auto self_strong = self_weak.lock();
            if (!self_strong) return;
            ReaderModeSettingsPopover* s = APP_READER_MODE_SETTINGS_POPOVER(self_strong.get());

            s->syncing_ui = TRUE;
            cirrus_segmented_set_selected_immediate(
                s->border_shadow_segmented,
                reply.value == orion::settings::ReaderModeBorderShadowEnabled::on ? 1 : 0);
            s->syncing_ui = FALSE;
        });
}

static void
reader_mode_settings_popover_class_init(ReaderModeSettingsPopoverClass* klass)
{
    GObjectClass* object_class = G_OBJECT_CLASS(klass);
    object_class->dispose = reader_mode_settings_popover_dispose;

    GtkWidgetClass* widget_class = GTK_WIDGET_CLASS(klass);
    widget_class->map = reader_mode_settings_popover_map;
    gtk_widget_class_set_template_from_resource(
        widget_class, GRESOURCE_PREFIX "/src/window/reader_mode_settings_popover.ui");
}
