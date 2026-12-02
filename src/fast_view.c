#include "fast_view.h"
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

enum { LINE_CACHE_SIZE = 128, LINE_CACHE_MAX_BYTES = 2048 };
typedef struct {
    int line;
    PangoLayout *layout;
} CachedLine;

/* GtkTextBuffer owns the complete document. Pango only sees visible lines. */
typedef struct {
    GtkDrawingArea parent;
    GtkTextBuffer *buffer;
    GtkIMContext *im;
    GtkAdjustment *horizontal, *vertical;
    GtkScrollablePolicy hpolicy, vpolicy;
    PangoFontDescription *font;
    CachedLine lines[LINE_CACHE_SIZE];
    int line_height, char_width, last_count, last_lines, preferred_x;
    double content_width, drag_x, drag_y;
    gboolean editable, dragging;
    guint drag_timer;
    gchar *preedit;
    PangoAttrList *preedit_attrs;
    int preedit_cursor;
} ZeFastView;
typedef struct {
    GtkDrawingAreaClass parent;
} ZeFastViewClass;
G_DEFINE_TYPE_WITH_CODE(ZeFastView, ze_fast_view, GTK_TYPE_DRAWING_AREA,
                        G_IMPLEMENT_INTERFACE(GTK_TYPE_SCROLLABLE, NULL))
enum { PROP_0, PROP_HADJUSTMENT, PROP_VADJUSTMENT, PROP_HPOLICY, PROP_VPOLICY };
#define VIEW(w) ((ZeFastView *)(w))
#define MARGIN 12

static void clear_lines(ZeFastView *v) {
    for (size_t i = 0; i < G_N_ELEMENTS(v->lines); i++)
        g_clear_object(&v->lines[i].layout);
}

static PangoLayout *line_layout(ZeFastView *v, int line, char **text_out) {
    CachedLine *cached = &v->lines[(unsigned)line % LINE_CACHE_SIZE];
    if (cached->layout && cached->line == line) {
        if (text_out)
            *text_out = g_strdup(pango_layout_get_text(cached->layout));
        return g_object_ref(cached->layout);
    }
    GtkTextIter a, b;
    gtk_text_buffer_get_iter_at_line(v->buffer, &a, line);
    b = a;
    if (!gtk_text_iter_ends_line(&b))
        gtk_text_iter_forward_to_line_end(&b);
    char *text = gtk_text_buffer_get_text(v->buffer, &a, &b, TRUE);
    PangoLayout *layout = gtk_widget_create_pango_layout(GTK_WIDGET(v), text);
    pango_layout_set_font_description(layout, v->font);
    pango_layout_set_single_paragraph_mode(layout, TRUE);
    PangoTabArray *tabs = pango_tab_array_new(1, TRUE);
    pango_tab_array_set_tab(tabs, 0, PANGO_TAB_LEFT, v->char_width * 8);
    pango_layout_set_tabs(layout, tabs);
    pango_tab_array_free(tabs);
    if (gtk_text_iter_get_line_index(&b) <= LINE_CACHE_MAX_BYTES) {
        g_set_object(&cached->layout, layout);
        cached->line = line;
    }
    if (text_out)
        *text_out = text;
    else
        g_free(text);
    return layout;
}
static void configure(ZeFastView *v) {
    double w = MAX(1, gtk_widget_get_allocated_width(GTK_WIDGET(v)));
    double h = MAX(1, gtk_widget_get_allocated_height(GTK_WIDGET(v)));
    double height = (double)gtk_text_buffer_get_line_count(v->buffer) * v->line_height + MARGIN * 2;
    double width = MAX(w, v->content_width + MARGIN * 2);
    gtk_adjustment_configure(v->horizontal,
                             CLAMP(gtk_adjustment_get_value(v->horizontal), 0, width - w), 0, width,
                             v->char_width, w * .9, w);
    gtk_adjustment_configure(v->vertical,
                             CLAMP(gtk_adjustment_get_value(v->vertical), 0, MAX(0, height - h)), 0,
                             MAX(height, h), v->line_height, h * .9, h);
}
static void measure_width(ZeFastView *v, const char *text) {
    size_t col = 0, max = 0;
    const unsigned char *p = (const unsigned char *)text;
    const unsigned char *end = p + strlen(text);
    while (p < end) {
        if (end - p >= 8) {
            uint64_t bytes;
            memcpy(&bytes, p, 8);
            const uint64_t printable = UINT64_C(0x2020202020202020);
            if (!(bytes & UINT64_C(0x8080808080808080)) &&
                ((bytes | (bytes >> 1)) & printable) == printable) {
                p += 8;
                col += 8;
                continue;
            }
        }
        unsigned c = *p++;
        if (c == '\n') {
            max = MAX(max, col);
            col = 0;
        } else if (c == '\t')
            col = (col / 8 + 1) * 8;
        else if (c < 128)
            col++;
        else {
            const char *unicode = (const char *)(p - 1);
            col += g_unichar_iswide(g_utf8_get_char(unicode)) ? 2 : 1;
            p = (const unsigned char *)g_utf8_next_char(unicode);
        }
    }
    v->content_width = (double)MAX(max, col) * v->char_width;
}
static void full_width(ZeFastView *v) {
    GtkTextIter a, b;
    gtk_text_buffer_get_bounds(v->buffer, &a, &b);
    char *text = gtk_text_buffer_get_text(v->buffer, &a, &b, TRUE);
    measure_width(v, text);
    g_free(text);
}
static void caret(ZeFastView *v, GtkTextIter *iter, int *x, int *y) {
    gtk_text_buffer_get_iter_at_mark(v->buffer, iter, gtk_text_buffer_get_insert(v->buffer));
    PangoLayout *layout = line_layout(v, gtk_text_iter_get_line(iter), NULL);
    PangoRectangle strong;
    pango_layout_get_cursor_pos(layout, gtk_text_iter_get_line_index(iter), &strong, NULL);
    *x = strong.x / PANGO_SCALE + MARGIN;
    *y = gtk_text_iter_get_line(iter) * v->line_height + MARGIN;
    g_object_unref(layout);
}
static void reveal(ZeFastView *v) {
    GtkTextIter it;
    int x, y;
    caret(v, &it, &x, &y);
    double vx = gtk_adjustment_get_value(v->horizontal), vy = gtk_adjustment_get_value(v->vertical);
    int width = gtk_widget_get_allocated_width(GTK_WIDGET(v)),
        height = gtk_widget_get_allocated_height(GTK_WIDGET(v));
    if (x < vx + MARGIN)
        gtk_adjustment_set_value(v->horizontal, MAX(0, x - MARGIN));
    else if (x + v->char_width > vx + width - MARGIN)
        gtk_adjustment_set_value(v->horizontal, x + v->char_width - width + MARGIN);
    if (y < vy)
        gtk_adjustment_set_value(v->vertical, MAX(0, y - MARGIN));
    else if (y + v->line_height > vy + height)
        gtk_adjustment_set_value(v->vertical, y + v->line_height - height);
    GdkRectangle r = {x - (int)gtk_adjustment_get_value(v->horizontal),
                      y - (int)gtk_adjustment_get_value(v->vertical), v->char_width,
                      v->line_height};
    gtk_im_context_set_cursor_location(v->im, &r);
}
static void mark_changed(GtkTextBuffer *buffer, GtkTextIter *iter, GtkTextMark *mark,
                         gpointer data) {
    (void)buffer;
    (void)iter;
    (void)mark;
    gtk_widget_queue_draw(GTK_WIDGET(data));
}
static void invalidate_lines(ZeFastView *v, int first, int last) {
    for (size_t i = 0; i < G_N_ELEMENTS(v->lines); i++) {
        CachedLine *cached = &v->lines[i];
        if (cached->line >= first && cached->line <= last)
            g_clear_object(&cached->layout);
    }
}

