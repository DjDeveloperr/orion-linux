#pragma once

#include <adwaita.h>
#include <gtk/gtk.h>

#include <functional>

#define ORION_TYPE_TAB_ANIM_BOX (orion_tab_anim_box_get_type())

G_DECLARE_FINAL_TYPE(OrionTabAnimBox, orion_tab_anim_box, ORION, TAB_ANIM_BOX, GtkWidget)

// Unwraps an OrionTabAnimBox to its inner child widget (or returns widget unchanged if not an OrionTabAnimBox).
GtkWidget* orion_tab_anim_box_unwrap(GtkWidget* widget);

GtkWidget* orion_tab_anim_box_get_child(OrionTabAnimBox* self);
void orion_tab_anim_box_set_child(OrionTabAnimBox* self, GtkWidget* child);

GtkOrientation orion_tab_anim_box_get_orientation(OrionTabAnimBox* self);
void orion_tab_anim_box_set_orientation(OrionTabAnimBox* self, GtkOrientation orientation);

AdwTabPage* orion_tab_anim_box_get_page(OrionTabAnimBox* self);
void orion_tab_anim_box_set_page(OrionTabAnimBox* self, AdwTabPage* page);

// Mark a newly created tab container (or AdwTabPage) so its first visible presentation animates open.
// Should NOT be called during bulk session restore or space switching.
void orion_tab_anim_mark_opening_object(GObject* tab_object);

// Query or mark whether a tab page is currently animating closed.
bool orion_tab_anim_is_closing(AdwTabPage* page);
void orion_tab_anim_mark_closing(AdwTabPage* page);

// Animate any currently visible OrionTabAnimBox bound to `page` smoothly to collapsed (0px / transparent),
// then invoke `on_done` exactly once. If no bound box is visible/drawable or animations are disabled,
// `on_done` is invoked immediately.
void orion_tab_anim_animate_close(AdwTabPage* page, std::function<void()> on_done);

// Capture visual positions of all currently visible tab boxes under `root` (or all windows if NULL)
// before reordering/inserting/moving tabs so they smoothly FLIP-slide to their new slots on GPU.
void orion_tab_anim_snapshot_positions(GtkWidget* root);

// Track the currently dragged tab page so `.orion-tab-dragging` stays attached across GtkListView recycling.
void orion_tab_anim_set_dragged_page(AdwTabPage* page);
