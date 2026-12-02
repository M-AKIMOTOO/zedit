#include "../src/fast_view.c"
#include <stdlib.h>
static GtkWidget *window, *widget;
static ZeFastView *view;
static void reset(const char *text) {
    ze_fast_view_set_editable(widget, TRUE);
    gtk_text_buffer_set_text(view->buffer, text, -1);
    GtkTextIter it;
    gtk_text_buffer_get_start_iter(view->buffer, &it);
    gtk_text_buffer_place_cursor(view->buffer, &it);
    view->preferred_x = -1;
    gtk_adjustment_set_value(view->horizontal, 0);
    gtk_adjustment_set_value(view->vertical, 0);
}
static char *contents(void) {
    GtkTextIter a, b;
    gtk_text_buffer_get_bounds(view->buffer, &a, &b);
    return gtk_text_buffer_get_text(view->buffer, &a, &b, TRUE);
}
static void expect(const char *expected) {
    char *text = contents();
    g_assert_cmpstr(text, ==, expected);
    g_free(text);
}
static void key(guint value, GdkModifierType state) {
    GdkEvent *event = gdk_event_new(GDK_KEY_PRESS);
    event->key.window = g_object_ref(gtk_widget_get_window(widget));
    event->key.send_event = TRUE;
    event->key.keyval = value;
    event->key.state = state;
    /* A real keyboard device keeps GtkIMMulticontext's event handling path active. */
    GdkSeat *seat = gdk_display_get_default_seat(gtk_widget_get_display(widget));
    gdk_event_set_device(event, gdk_seat_get_keyboard(seat));
    gtk_widget_event(widget, event);
    gdk_event_free(event);
}
static GtkTextIter cursor(void) {
    GtkTextIter it;
    gtk_text_buffer_get_iter_at_mark(view->buffer, &it, gtk_text_buffer_get_insert(view->buffer));
    return it;
}
static void test_unicode(void) {
    reset("");
    g_signal_emit_by_name(view->im, "commit", "日本語😀");
    expect("日本語😀");
    key(GDK_KEY_BackSpace, 0);
    expect("日本語");
    key(GDK_KEY_Home, 0);
    key(GDK_KEY_Delete, 0);
    expect("本語");
    key(GDK_KEY_a, GDK_CONTROL_MASK);
    g_signal_emit_by_name(view->im, "commit", "é");
    expect("é");
    reset("a\xcc\x81");
    key(GDK_KEY_End, 0);
    key(GDK_KEY_Left, 0);
    GtkTextIter it = cursor();
    g_assert_cmpint(gtk_text_iter_get_offset(&it), ==, 0);
}
static void test_keyboard(void) {
    reset("one\ntwo");
    key(GDK_KEY_End, GDK_CONTROL_MASK);
    key(GDK_KEY_Return, 0);
    key(GDK_KEY_Tab, 0);
    key(GDK_KEY_x, 0);
    expect("one\ntwo\n\tx");
    key(GDK_KEY_Home, GDK_CONTROL_MASK);
    key(GDK_KEY_Right, GDK_SHIFT_MASK);
    key(GDK_KEY_X, 0);
    expect("Xne\ntwo\n\tx");
    key(GDK_KEY_End, GDK_CONTROL_MASK);
    key(GDK_KEY_BackSpace, GDK_CONTROL_MASK);
    expect("Xne\ntwo\n\t");
    key(GDK_KEY_Home, GDK_CONTROL_MASK);
    key(GDK_KEY_Delete, GDK_CONTROL_MASK);
    expect("\ntwo\n\t");
}
static void test_vertical(void) {
    reset("123456789\nx\n123456789");
    GtkTextIter it;
    gtk_text_buffer_get_iter_at_line_offset(view->buffer, &it, 0, 8);
    gtk_text_buffer_place_cursor(view->buffer, &it);
    key(GDK_KEY_Down, 0);
    it = cursor();
    g_assert_cmpint(gtk_text_iter_get_line(&it), ==, 1);
    g_assert_cmpint(gtk_text_iter_get_line_offset(&it), ==, 1);
    key(GDK_KEY_Down, 0);
    it = cursor();
    g_assert_cmpint(gtk_text_iter_get_line(&it), ==, 2);
    g_assert_cmpint(gtk_text_iter_get_line_offset(&it), ==, 8);
    key(GDK_KEY_Up, GDK_SHIFT_MASK);
    GtkTextIter a, b;
    g_assert_cmpint(gtk_text_buffer_get_selection_bounds(view->buffer, &a, &b), !=, FALSE);
}
static void test_empty_and_tabs(void) {
    reset("one\n\nthree\n");
    char *text;
    PangoLayout *layout = line_layout(view, 1, &text);
    g_assert_cmpstr(text, ==, "");
    g_free(text);
    g_object_unref(layout);
    layout = line_layout(view, 3, &text);
    g_assert_cmpstr(text, ==, "");
    g_free(text);
    g_object_unref(layout);
    GtkTextIter changed;
    gtk_text_buffer_get_iter_at_line(view->buffer, &changed, 1);
    gtk_text_buffer_insert(view->buffer, &changed, "new", -1);
    layout = line_layout(view, 1, NULL);
    g_assert_cmpstr(pango_layout_get_text(layout), ==, "new");
    g_object_unref(layout);
    gtk_text_buffer_get_start_iter(view->buffer, &changed);
    gtk_text_buffer_insert(view->buffer, &changed, "\n", -1);
    layout = line_layout(view, 1, NULL);
    g_assert_cmpstr(pango_layout_get_text(layout), ==, "one");
    g_object_unref(layout);
    reset("a\tb");
    GtkTextIter it;
    gtk_text_buffer_get_iter_at_line_index(view->buffer, &it, 0, 2);
    gtk_text_buffer_place_cursor(view->buffer, &it);
    int x, y;
    caret(view, &it, &x, &y);
    g_assert_cmpint(x, >=, MARGIN + view->char_width * 7);
    at_pixel(view, x, y, &it);
    g_assert_cmpint(gtk_text_iter_get_line_index(&it), ==, 2);
}
static void test_read_only(void) {
    reset("unchanged");
    ze_fast_view_set_editable(widget, FALSE);
    key(GDK_KEY_a, GDK_CONTROL_MASK);
    key(GDK_KEY_Delete, 0);
    g_signal_emit_by_name(view->im, "commit", "changed");
    expect("unchanged");
    ze_fast_view_set_editable(widget, TRUE);
}
static void wait_events(void) {
    for (int i = 0; i < 20; i++) {
        while (gtk_events_pending())
            gtk_main_iteration();
        g_usleep(5000);
    }
}
static void test_clipboard(void) {
    reset("copy 日本語");
    key(GDK_KEY_a, GDK_CONTROL_MASK);
    key(GDK_KEY_c, GDK_CONTROL_MASK);
    key(GDK_KEY_End, GDK_CONTROL_MASK);
    key(GDK_KEY_Return, 0);
    key(GDK_KEY_v, GDK_CONTROL_MASK);
    wait_events();
    expect("copy 日本語\ncopy 日本語");
    key(GDK_KEY_a, GDK_CONTROL_MASK);
    key(GDK_KEY_x, GDK_CONTROL_MASK);
    expect("");
    key(GDK_KEY_v, GDK_CONTROL_MASK);
    wait_events();
    expect("copy 日本語\ncopy 日本語");
}
static void test_scrolling_and_draw(void) {
    GString *text = g_string_new(NULL);
    for (int i = 0; i < 30000; i++)
        g_string_append_printf(text, "%05d\t日本語\tvisible lines only\n", i);
    reset(text->str);
    g_string_free(text, TRUE);
    key(GDK_KEY_End, GDK_CONTROL_MASK);
    g_assert_cmpfloat(gtk_adjustment_get_value(view->vertical), >, 0);
    GtkTextIter it;
    at_pixel(view, 20, 20, &it);
    g_assert_cmpint(gtk_text_iter_get_line(&it), >, 29000);
    cairo_surface_t *surface = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, 800, 500);
    cairo_t *cr = cairo_create(surface);
    draw(widget, cr);
    g_assert_cmpint(cairo_status(cr), ==, CAIRO_STATUS_SUCCESS);
    cairo_destroy(cr);
    cairo_surface_destroy(surface);
    key(GDK_KEY_Home, GDK_CONTROL_MASK);
    g_assert_cmpfloat(gtk_adjustment_get_value(view->vertical), ==, 0);
    GdkEvent *event = gdk_event_new(GDK_SCROLL);
    event->scroll.direction = GDK_SCROLL_DOWN;
    scroll(widget, &event->scroll);
    gdk_event_free(event);
    g_assert_cmpfloat(gtk_adjustment_get_value(view->vertical), >, 0);
}
static void test_mouse_selection(void) {
    reset("first\nsecond\nthird");
    GdkEvent *e = gdk_event_new(GDK_BUTTON_PRESS);
    e->button.button = 1;
    e->button.x = MARGIN;
    e->button.y = MARGIN + view->line_height;
    button_press(widget, &e->button);
    GtkTextIter it = cursor();
    g_assert_cmpint(gtk_text_iter_get_line(&it), ==, 1);
    GdkEvent *motion_event = gdk_event_new(GDK_MOTION_NOTIFY);
    motion_event->motion.x = MARGIN + view->char_width * 3;
    motion_event->motion.y = MARGIN + view->line_height;
    motion(widget, &motion_event->motion);
    e->button.type = GDK_BUTTON_RELEASE;
    button_release(widget, &e->button);
    GtkTextIter a, b;
    g_assert_cmpint(gtk_text_buffer_get_selection_bounds(view->buffer, &a, &b), !=, FALSE);
    char *selected = gtk_text_buffer_get_text(view->buffer, &a, &b, TRUE);
    g_assert_cmpstr(selected, ==, "sec");
    g_free(selected);
    gdk_event_free(motion_event);
    gdk_event_free(e);
}
static void test_surrounding(void) {
    reset("日本語\nnext");
    GtkTextIter it;
    gtk_text_buffer_get_iter_at_line_offset(view->buffer, &it, 0, 2);
    gtk_text_buffer_place_cursor(view->buffer, &it);
    g_assert_cmpint(im_surrounding(view->im, view), !=, FALSE);
    g_assert_cmpint(im_delete(view->im, -1, 1, view), !=, FALSE);
    expect("日語\nnext");
}
int main(int argc, char **argv) {
    gtk_test_init(&argc, &argv, NULL);
    window = gtk_window_new(GTK_WINDOW_TOPLEVEL);
    gtk_window_set_default_size(GTK_WINDOW(window), 800, 500);
    GtkWidget *scroll = gtk_scrolled_window_new(NULL, NULL);
    widget = ze_fast_view_new();
    view = VIEW(widget);
    gtk_container_add(GTK_CONTAINER(scroll), widget);
    gtk_container_add(GTK_CONTAINER(window), scroll);
    gtk_widget_show_all(window);
    gtk_widget_grab_focus(widget);
    wait_events();
    g_test_add_func("/fast-view/unicode-ime", test_unicode);
    g_test_add_func("/fast-view/keyboard", test_keyboard);
    g_test_add_func("/fast-view/vertical", test_vertical);
    g_test_add_func("/fast-view/empty-lines-tabs", test_empty_and_tabs);
    g_test_add_func("/fast-view/read-only", test_read_only);
    g_test_add_func("/fast-view/clipboard", test_clipboard);
    g_test_add_func("/fast-view/scroll-draw", test_scrolling_and_draw);
    g_test_add_func("/fast-view/mouse-selection", test_mouse_selection);
    g_test_add_func("/fast-view/ime-surrounding", test_surrounding);
    int result = g_test_run();
    const char *snapshot = getenv("ZEDIT_VIEW_SCREENSHOT");
    if (snapshot) {
        reset("zedit — ZIP text editor\n"
              "\n"
              "row\tname\tvalue\n"
              "1\t日本語\t123.456\n"
              "2\tcafé / 😀\t789.012\n"
              "\n"
              "Only visible lines are laid out and drawn.\n"
              "Selection, clipboard, keyboard navigation and IME use GtkTextBuffer.\n");
        GtkTextIter a, b;
        gtk_text_buffer_get_iter_at_line_offset(view->buffer, &a, 3, 2);
        gtk_text_buffer_get_iter_at_line_offset(view->buffer, &b, 3, 5);
        gtk_text_buffer_select_range(view->buffer, &b, &a);
        wait_events();
        int w = gtk_widget_get_allocated_width(window), h = gtk_widget_get_allocated_height(window);
        cairo_surface_t *surface = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, w, h);
        cairo_t *cr = cairo_create(surface);
        gtk_widget_draw(window, cr);
        g_assert_cmpint(cairo_surface_write_to_png(surface, snapshot), ==, CAIRO_STATUS_SUCCESS);
        cairo_destroy(cr);
        cairo_surface_destroy(surface);
    }
    gtk_widget_destroy(window);
    return result;
}