static void before_insert(GtkTextBuffer *buffer, GtkTextIter *at, char *text, int bytes,
                          gpointer data) {
    (void)buffer;
    (void)text;
    (void)bytes;
    int line = gtk_text_iter_get_line(at);
    invalidate_lines(VIEW(data), line - 1, line + 1);
}

static void before_delete(GtkTextBuffer *buffer, GtkTextIter *from, GtkTextIter *to,
                          gpointer data) {
    (void)buffer;
    invalidate_lines(VIEW(data), gtk_text_iter_get_line(from) - 1, gtk_text_iter_get_line(to) + 1);
}

static void text_changed(GtkTextBuffer *buffer, gpointer data) {
    ZeFastView *v = VIEW(data);
    int lines = gtk_text_buffer_get_line_count(buffer);
    if (lines != v->last_lines)
        clear_lines(v);
    v->last_lines = lines;
    int count = gtk_text_buffer_get_char_count(buffer);
    if (abs(count - v->last_count) > 4096 || count == 0)
        full_width(v);
    else {
        GtkTextIter it;
        gtk_text_buffer_get_iter_at_mark(buffer, &it, gtk_text_buffer_get_insert(buffer));
        PangoLayout *layout = line_layout(v, gtk_text_iter_get_line(&it), NULL);
        int width;
        pango_layout_get_pixel_size(layout, &width, NULL);
        g_object_unref(layout);
        v->content_width = MAX(v->content_width, width);
    }
    v->last_count = count;
    configure(v);
    reveal(v);
    gtk_widget_queue_draw(GTK_WIDGET(v));
}
static void adjustment_changed(GtkAdjustment *a, gpointer data) {
    (void)a;
    gtk_widget_queue_draw(GTK_WIDGET(data));
}
static void set_adjustment(ZeFastView *v, GtkAdjustment **slot, GtkAdjustment *a) {
    if (*slot == a)
        return;
    if (*slot) {
        g_signal_handlers_disconnect_by_data(*slot, v);
        g_object_unref(*slot);
    }
    *slot = g_object_ref_sink(a ? a : GTK_ADJUSTMENT(gtk_adjustment_new(0, 0, 1, 1, 1, 1)));
    g_signal_connect(*slot, "value-changed", G_CALLBACK(adjustment_changed), v);
}
static void set_property(GObject *object, guint id, const GValue *value, GParamSpec *pspec) {
    ZeFastView *v = VIEW(object);
    switch (id) {
    case PROP_HADJUSTMENT:
        set_adjustment(v, &v->horizontal, g_value_get_object(value));
        break;
    case PROP_VADJUSTMENT:
        set_adjustment(v, &v->vertical, g_value_get_object(value));
        break;
    case PROP_HPOLICY:
        v->hpolicy = g_value_get_enum(value);
        break;
    case PROP_VPOLICY:
        v->vpolicy = g_value_get_enum(value);
        break;
    default:
        G_OBJECT_WARN_INVALID_PROPERTY_ID(object, id, pspec);
        return;
    }
    if (v->buffer && v->horizontal && v->vertical)
        configure(v);
}
static void get_property(GObject *object, guint id, GValue *value, GParamSpec *pspec) {
    ZeFastView *v = VIEW(object);
    switch (id) {
    case PROP_HADJUSTMENT:
        g_value_set_object(value, v->horizontal);
        break;
    case PROP_VADJUSTMENT:
        g_value_set_object(value, v->vertical);
        break;
    case PROP_HPOLICY:
        g_value_set_enum(value, v->hpolicy);
        break;
    case PROP_VPOLICY:
        g_value_set_enum(value, v->vpolicy);
        break;
    default:
        G_OBJECT_WARN_INVALID_PROPERTY_ID(object, id, pspec);
    }
}
static void style_updated(GtkWidget *widget) {
    GTK_WIDGET_CLASS(ze_fast_view_parent_class)->style_updated(widget);
    ZeFastView *v = VIEW(widget);
    PangoFontDescription *font = NULL;
    gtk_style_context_get(gtk_widget_get_style_context(widget), GTK_STATE_FLAG_NORMAL, "font",
                          &font, NULL);
    pango_font_description_set_family(font, "monospace");
    if (v->font && pango_font_description_equal(v->font, font)) {
        pango_font_description_free(font);
        return;
    }
    if (v->font)
        pango_font_description_free(v->font);
    v->font = font;
    clear_lines(v);
    PangoContext *context = gtk_widget_get_pango_context(widget);
    PangoFontMetrics *metrics =
        pango_context_get_metrics(context, v->font, pango_context_get_language(context));
    v->line_height = MAX(1, (pango_font_metrics_get_ascent(metrics) +
                             pango_font_metrics_get_descent(metrics) + PANGO_SCALE - 1) /
                                    PANGO_SCALE +
                                3);
    v->char_width =
        MAX(1, (pango_font_metrics_get_approximate_digit_width(metrics) + PANGO_SCALE - 1) /
                   PANGO_SCALE);
    pango_font_metrics_unref(metrics);
    if (v->buffer && v->horizontal && v->vertical) {
        full_width(v);
        configure(v);
    }
}
static void size_allocate(GtkWidget *widget, GtkAllocation *allocation) {
    GTK_WIDGET_CLASS(ze_fast_view_parent_class)->size_allocate(widget, allocation);
    configure(VIEW(widget));
}
static void preferred_width(GtkWidget *w, gint *minimum, gint *natural) {
    (void)w;
    *minimum = 80;
    *natural = 640;
}
static void preferred_height(GtkWidget *w, gint *minimum, gint *natural) {
    (void)w;
    *minimum = 60;
    *natural = 480;
}
static gboolean draw(GtkWidget *widget, cairo_t *cr) {
    ZeFastView *v = VIEW(widget);
    GtkStyleContext *style = gtk_widget_get_style_context(widget);
    int width = gtk_widget_get_allocated_width(widget),
        height = gtk_widget_get_allocated_height(widget);
    gtk_render_background(style, cr, 0, 0, width, height);
    GdkRGBA color;
    gtk_style_context_get_color(style, gtk_widget_get_state_flags(widget), &color);
    double hx = gtk_adjustment_get_value(v->horizontal), vy = gtk_adjustment_get_value(v->vertical);
    int first = MAX(0, (int)((vy - MARGIN) / v->line_height));
    int last =
        MIN(gtk_text_buffer_get_line_count(v->buffer) - 1, (int)((vy + height) / v->line_height));
    GtkTextIter sa, sb;
    gboolean selection = gtk_text_buffer_get_selection_bounds(v->buffer, &sa, &sb);
    for (int row = first; row <= last; row++) {
        PangoLayout *layout = line_layout(v, row, NULL);
        double x = MARGIN - hx, y = MARGIN + (double)row * v->line_height - vy;
        gdk_cairo_set_source_rgba(cr, &color);
        cairo_move_to(cr, x, y);
        pango_cairo_show_layout(cr, layout);
        if (selection && gtk_text_iter_get_line(&sa) <= row && gtk_text_iter_get_line(&sb) >= row) {
            int start = gtk_text_iter_get_line(&sa) < row ? 0 : gtk_text_iter_get_line_index(&sa);
            int end = gtk_text_iter_get_line(&sb) > row ? (int)strlen(pango_layout_get_text(layout))
                                                        : gtk_text_iter_get_line_index(&sb);
            int *ranges = NULL, n = 0;
            PangoLayoutLine *line = pango_layout_get_line_readonly(layout, 0);
            if (line && end > start)
                pango_layout_line_get_x_ranges(line, start, end, &ranges, &n);
            cairo_set_source_rgb(cr, .18, .36, .65);
            for (int j = 0; j < n; j++)
                cairo_rectangle(cr, x + (double)ranges[j * 2] / PANGO_SCALE, y,
                                (double)(ranges[j * 2 + 1] - ranges[j * 2]) / PANGO_SCALE,
                                v->line_height);
            if (gtk_text_iter_get_line(&sb) > row) {
                int pixels;
                pango_layout_get_pixel_size(layout, &pixels, NULL);
                cairo_rectangle(cr, x + pixels, y, v->char_width, v->line_height);
            }
            cairo_fill(cr);
            cairo_save(cr);
            for (int j = 0; j < n; j++)
                cairo_rectangle(cr, x + (double)ranges[j * 2] / PANGO_SCALE, y,
                                (double)(ranges[j * 2 + 1] - ranges[j * 2]) / PANGO_SCALE,
                                v->line_height);
            cairo_clip(cr);
            cairo_set_source_rgb(cr, 1, 1, 1);
            cairo_move_to(cr, x, y);
            pango_cairo_show_layout(cr, layout);
            cairo_restore(cr);
            g_free(ranges);
        }
        g_object_unref(layout);
    }
    if (gtk_widget_has_focus(widget)) {
        GtkTextIter it;
        int x, y;
        caret(v, &it, &x, &y);
        gdk_cairo_set_source_rgba(cr, &color);
        cairo_set_line_width(cr, 1);
        cairo_move_to(cr, x - hx + .5, y - vy + 1);
        cairo_line_to(cr, x - hx + .5, y - vy + v->line_height - 1);
        cairo_stroke(cr);
        if (v->preedit && *v->preedit) {
            PangoLayout *layout = gtk_widget_create_pango_layout(widget, v->preedit);
            pango_layout_set_font_description(layout, v->font);
            pango_layout_set_attributes(layout, v->preedit_attrs);
            int pw, ph;
            pango_layout_get_pixel_size(layout, &pw, &ph);
            gtk_render_background(style, cr, x - hx, y - vy, pw + 2, MAX(ph, v->line_height));
            gdk_cairo_set_source_rgba(cr, &color);
            cairo_move_to(cr, x - hx, y - vy);
            pango_cairo_show_layout(cr, layout);
            g_object_unref(layout);
        }
        GdkRectangle r = {x - (int)hx, y - (int)vy, v->char_width, v->line_height};
        gtk_im_context_set_cursor_location(v->im, &r);
    }
    return FALSE;
}
static void insert(ZeFastView *v, const char *text) {
    if (!v->editable)
        return;
    gtk_text_buffer_begin_user_action(v->buffer);
    gtk_text_buffer_delete_selection(v->buffer, TRUE, TRUE);
    gtk_text_buffer_insert_at_cursor(v->buffer, text, -1);
    gtk_text_buffer_end_user_action(v->buffer);
    v->preferred_x = -1;
    reveal(v);
}
static void im_commit(GtkIMContext *im, const char *text, gpointer data) {
    (void)im;
    insert(VIEW(data), text);
}
static void im_preedit(GtkIMContext *im, gpointer data) {
    ZeFastView *v = VIEW(data);
    g_free(v->preedit);
    if (v->preedit_attrs)
        pango_attr_list_unref(v->preedit_attrs);
    gtk_im_context_get_preedit_string(im, &v->preedit, &v->preedit_attrs, &v->preedit_cursor);
    gtk_widget_queue_draw(GTK_WIDGET(v));
}
static gboolean im_surrounding(GtkIMContext *im, gpointer data) {
    ZeFastView *v = VIEW(data);
    GtkTextIter a, b, it;
    gtk_text_buffer_get_iter_at_mark(v->buffer, &it, gtk_text_buffer_get_insert(v->buffer));
    a = it;
    gtk_text_iter_set_line_offset(&a, 0);
    b = it;
    if (!gtk_text_iter_ends_line(&b))
        gtk_text_iter_forward_to_line_end(&b);
    char *text = gtk_text_buffer_get_text(v->buffer, &a, &b, TRUE);
    gtk_im_context_set_surrounding(im, text, -1, gtk_text_iter_get_line_index(&it));
    g_free(text);
    return TRUE;
}
static gboolean im_delete(GtkIMContext *im, int offset, int count, gpointer data) {
    (void)im;
    ZeFastView *v = VIEW(data);
    if (!v->editable)
        return FALSE;
    GtkTextIter a, b;
    gtk_text_buffer_get_iter_at_mark(v->buffer, &a, gtk_text_buffer_get_insert(v->buffer));
    gtk_text_iter_forward_chars(&a, offset);
    b = a;
    gtk_text_iter_forward_chars(&b, count);
    gtk_text_buffer_begin_user_action(v->buffer);
    gtk_text_buffer_delete(v->buffer, &a, &b);
    gtk_text_buffer_end_user_action(v->buffer);
    reveal(v);
    return TRUE;
}
static void move_to(ZeFastView *v, GtkTextIter *it, gboolean extend) {
    gtk_im_context_reset(v->im);
    if (extend) {
        GtkTextIter anchor;
        gtk_text_buffer_get_iter_at_mark(v->buffer, &anchor,
                                         gtk_text_buffer_get_selection_bound(v->buffer));
        gtk_text_buffer_select_range(v->buffer, it, &anchor);
    } else
        gtk_text_buffer_place_cursor(v->buffer, it);
}
static void at_pixel(ZeFastView *v, double x, double y, GtkTextIter *it) {
    int row = CLAMP((int)((y + gtk_adjustment_get_value(v->vertical) - MARGIN) / v->line_height), 0,
                    gtk_text_buffer_get_line_count(v->buffer) - 1);
    PangoLayout *layout = line_layout(v, row, NULL);
    int index, trailing;
    pango_layout_xy_to_index(
        layout, (int)((x + gtk_adjustment_get_value(v->horizontal) - MARGIN) * PANGO_SCALE), 0,
        &index, &trailing);
    gtk_text_buffer_get_iter_at_line_index(v->buffer, it, row, index);
    while (trailing-- && !gtk_text_iter_ends_line(it))
        gtk_text_iter_forward_char(it);
    g_object_unref(layout);
}
static gboolean key_press(GtkWidget *widget, GdkEventKey *event) {
    ZeFastView *v = VIEW(widget);
    guint key = gdk_keyval_to_lower(event->keyval);
    gboolean control = (event->state & GDK_CONTROL_MASK) && !(event->state & GDK_MOD1_MASK);
    gboolean shift = event->state & GDK_SHIFT_MASK;
    GtkClipboard *clipboard = gtk_widget_get_clipboard(widget, GDK_SELECTION_CLIPBOARD);
    if (control) {
        if (key == GDK_KEY_c) {
            gtk_text_buffer_copy_clipboard(v->buffer, clipboard);
            return TRUE;
        }
        if (key == GDK_KEY_x) {
            gtk_text_buffer_cut_clipboard(v->buffer, clipboard, v->editable);
            return TRUE;
        }
        if (key == GDK_KEY_v) {
            gtk_text_buffer_paste_clipboard(v->buffer, clipboard, NULL, v->editable);
            return TRUE;
        }
        if (key == GDK_KEY_a) {
            GtkTextIter a, b;
            gtk_text_buffer_get_bounds(v->buffer, &a, &b);
            gtk_text_buffer_select_range(v->buffer, &b, &a);
            return TRUE;
        }
        if (key == GDK_KEY_z || key == GDK_KEY_y || key == GDK_KEY_o || key == GDK_KEY_s ||
            key == GDK_KEY_f || key == GDK_KEY_h || key == GDK_KEY_d || key == GDK_KEY_g)
            return FALSE;
    }
    if (v->editable && gtk_im_context_filter_keypress(v->im, event))
        return TRUE;
    GtkTextIter it, a, b;
    gtk_text_buffer_get_iter_at_mark(v->buffer, &it, gtk_text_buffer_get_insert(v->buffer));
    gboolean selected = gtk_text_buffer_get_selection_bounds(v->buffer, &a, &b);
    gboolean movement = TRUE, vertical = FALSE;
    switch (event->keyval) {
    case GDK_KEY_Left:
    case GDK_KEY_KP_Left:
        if (selected && !shift && !control)
            it = a;
        else if (control)
            gtk_text_iter_backward_word_start(&it);
        else
            gtk_text_iter_backward_cursor_position(&it);
        break;
    case GDK_KEY_Right:
    case GDK_KEY_KP_Right:
        if (selected && !shift && !control)
            it = b;
        else if (control)
            gtk_text_iter_forward_word_end(&it);
        else
            gtk_text_iter_forward_cursor_position(&it);
        break;
    case GDK_KEY_Home:
    case GDK_KEY_KP_Home:
        if (control)
            gtk_text_buffer_get_start_iter(v->buffer, &it);
        else
            gtk_text_iter_set_line_offset(&it, 0);
        break;
    case GDK_KEY_End:
    case GDK_KEY_KP_End:
        if (control)
            gtk_text_buffer_get_end_iter(v->buffer, &it);
        else if (!gtk_text_iter_ends_line(&it))
            gtk_text_iter_forward_to_line_end(&it);
        break;
    case GDK_KEY_Up:
    case GDK_KEY_KP_Up:
    case GDK_KEY_Down:
    case GDK_KEY_KP_Down:
    case GDK_KEY_Page_Up:
    case GDK_KEY_KP_Page_Up:
    case GDK_KEY_Page_Down:
    case GDK_KEY_KP_Page_Down: {
        int x, y;
        caret(v, &it, &x, &y);
        if (v->preferred_x < 0)
            v->preferred_x = x;
        int delta = (event->keyval == GDK_KEY_Up || event->keyval == GDK_KEY_KP_Up ||
                     event->keyval == GDK_KEY_Page_Up || event->keyval == GDK_KEY_KP_Page_Up)
                        ? -1
                        : 1;
        if (event->keyval == GDK_KEY_Page_Up || event->keyval == GDK_KEY_KP_Page_Up ||
            event->keyval == GDK_KEY_Page_Down || event->keyval == GDK_KEY_KP_Page_Down)
            delta *= MAX(1, gtk_widget_get_allocated_height(widget) / v->line_height - 1);
        at_pixel(v, v->preferred_x - gtk_adjustment_get_value(v->horizontal),
                 y + (double)delta * v->line_height - gtk_adjustment_get_value(v->vertical), &it);
        vertical = TRUE;
        break;
    }
    default:
        movement = FALSE;
    }
    if (movement) {
        move_to(v, &it, shift);
        if (!vertical)
            v->preferred_x = -1;
        reveal(v);
        return TRUE;
    }
    if (event->keyval == GDK_KEY_BackSpace || event->keyval == GDK_KEY_Delete ||
        event->keyval == GDK_KEY_KP_Delete) {
        if (!v->editable)
            return TRUE;
        gtk_text_buffer_begin_user_action(v->buffer);
        if (!gtk_text_buffer_delete_selection(v->buffer, TRUE, TRUE)) {
            a = it;
            b = it;
            if (event->keyval == GDK_KEY_BackSpace) {
                if (control)
                    gtk_text_iter_backward_word_start(&a);
                else
                    gtk_text_iter_backward_cursor_position(&a);
            } else {
                if (control)
                    gtk_text_iter_forward_word_end(&b);
                else
                    gtk_text_iter_forward_cursor_position(&b);
            }
            gtk_text_buffer_delete(v->buffer, &a, &b);
        }
        gtk_text_buffer_end_user_action(v->buffer);
        v->preferred_x = -1;
        reveal(v);
        return TRUE;
    }
    if (event->keyval == GDK_KEY_Return || event->keyval == GDK_KEY_KP_Enter) {
        insert(v, "\n");
        return TRUE;
    }
    if (event->keyval == GDK_KEY_Tab || event->keyval == GDK_KEY_ISO_Left_Tab) {
        insert(v, "\t");
        return TRUE;
    }
    gunichar c = gdk_keyval_to_unicode(event->keyval);
    if (!control && !(event->state & GDK_MOD1_MASK) && c >= 32 && !g_unichar_iscntrl(c)) {
        char text[8] = {0};
        g_unichar_to_utf8(c, text);
        insert(v, text);
        return TRUE;
    }
    return FALSE;
}
static gboolean key_release(GtkWidget *widget, GdkEventKey *event) {
    return VIEW(widget)->editable ? gtk_im_context_filter_keypress(VIEW(widget)->im, event) : FALSE;
}
static gboolean drag_tick(gpointer data) {
    ZeFastView *v = VIEW(data);
    if (!v->dragging) {
        v->drag_timer = 0;
        return G_SOURCE_REMOVE;
    }
    int h = gtk_widget_get_allocated_height(GTK_WIDGET(v));
    double delta = v->drag_y < 0 ? v->drag_y : v->drag_y > h ? v->drag_y - h : 0;
    if (delta) {
        gtk_adjustment_set_value(v->vertical, gtk_adjustment_get_value(v->vertical) + delta * .4);
        GtkTextIter it;
        at_pixel(v, v->drag_x, v->drag_y, &it);
        move_to(v, &it, TRUE);
    }
    return G_SOURCE_CONTINUE;
}
static void menu_action(GtkMenuItem *item, gpointer data) {
    ZeFastView *v = VIEW(data);
    int action = GPOINTER_TO_INT(g_object_get_data(G_OBJECT(item), "action"));
    GtkClipboard *clipboard = gtk_widget_get_clipboard(GTK_WIDGET(v), GDK_SELECTION_CLIPBOARD);
    if (action == 1)
        gtk_text_buffer_cut_clipboard(v->buffer, clipboard, v->editable);
    else if (action == 2)
        gtk_text_buffer_copy_clipboard(v->buffer, clipboard);
    else if (action == 3)
        gtk_text_buffer_paste_clipboard(v->buffer, clipboard, NULL, v->editable);
    else {
        GtkTextIter a, b;
        gtk_text_buffer_get_bounds(v->buffer, &a, &b);
        gtk_text_buffer_select_range(v->buffer, &b, &a);
    }
}
static void popup(ZeFastView *v, GdkEvent *event) {
    GtkWidget *menu = gtk_menu_new();
    const char *labels[] = {"Cut", "Copy", "Paste", "Select All"};
    for (int i = 0; i < 4; i++) {
        GtkWidget *item = gtk_menu_item_new_with_label(labels[i]);
        g_object_set_data(G_OBJECT(item), "action", GINT_TO_POINTER(i + 1));
        g_signal_connect(item, "activate", G_CALLBACK(menu_action), v);
        gtk_menu_shell_append(GTK_MENU_SHELL(menu), item);
        if ((i == 0 || i == 2) && !v->editable)
            gtk_widget_set_sensitive(item, FALSE);
    }
    gtk_menu_attach_to_widget(GTK_MENU(menu), GTK_WIDGET(v), NULL);
    g_signal_connect_swapped(menu, "selection-done", G_CALLBACK(gtk_widget_destroy), menu);
    gtk_widget_show_all(menu);
    gtk_menu_popup_at_pointer(GTK_MENU(menu), event);
}
static gboolean popup_menu(GtkWidget *widget) {
    popup(VIEW(widget), NULL);
    return TRUE;
}
static gboolean button_press(GtkWidget *widget, GdkEventButton *event) {
    ZeFastView *v = VIEW(widget);
    if (event->button == 3) {
        popup(v, (GdkEvent *)event);
        return TRUE;
    }
    if (event->button != 1 && event->button != 2)
        return FALSE;
    gtk_widget_grab_focus(widget);
    GtkTextIter it;
    at_pixel(v, event->x, event->y, &it);
    v->preferred_x = -1;
    if (event->button == 2) {
        move_to(v, &it, FALSE);
        gtk_text_buffer_paste_clipboard(
            v->buffer, gtk_widget_get_clipboard(widget, GDK_SELECTION_PRIMARY), NULL, v->editable);
        return TRUE;
    }
    if (event->type == GDK_2BUTTON_PRESS || event->type == GDK_3BUTTON_PRESS) {
        GtkTextIter a = it, b = it;
        if (event->type == GDK_3BUTTON_PRESS) {
            gtk_text_iter_set_line_offset(&a, 0);
            gtk_text_iter_forward_line(&b);
        } else {
            if (!gtk_text_iter_starts_word(&a))
                gtk_text_iter_backward_word_start(&a);
            if (!gtk_text_iter_ends_word(&b))
                gtk_text_iter_forward_word_end(&b);
        }
        gtk_text_buffer_select_range(v->buffer, &b, &a);
    } else
        move_to(v, &it, (event->state & GDK_SHIFT_MASK) != 0);
    v->dragging = TRUE;
    v->drag_x = event->x;
    v->drag_y = event->y;
    if (!v->drag_timer)
        v->drag_timer = g_timeout_add(30, drag_tick, v);
    return TRUE;
}
static gboolean button_release(GtkWidget *widget, GdkEventButton *event) {
    ZeFastView *v = VIEW(widget);
    if (event->button != 1)
        return FALSE;
    v->dragging = FALSE;
    if (v->drag_timer) {
        g_source_remove(v->drag_timer);
        v->drag_timer = 0;
    }
    return TRUE;
}
static gboolean motion(GtkWidget *widget, GdkEventMotion *event) {
    ZeFastView *v = VIEW(widget);
    if (!v->dragging)
        return FALSE;
    v->drag_x = event->x;
    v->drag_y = event->y;
    GtkTextIter it;
    at_pixel(v, event->x, event->y, &it);
    move_to(v, &it, TRUE);
    return TRUE;
}
static gboolean scroll(GtkWidget *widget, GdkEventScroll *event) {
    ZeFastView *v = VIEW(widget);
    double x = 0, y = 0;
    if (!gdk_event_get_scroll_deltas((GdkEvent *)event, &x, &y)) {
        if (event->direction == GDK_SCROLL_UP)
            y = -1;
        else if (event->direction == GDK_SCROLL_DOWN)
            y = 1;
        else if (event->direction == GDK_SCROLL_LEFT)
            x = -1;
        else if (event->direction == GDK_SCROLL_RIGHT)
            x = 1;
    }
    if (event->state & GDK_SHIFT_MASK) {
        x = y;
        y = 0;
    }
    gtk_adjustment_set_value(v->vertical,
                             gtk_adjustment_get_value(v->vertical) + y * v->line_height * 3);
    gtk_adjustment_set_value(v->horizontal,
                             gtk_adjustment_get_value(v->horizontal) + x * v->char_width * 6);
    return TRUE;
}
static gboolean focus_in(GtkWidget *widget, GdkEventFocus *event) {
    (void)event;
    gtk_im_context_focus_in(VIEW(widget)->im);
    gtk_widget_queue_draw(widget);
    return FALSE;
}
static gboolean focus_out(GtkWidget *widget, GdkEventFocus *event) {
    (void)event;
    gtk_im_context_focus_out(VIEW(widget)->im);
    gtk_widget_queue_draw(widget);
    return FALSE;
}
static void realize(GtkWidget *widget) {
    GTK_WIDGET_CLASS(ze_fast_view_parent_class)->realize(widget);
    gtk_im_context_set_client_window(VIEW(widget)->im, gtk_widget_get_window(widget));
    gtk_text_buffer_add_selection_clipboard(
        VIEW(widget)->buffer, gtk_widget_get_clipboard(widget, GDK_SELECTION_PRIMARY));
    GdkCursor *cursor = gdk_cursor_new_from_name(gtk_widget_get_display(widget), "text");
    if (cursor) {
        gdk_window_set_cursor(gtk_widget_get_window(widget), cursor);
        g_object_unref(cursor);
    }
}
static void unrealize(GtkWidget *widget) {
    ZeFastView *v = VIEW(widget);
    gtk_im_context_set_client_window(v->im, NULL);
    gtk_text_buffer_remove_selection_clipboard(
        v->buffer, gtk_widget_get_clipboard(widget, GDK_SELECTION_PRIMARY));
    if (v->drag_timer) {
        g_source_remove(v->drag_timer);
        v->drag_timer = 0;
    }
    GTK_WIDGET_CLASS(ze_fast_view_parent_class)->unrealize(widget);
}
static void dispose(GObject *object) {
    ZeFastView *v = VIEW(object);
    clear_lines(v);
    if (v->drag_timer) {
        g_source_remove(v->drag_timer);
        v->drag_timer = 0;
    }
    if (v->buffer)
        g_signal_handlers_disconnect_by_data(v->buffer, v);
    if (v->horizontal)
        g_signal_handlers_disconnect_by_data(v->horizontal, v);
    if (v->vertical)
        g_signal_handlers_disconnect_by_data(v->vertical, v);
    g_clear_object(&v->buffer);
    g_clear_object(&v->horizontal);
    g_clear_object(&v->vertical);
    g_clear_object(&v->im);
    G_OBJECT_CLASS(ze_fast_view_parent_class)->dispose(object);
}
static void finalize(GObject *object) {
    ZeFastView *v = VIEW(object);
    g_free(v->preedit);
    if (v->preedit_attrs)
        pango_attr_list_unref(v->preedit_attrs);
    if (v->font)
        pango_font_description_free(v->font);
    G_OBJECT_CLASS(ze_fast_view_parent_class)->finalize(object);
}
static void ze_fast_view_class_init(ZeFastViewClass *klass) {
    GObjectClass *object = G_OBJECT_CLASS(klass);
    GtkWidgetClass *widget = GTK_WIDGET_CLASS(klass);
    object->set_property = set_property;
    object->get_property = get_property;
    object->dispose = dispose;
    object->finalize = finalize;
    g_object_class_override_property(object, PROP_HADJUSTMENT, "hadjustment");
    g_object_class_override_property(object, PROP_VADJUSTMENT, "vadjustment");
    g_object_class_override_property(object, PROP_HPOLICY, "hscroll-policy");
    g_object_class_override_property(object, PROP_VPOLICY, "vscroll-policy");
    gtk_widget_class_set_css_name(widget, "textview");
    widget->draw = draw;
    widget->size_allocate = size_allocate;
    widget->style_updated = style_updated;
    widget->get_preferred_width = preferred_width;
    widget->get_preferred_height = preferred_height;
    widget->key_press_event = key_press;
    widget->key_release_event = key_release;
    widget->button_press_event = button_press;
    widget->button_release_event = button_release;
    widget->motion_notify_event = motion;
    widget->scroll_event = scroll;
    widget->popup_menu = popup_menu;
    widget->focus_in_event = focus_in;
    widget->focus_out_event = focus_out;
    widget->realize = realize;
    widget->unrealize = unrealize;
}
static void connect_buffer_signals(ZeFastView *v) {
    v->last_lines = gtk_text_buffer_get_line_count(v->buffer);
    g_signal_connect(v->buffer, "insert-text", G_CALLBACK(before_insert), v);
    g_signal_connect(v->buffer, "delete-range", G_CALLBACK(before_delete), v);
    g_signal_connect(v->buffer, "changed", G_CALLBACK(text_changed), v);
    g_signal_connect(v->buffer, "mark-set", G_CALLBACK(mark_changed), v);
}

