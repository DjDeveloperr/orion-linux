#pragma once

#include <gtk/gtk.h>
#include <adwaita.h>
#include <string>

#include "util/command_bar_search.h"

#define APP_COMMAND_BAR_TYPE (command_bar_get_type())

G_DECLARE_FINAL_TYPE(CommandBar, command_bar, APP, COMMAND_BAR, AdwBin)

void command_bar_open(CommandBar* self, const std::string& initial_text, bool replace_current_tab);
void command_bar_set_next_open_scope(GtkWidget* window, orion::command_bar::Kind scope);
void command_bar_close(CommandBar* self);
gboolean command_bar_is_open(CommandBar* self);
void command_bar_invalidate_library(CommandBar* self);
void command_bar_update_layout(CommandBar* self, int window_height);
