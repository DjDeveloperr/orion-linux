#pragma once

#include <adwaita.h>
#include <gtk/gtk.h>

#include "cirrus_kit.h"

G_BEGIN_DECLS

/* =========================================================================
 * 1. CirrusGlassCard — Pure GPU Squircle Liquid Glass Container
 * ========================================================================= */
#define CIRRUS_TYPE_GLASS_CARD (cirrus_glass_card_get_type())
G_DECLARE_FINAL_TYPE(CirrusGlassCard, cirrus_glass_card, CIRRUS, GLASS_CARD, GtkWidget)

typedef enum {
    CK_CARD_SPOTLIGHT = 0,
    CK_CARD_SHEET     = 1,
    CK_CARD_SECTION   = 2,
    CK_CARD_POPOVER   = 3,
} CirrusCardStyle;

GtkWidget* cirrus_glass_card_new(CirrusCardStyle style, float corner_radius);
void       cirrus_glass_card_set_child(CirrusGlassCard* self, GtkWidget* child);
GtkWidget* cirrus_glass_card_get_child(CirrusGlassCard* self);
void       cirrus_glass_card_set_padding(CirrusGlassCard* self, int top, int right, int bottom, int left);
void       cirrus_glass_card_animate_entrance(CirrusGlassCard* self);

/* =========================================================================
 * 2. CirrusButton — Pure GPU Squircle/Capsule Apple Button with Spring Press
 * ========================================================================= */
#define CIRRUS_TYPE_BUTTON (cirrus_button_get_type())
G_DECLARE_FINAL_TYPE(CirrusButton, cirrus_button, CIRRUS, BUTTON, GtkWidget)

typedef enum {
    CK_BUTTON_GLASS       = 0,
    CK_BUTTON_PRIMARY     = 1,
    CK_BUTTON_SECONDARY   = 2,
    CK_BUTTON_GHOST       = 3,
    CK_BUTTON_DESTRUCTIVE = 4,
    CK_BUTTON_ICON_CIRCLE = 5,
} CirrusButtonStyle;

GtkWidget* cirrus_button_new(const char* label, CirrusButtonStyle style);
GtkWidget* cirrus_button_new_icon(const char* icon_name, CirrusButtonStyle style);
void       cirrus_button_set_label(CirrusButton* self, const char* label);
const char* cirrus_button_get_label(CirrusButton* self);
void       cirrus_button_set_icon_name(CirrusButton* self, const char* icon_name);
void       cirrus_button_set_style(CirrusButton* self, CirrusButtonStyle style);
void       cirrus_button_set_active(CirrusButton* self, gboolean active);
gboolean   cirrus_button_get_active(CirrusButton* self);

/* =========================================================================
 * 3. CirrusSwitch — Pure GPU macOS Tahoe Toggle with Kinetic Knob Stretch
 * ========================================================================= */
#define CIRRUS_TYPE_SWITCH (cirrus_switch_get_type())
G_DECLARE_FINAL_TYPE(CirrusSwitch, cirrus_switch, CIRRUS, SWITCH, GtkWidget)

GtkWidget* cirrus_switch_new(gboolean active);
gboolean   cirrus_switch_get_active(CirrusSwitch* self);
void       cirrus_switch_set_active(CirrusSwitch* self, gboolean active);
void       cirrus_switch_set_active_immediate(CirrusSwitch* self, gboolean active);

// Recursively upgrades every GtkSwitch in a widget tree (including inside AdwSwitchRow,
// AdwActionRow, AdwExpanderRow, GtkStack, AdwViewStack, AdwNavigationView, AdwDialog) to
// a kinetic GPU-rendered CirrusSwitch while keeping the hidden GtkSwitch bidirectionally
// synced so all existing template pointers, notify::active, state-set, and GAction bindings
// continue working unchanged.
void       cirrus_upgrade_gtk_switches_in_tree(GtkWidget* root);

/* =========================================================================
 * 4. CirrusSegmented — Pure GPU Glass Capsule with Spring-Gliding Pill Thumb
 * ========================================================================= */
#define CIRRUS_TYPE_SEGMENTED (cirrus_segmented_get_type())
G_DECLARE_FINAL_TYPE(CirrusSegmented, cirrus_segmented, CIRRUS, SEGMENTED, GtkWidget)

GtkWidget* cirrus_segmented_new(void);
void       cirrus_segmented_append(CirrusSegmented* self, const char* label);
void       cirrus_segmented_set_label(CirrusSegmented* self, guint index, const char* label);
guint      cirrus_segmented_get_selected(CirrusSegmented* self);
void       cirrus_segmented_set_selected(CirrusSegmented* self, guint index);
void       cirrus_segmented_set_selected_immediate(CirrusSegmented* self, guint index);
guint      cirrus_segmented_get_n_items(CirrusSegmented* self);

/* =========================================================================
 * 5. CirrusSlider — Pure GPU Apple Control Center Pill Slider
 * ========================================================================= */
#define CIRRUS_TYPE_SLIDER (cirrus_slider_get_type())
G_DECLARE_FINAL_TYPE(CirrusSlider, cirrus_slider, CIRRUS, SLIDER, GtkWidget)

GtkWidget* cirrus_slider_new(double min_val, double max_val, double value);
double     cirrus_slider_get_value(CirrusSlider* self);
void       cirrus_slider_set_value(CirrusSlider* self, double value);

/* =========================================================================
 * 6. CirrusLayoutPreview — GPU-Drawn Browser Wireframe Cards (No Dew Droplets!)
 * ========================================================================= */
#define CIRRUS_TYPE_LAYOUT_PREVIEW (cirrus_layout_preview_get_type())
G_DECLARE_FINAL_TYPE(CirrusLayoutPreview, cirrus_layout_preview, CIRRUS, LAYOUT_PREVIEW, GtkWidget)

typedef enum {
    CK_LAYOUT_STANDARD = 0,
    CK_LAYOUT_COMPACT  = 1,
    CK_LAYOUT_VERTICAL = 2,
} CirrusLayoutMode;

GtkWidget* cirrus_layout_preview_new(CirrusLayoutMode mode, const char* label);
void       cirrus_layout_preview_set_selected(CirrusLayoutPreview* self, gboolean selected);
gboolean   cirrus_layout_preview_get_selected(CirrusLayoutPreview* self);

/* =========================================================================
 * 7. Grouped macOS Tahoe Settings Card & Row Builders + Sheet Helper
 * ========================================================================= */
GtkWidget* cirrus_section_card_new(const char* section_title, GtkBox** out_rows_box);
GtkWidget* cirrus_setting_row_new(const char* title, const char* subtitle, GtkWidget* trailing_widget);
void       cirrus_section_card_append_row(GtkBox* rows_box, GtkWidget* row);

// Wraps content inside a pure GPU squircle Tahoe glass sheet frame with title & circular glass close button.
GtkWidget* cirrus_sheet_chrome_new(
    const char* title,
    GtkWidget* content,
    int content_width,
    AdwDialog* host_dialog);

G_END_DECLS
