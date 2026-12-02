#define main zedit_gui_main
#include "../src/gtk.c"
#undef main
#include <stdio.h>
#include <inttypes.h>
static const char *path;
static gboolean startup_only;
static gint64 paint_start;
static gboolean finish_startup(gpointer unused) {
    (void)unused;
    gtk_widget_destroy(window);
    return G_SOURCE_REMOVE;
}
static gboolean first_draw(GtkWidget *w, cairo_t *cr, gpointer unused) {
    (void)w;
    (void)cr;
    (void)unused;
    if (paint_start) {
        printf("%s: %.3f ms\n", startup_only ? "startup to first editor paint" : "first paint",
               (g_get_monotonic_time() - paint_start) / 1000.0);
        if (startup_only) g_idle_add(finish_startup, NULL);
        paint_start = 0;
    }
    return FALSE;
}
static gboolean observe_startup(gpointer unused) {
    (void)unused;
    if (editor) {
        g_signal_connect_after(editor, "draw", G_CALLBACK(first_draw), NULL);
        gtk_widget_queue_draw(editor);
    } else {
        g_timeout_add(1, observe_startup, NULL);
    }
    return G_SOURCE_REMOVE;
}
static double ms(gint64 start) { return (g_get_monotonic_time() - start) / 1000.0; }
static void settle(void) {
    for (int i = 0; i < 5; i++) {
        while (gtk_events_pending())
            gtk_main_iteration();
        g_usleep(20000);
    }
}
static gboolean measure(gpointer unused) {
    (void)unused;
    char error[256];
    gint64 t = g_get_monotonic_time();
    ze_archive *a = ze_open(path, error, sizeof(error));
    if (!a) {
        fprintf(stderr, "%s\n", error);
        gtk_widget_destroy(window);
        return G_SOURCE_REMOVE;
    }
    printf("parse: %.3f ms, entries: %zu\n", ms(t), a->count);
    for (size_t i = 0; i < a->count; i++) {
        t = g_get_monotonic_time();
        char *s = ze_text(a, i, error, sizeof(error));
        printf("read[%zu]: %.3f ms, bytes: %" PRIu64 ", text: %s\n", i, ms(t), a->entries[i].size,
               s ? "yes" : "no");
        free(s);
    }
    ze_close(a);
    t = g_get_monotonic_time();
    paint_start = t;
    g_signal_connect_after(editor, "draw", G_CALLBACK(first_draw), NULL);
    open_path(path);
    printf("open_path: %.3f ms\n", ms(t));
    t = g_get_monotonic_time();
    settle();
    printf("initial layout (+100ms wait): %.3f ms\n", ms(t));
    for (size_t i = 1; i < archive->count; i++) {
        t = g_get_monotonic_time();
        ze_entry_list_select(list,(int)i);
        double select = ms(t);
        settle();
        printf("select[%zu]: %.3f ms; including layout (+100ms wait): %.3f ms\n", i, select, ms(t));
    }
    t = g_get_monotonic_time();
    ze_entry_list_select(list,0);
    double back = ms(t);
    settle();
    printf("return_to_first: %.3f ms; including layout (+100ms wait): %.3f ms\n", back, ms(t));
    GtkTextIter end;
    gtk_text_buffer_get_end_iter(buffer, &end);
    t = g_get_monotonic_time();
    gtk_text_buffer_insert(buffer, &end, "x", 1);
    printf("insert: %.3f ms\n", ms(t));
    t = g_get_monotonic_time();
    snapshot();
    printf("undo_snapshot: %.3f ms\n", ms(t));
    stop_timer();
    gtk_widget_destroy(window);
    return G_SOURCE_REMOVE;
}
int main(int argc, char **argv) {
    if (argc < 2 || argc > 4)
        return 2;
    path = argv[1];
    char *args[] = {argv[0], NULL, NULL, NULL};
    for (int i = 2; i < argc; i++) {
        if (!strcmp(argv[i], "--startup-only")) startup_only = TRUE;
        else if (!strcmp(argv[i], "--native-text-view")) args[1] = argv[i];
        else return 2;
    }
    int gui_argc = args[1] ? 2 : 1;
    if (startup_only) {
        args[gui_argc++] = argv[1];
        paint_start = g_get_monotonic_time();
        g_idle_add_full(G_PRIORITY_HIGH, observe_startup, NULL, NULL);
    } else {
        g_timeout_add(100, measure, NULL);
    }
    return zedit_gui_main(gui_argc, args);
}