static void ze_fast_view_init(ZeFastView *v) {
    v->line_height = 20;
    v->char_width = 9;
    v->preferred_x = -1;
    v->editable = TRUE;
    v->buffer = gtk_text_buffer_new(NULL);
    v->im = gtk_im_multicontext_new();
    set_adjustment(v, &v->horizontal, NULL);
    set_adjustment(v, &v->vertical, NULL);
    connect_buffer_signals(v);
    g_signal_connect(v->im, "commit", G_CALLBACK(im_commit), v);
    g_signal_connect(v->im, "preedit-changed", G_CALLBACK(im_preedit), v);
    g_signal_connect(v->im, "retrieve-surrounding", G_CALLBACK(im_surrounding), v);
    g_signal_connect(v->im, "delete-surrounding", G_CALLBACK(im_delete), v);
    gtk_widget_set_can_focus(GTK_WIDGET(v), TRUE);
    atk_object_set_role(gtk_widget_get_accessible(GTK_WIDGET(v)), ATK_ROLE_TEXT);
    gtk_widget_add_events(GTK_WIDGET(v), GDK_BUTTON_PRESS_MASK | GDK_BUTTON_RELEASE_MASK |
                                             GDK_POINTER_MOTION_MASK | GDK_KEY_PRESS_MASK |
                                             GDK_KEY_RELEASE_MASK | GDK_FOCUS_CHANGE_MASK |
                                             GDK_SCROLL_MASK | GDK_SMOOTH_SCROLL_MASK);
    gtk_style_context_add_class(gtk_widget_get_style_context(GTK_WIDGET(v)), "view");
}
GtkWidget *ze_fast_view_new(void) { return g_object_new(ze_fast_view_get_type(), NULL); }
GtkTextBuffer *ze_fast_view_buffer(GtkWidget *widget) { return VIEW(widget)->buffer; }
void ze_fast_view_set_editable(GtkWidget *widget, gboolean editable) {
    ZeFastView *v = VIEW(widget);
    v->editable = editable;
    gtk_im_context_reset(v->im);
    gtk_widget_queue_draw(widget);
}

