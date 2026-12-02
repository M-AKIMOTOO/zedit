#ifndef ZEDIT_ENTRY_LIST_H
#define ZEDIT_ENTRY_LIST_H
#include <gtk/gtk.h>
#include "zip.h"

GtkWidget *ze_entry_list_new(void);
void ze_entry_list_set_archive(GtkWidget *list, ze_archive *archive);
int ze_entry_list_selected(GtkWidget *list);
void ze_entry_list_select(GtkWidget *list, int index);
void ze_entry_list_changed(GtkWidget *list, int index);
#endif
