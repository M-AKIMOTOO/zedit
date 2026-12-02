#ifndef ZEDIT_FAST_VIEW_H
#define ZEDIT_FAST_VIEW_H
#include <gtk/gtk.h>
GtkWidget *ze_fast_view_new(void);
GtkTextBuffer *ze_fast_view_buffer(GtkWidget *view);
void ze_fast_view_set_editable(GtkWidget *view, gboolean editable);
void ze_fast_view_scroll_to_cursor(GtkWidget *view);
void ze_fast_view_set_buffer(GtkWidget *view, GtkTextBuffer *buffer, const char *initial_text);
#endif
