#pragma once

#include <adwaita.h>
#include <gtk/gtk.h>

#include "window/main_window/main_window.h"

G_BEGIN_DECLS

#define CIRRUS_TYPE_TASK_MANAGER_DIALOG (cirrus_task_manager_dialog_get_type())
G_DECLARE_FINAL_TYPE(
    CirrusTaskManagerDialog,
    cirrus_task_manager_dialog,
    CIRRUS,
    TASK_MANAGER_DIALOG,
    AdwDialog)

AdwDialog* cirrus_task_manager_dialog_new(MainWindow* main_window);

G_END_DECLS
