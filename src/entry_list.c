#include "entry_list.h"

/* GtkTreeView asks for names by row. The ZIP index owns the only copy of each name. */
typedef struct { GObject parent; ze_archive *archive; } EntryModel;
typedef GObjectClass EntryModelClass;
static void tree_interface(GtkTreeModelIface *iface);
G_DEFINE_TYPE_WITH_CODE(EntryModel, entry_model, G_TYPE_OBJECT,
                        G_IMPLEMENT_INTERFACE(GTK_TYPE_TREE_MODEL, tree_interface))
static void entry_model_class_init(EntryModelClass *klass) { (void)klass; }
static void entry_model_init(EntryModel *model) { (void)model; }

static GtkTreeModelFlags model_flags(GtkTreeModel *model) {
    (void)model;
    return GTK_TREE_MODEL_LIST_ONLY | GTK_TREE_MODEL_ITERS_PERSIST;
}
static int model_columns(GtkTreeModel *model) { (void)model; return 1; }
static GType column_type(GtkTreeModel *model, int column) {
    (void)model;
    return column == 0 ? G_TYPE_STRING : G_TYPE_INVALID;
}
static int row_count(GtkTreeModel *model, GtkTreeIter *parent) {
    ze_archive *archive = ((EntryModel *)model)->archive;
    return !parent && archive ? (int)archive->count : 0;
}
static gboolean iter_at(GtkTreeModel *model, GtkTreeIter *iter, GtkTreeIter *parent, int row) {
    if (row < 0 || row >= row_count(model, parent)) return FALSE;
    *iter = (GtkTreeIter){.stamp = 1, .user_data = GINT_TO_POINTER(row)};
    return TRUE;
}
static gboolean model_iter(GtkTreeModel *model, GtkTreeIter *iter, GtkTreePath *path) {
    int depth;
    int *indices = gtk_tree_path_get_indices_with_depth(path, &depth);
    return depth == 1 && iter_at(model, iter, NULL, indices[0]);
}
static GtkTreePath *model_path(GtkTreeModel *model, GtkTreeIter *iter) {
    (void)model;
    return gtk_tree_path_new_from_indices(GPOINTER_TO_INT(iter->user_data), -1);
}
static void model_value(GtkTreeModel *model, GtkTreeIter *iter, int column, GValue *value) {
    (void)column;
    int row = GPOINTER_TO_INT(iter->user_data);
    g_value_init(value, G_TYPE_STRING);
    if (row < 0 || row >= row_count(model, NULL)) return;
    ze_entry *f = &((EntryModel *)model)->archive->entries[row];
    if (f->dirty) g_value_take_string(value, g_strconcat("● ", f->name, NULL));
    else g_value_set_string(value, f->name);
}
static gboolean model_next(GtkTreeModel *model, GtkTreeIter *iter) {
    return iter_at(model, iter, NULL, GPOINTER_TO_INT(iter->user_data) + 1);
}
static gboolean model_children(GtkTreeModel *model, GtkTreeIter *iter, GtkTreeIter *parent) {
    return iter_at(model, iter, parent, 0);
}
static gboolean has_child(GtkTreeModel *model, GtkTreeIter *iter) {
    (void)model; (void)iter; return FALSE;
}
static gboolean model_parent(GtkTreeModel *model, GtkTreeIter *iter, GtkTreeIter *child) {
    (void)model; (void)iter; (void)child; return FALSE;
}
static void tree_interface(GtkTreeModelIface *iface) {
    iface->get_flags = model_flags;
    iface->get_n_columns = model_columns;
    iface->get_column_type = column_type;
    iface->get_iter = model_iter;
    iface->get_path = model_path;
    iface->get_value = model_value;
    iface->iter_next = model_next;
    iface->iter_children = model_children;
    iface->iter_has_child = has_child;
    iface->iter_n_children = row_count;
    iface->iter_nth_child = iter_at;
    iface->iter_parent = model_parent;
}

static gboolean entry_tooltip(GtkWidget *list, gint x, gint y, gboolean keyboard,
                              GtkTooltip *tooltip, gpointer unused) {
    (void)unused;
    GtkTreeView *view = GTK_TREE_VIEW(list);
    GtkTreeModel *model;
    GtkTreePath *path;
    GtkTreeIter iter;
    if (!gtk_tree_view_get_tooltip_context(view, &x, &y, keyboard, &model, &path, &iter)) return FALSE;
    int row = GPOINTER_TO_INT(iter.user_data);
    gtk_tooltip_set_text(tooltip, ((EntryModel *)model)->archive->entries[row].name);
    gtk_tree_view_set_tooltip_row(view, tooltip, path);
    gtk_tree_path_free(path);
    return TRUE;
}

GtkWidget *ze_entry_list_new(void) {
    GtkWidget *list = gtk_tree_view_new();
    GtkTreeView *view = GTK_TREE_VIEW(list);
    gtk_tree_view_set_headers_visible(view, FALSE);
    GtkCellRenderer *cell = gtk_cell_renderer_text_new();
    g_object_set(cell, "ellipsize", PANGO_ELLIPSIZE_END, "xpad", 10, "ypad", 6, NULL);
    GtkTreeViewColumn *column = gtk_tree_view_column_new_with_attributes("Entry", cell, "text", 0, NULL);
    gtk_tree_view_column_set_sizing(column, GTK_TREE_VIEW_COLUMN_FIXED);
    gtk_tree_view_append_column(view, column);
    gtk_tree_view_set_fixed_height_mode(view, TRUE);
    gtk_widget_set_has_tooltip(list, TRUE);
    g_signal_connect(list, "query-tooltip", G_CALLBACK(entry_tooltip), NULL);
    return list;
}
void ze_entry_list_set_archive(GtkWidget *list, ze_archive *archive) {
    EntryModel *old = (EntryModel *)gtk_tree_view_get_model(GTK_TREE_VIEW(list));
    if (old) g_object_ref(old);
    EntryModel *model = g_object_new(entry_model_get_type(), NULL);
    model->archive = archive;
    gtk_tree_view_set_model(GTK_TREE_VIEW(list), GTK_TREE_MODEL(model));
    g_object_unref(model);
    if (old) {
        old->archive = NULL;
        g_object_unref(old);
    }
}
int ze_entry_list_selected(GtkWidget *list) {
    GtkTreeIter iter;
    GtkTreeSelection *selection = gtk_tree_view_get_selection(GTK_TREE_VIEW(list));
    return gtk_tree_selection_get_selected(selection, NULL, &iter) ? GPOINTER_TO_INT(iter.user_data) : -1;
}
void ze_entry_list_select(GtkWidget *list, int index) {
    GtkTreeView *view = GTK_TREE_VIEW(list);
    if (index < 0) {
        gtk_tree_selection_unselect_all(gtk_tree_view_get_selection(view));
        return;
    }
    GtkTreePath *path = gtk_tree_path_new_from_indices(index, -1);
    gtk_tree_view_set_cursor(view, path, NULL, FALSE);
    gtk_tree_path_free(path);
}
void ze_entry_list_changed(GtkWidget *list, int index) {
    GtkTreeModel *model = gtk_tree_view_get_model(GTK_TREE_VIEW(list));
    GtkTreePath *path = gtk_tree_path_new_from_indices(index, -1);
    GtkTreeIter iter;
    if (model && gtk_tree_model_get_iter(model, &iter, path)) gtk_tree_model_row_changed(model, path, &iter);
    gtk_tree_path_free(path);
}