void ze_fast_view_scroll_to_cursor(GtkWidget *widget) { reveal(VIEW(widget)); }

void ze_fast_view_set_buffer(GtkWidget *widget, GtkTextBuffer *buffer, const char *initial_text) {
    ZeFastView *v = VIEW(widget);
    if (v->buffer == buffer)
        return;
    gtk_im_context_reset(v->im);
    v->preferred_x = -1;
    clear_lines(v);
    double *columns = g_new(double, 1);
    *columns = v->content_width / v->char_width;
    g_object_set_data_full(G_OBJECT(v->buffer), "ze-fast-columns", columns, g_free);
    if (gtk_widget_get_realized(widget))
        gtk_text_buffer_remove_selection_clipboard(
            v->buffer, gtk_widget_get_clipboard(widget, GDK_SELECTION_PRIMARY));
    g_signal_handlers_disconnect_by_data(v->buffer, v);
    g_object_unref(v->buffer);
    v->buffer = g_object_ref(buffer);
    connect_buffer_signals(v);
    if (gtk_widget_get_realized(widget))
        gtk_text_buffer_add_selection_clipboard(
            buffer, gtk_widget_get_clipboard(widget, GDK_SELECTION_PRIMARY));
    columns = g_object_get_data(G_OBJECT(buffer), "ze-fast-columns");
    if (columns)
        v->content_width = *columns * v->char_width;
    else if (initial_text)
        measure_width(v, initial_text);
    else
        full_width(v);
    v->last_count = gtk_text_buffer_get_char_count(buffer);
    configure(v);
    reveal(v);
    gtk_widget_queue_draw(widget);
}
