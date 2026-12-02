#define _POSIX_C_SOURCE 200809L
#include <gtk/gtk.h>
#include <glib/gstdio.h>
#include <stdlib.h>
#include <string.h>
#include "zip.h"
#include "search.h"
#include "entry_list.h"
#include "vim_mode.h"
#include "terminal.h"
#include "cli.h"
#include "fast_view.h"

static GtkWidget *window,*list,*editor,*status,*save_button,*save_as_button;
static GtkTextBuffer *buffer,*empty_buffer;
typedef struct {GtkTextBuffer *buffer;gulong handler;guint64 used;int index,bom,newline;} CachedBuffer;
static GPtrArray *buffer_cache;
static guint64 cache_clock;
static ze_archive *archive;
static int active=-1,loading,buffer_dirty;
static GPtrArray *history;
typedef struct {
    int offset, chars;
    gboolean inserted;
    char *text;
} Edit;
typedef struct {
    GPtrArray *edits;
    size_t bytes;
    int insert_before, bound_before, insert_after, bound_after;
} EditGroup;
static EditGroup *pending;
static guint history_pos;
static size_t history_bytes;
static gboolean history_overflow;
#define HISTORY_LIMIT (16u * 1024u * 1024u)
static guint history_timer;
static gboolean native_editor;
static void use_buffer(GtkTextBuffer *next,const char *initial_text) {
    buffer=next;
    if(native_editor)gtk_text_view_set_buffer(GTK_TEXT_VIEW(editor),next);
    else ze_fast_view_set_buffer(editor,next,initial_text);
}
static void cached_free(gpointer data) {
    CachedBuffer *cached=data;if(!cached)return;
    g_signal_handler_disconnect(cached->buffer,cached->handler);
    g_object_unref(cached->buffer);g_free(cached);
}
static guint cache_slot(int index) {
    for (guint i = 0; i < buffer_cache->len; i++) {
        CachedBuffer *cached = g_ptr_array_index(buffer_cache, i);
        if (cached->index == index) return i;
    }
    return buffer_cache->len;
}
static CachedBuffer *cached_buffer(int index) {
    guint slot = cache_slot(index);
    return slot < buffer_cache->len ? g_ptr_array_index(buffer_cache, slot) : NULL;
}
static void trim_cache(int keep) {
    for(;;) {
        size_t weight=0;guint64 oldest=G_MAXUINT64;int victim=-1;
        for(guint i=0;i<buffer_cache->len;i++) {
            CachedBuffer *cached=g_ptr_array_index(buffer_cache,i);
            weight+=(size_t)gtk_text_buffer_get_char_count(cached->buffer)*4+
                (size_t)gtk_text_buffer_get_line_count(cached->buffer)*128+4096;
            if(cached->index!=keep&&cached->used<oldest){oldest=cached->used;victim=(int)i;}
        }
        if((buffer_cache->len<=8&&weight<=64u*1024u*1024u)||victim<0)return;
        g_ptr_array_remove_index_fast(buffer_cache,(guint)victim);
    }
}


static void editor_editable(gboolean editable) {
    if(native_editor)gtk_text_view_set_editable(GTK_TEXT_VIEW(editor),editable);
    else ze_fast_view_set_editable(editor,editable);
}

static void report(const char *message) {
    GtkWidget *d=gtk_message_dialog_new(GTK_WINDOW(window),GTK_DIALOG_MODAL,
        GTK_MESSAGE_ERROR,GTK_BUTTONS_CLOSE,"%s",message);
    gtk_dialog_run(GTK_DIALOG(d));gtk_widget_destroy(d);
}
static char *buffer_text(void) {
    GtkTextIter a,b;gtk_text_buffer_get_bounds(buffer,&a,&b);
    return gtk_text_buffer_get_text(buffer,&a,&b,FALSE);
}
static void title(void) {
    char *name=archive?g_path_get_basename(archive->path):g_strdup("ZIP text editor");
    char *s=g_strdup_printf("%s%s — zedit",buffer_dirty||ze_dirty(archive)?"* ":"",name);
    gtk_window_set_title(GTK_WINDOW(window),s);g_free(s);g_free(name);
    gtk_widget_set_sensitive(save_button,archive!=NULL);
    gtk_widget_set_sensitive(save_as_button,archive!=NULL);
}
static int commit(void) {
    if(!archive||active<0||!buffer_dirty)return 1;
    char error[256];char *s=buffer_text();
    int ok=ze_set_text(archive,(size_t)active,s,error,sizeof(error));g_free(s);
    if(!ok) {report(error);return 0;}
    buffer_dirty=0;ze_entry_list_changed(list,active);title();return 1;
}
static void edit_free(gpointer data) {
    Edit *edit=data;
    g_free(edit->text);g_free(edit);
}
static void group_free(gpointer data) {
    EditGroup *group=data;
    if(!group)return;
    g_ptr_array_unref(group->edits);g_free(group);
}
static void reset_history(void) {
    g_clear_pointer(&pending,group_free);
    g_ptr_array_set_size(history,0);
    history_pos=0;history_bytes=0;history_overflow=FALSE;
}
static void selection_offsets(int *insert,int *bound) {
    GtkTextIter it;
    gtk_text_buffer_get_iter_at_mark(buffer,&it,gtk_text_buffer_get_insert(buffer));
    *insert=gtk_text_iter_get_offset(&it);
    gtk_text_buffer_get_iter_at_mark(buffer,&it,gtk_text_buffer_get_selection_bound(buffer));
    *bound=gtk_text_iter_get_offset(&it);
}
static void record_edit(GtkTextIter *at,int chars,gboolean inserted,char *text,size_t bytes) {
    size_t cost=bytes+1+sizeof(Edit)+2*sizeof(gpointer);
    if(cost>HISTORY_LIMIT||(pending&&pending->bytes>HISTORY_LIMIT-cost)) {
        reset_history();history_overflow=TRUE;g_free(text);return;
    }
    if(!pending) {
        pending=g_new0(EditGroup,1);
        pending->edits=g_ptr_array_new_with_free_func(edit_free);
        selection_offsets(&pending->insert_before,&pending->bound_before);
    }
    Edit *edit=g_new(Edit,1);
    *edit=(Edit){gtk_text_iter_get_offset(at),chars,inserted,text};
    g_ptr_array_add(pending->edits,edit);
    pending->bytes+=cost;
}
static void record_insert(GtkTextBuffer *b,GtkTextIter *at,char *text,int bytes,gpointer unused) {
    (void)unused;
    if(b!=buffer||loading||active<0||history_overflow||!bytes)return;
    if((size_t)bytes>=HISTORY_LIMIT) {reset_history();history_overflow=TRUE;return;}
    record_edit(at,(int)g_utf8_strlen(text,bytes),TRUE,g_strndup(text,(size_t)bytes),(size_t)bytes);
}
static void record_delete(GtkTextBuffer *b,GtkTextIter *from,GtkTextIter *to,gpointer unused) {
    (void)unused;
    if(b!=buffer||loading||active<0||history_overflow)return;
    int chars=gtk_text_iter_get_offset(to)-gtk_text_iter_get_offset(from);
    if(!chars)return;
    if((size_t)chars>=HISTORY_LIMIT) {reset_history();history_overflow=TRUE;return;}
    char *text=gtk_text_buffer_get_text(b,from,to,TRUE);
    record_edit(from,chars,FALSE,text,strlen(text));
}
static void snapshot(void) {
    history_overflow=FALSE;
    if(!pending)return;
    selection_offsets(&pending->insert_after,&pending->bound_after);
    while(history->len>history_pos) {
        EditGroup *redo=g_ptr_array_index(history,history->len-1);
        history_bytes-=redo->bytes;
        g_ptr_array_remove_index(history,history->len-1);
    }
    history_bytes+=pending->bytes;
    g_ptr_array_add(history,g_steal_pointer(&pending));
    while(history->len>64||history_bytes>HISTORY_LIMIT) {
        EditGroup *oldest=g_ptr_array_index(history,0);
        history_bytes-=oldest->bytes;
        g_ptr_array_remove_index(history,0);
    }
    history_pos=history->len;
}
static gboolean snapshot_later(gpointer ignored) {
    (void)ignored;history_timer=0;snapshot();return G_SOURCE_REMOVE;
}
static void stop_timer(void) {if(history_timer) {g_source_remove(history_timer);history_timer=0;}}
static void changed(GtkTextBuffer *b,gpointer unused) {
    if(loading)return;
    if(b!=buffer) {
        size_t i=GPOINTER_TO_SIZE(unused);
        if(i&&archive&&i-1<archive->count) {
            GtkTextIter a,z;gtk_text_buffer_get_bounds(b,&a,&z);
            char *text=gtk_text_buffer_get_text(b,&a,&z,TRUE),error[256];
            if(!ze_set_text(archive,i-1,text,error,sizeof(error)))report(error);
            g_free(text);ze_entry_list_changed(list,(int)i-1);title();
        }
        return;
    }
    if(active<0)return;
    if(!buffer_dirty) {buffer_dirty=1;title();}
    stop_timer();history_timer=g_timeout_add(350,snapshot_later,NULL);
}
static void replay_edit(const Edit *edit,gboolean redo) {
    GtkTextIter from,to;
    gtk_text_buffer_get_iter_at_offset(buffer,&from,edit->offset);
    if(edit->inserted==redo)gtk_text_buffer_insert(buffer,&from,edit->text,-1);
    else {
        gtk_text_buffer_get_iter_at_offset(buffer,&to,edit->offset+edit->chars);
        gtk_text_buffer_delete(buffer,&from,&to);
    }
}
static void undo(int direction) {
    if(active<0)return;
    stop_timer();snapshot();
    gboolean redo=direction>0;
    if(redo?history_pos==history->len:history_pos==0)return;
    guint index=redo?history_pos:history_pos-1;
    EditGroup *group=g_ptr_array_index(history,index);
    history_pos=redo?index+1:index;
    loading=1;
    for(guint i=0;i<group->edits->len;i++) {
        guint edit_index=redo?i:group->edits->len-1-i;
        replay_edit(g_ptr_array_index(group->edits,edit_index),redo);
    }
    GtkTextIter insert,bound;
    gtk_text_buffer_get_iter_at_offset(buffer,&insert,redo?group->insert_after:group->insert_before);
    gtk_text_buffer_get_iter_at_offset(buffer,&bound,redo?group->bound_after:group->bound_before);
    gtk_text_buffer_select_range(buffer,&insert,&bound);
    loading=0;buffer_dirty=1;title();
    if(native_editor)gtk_text_view_scroll_mark_onscreen(GTK_TEXT_VIEW(editor),gtk_text_buffer_get_insert(buffer));
    else ze_fast_view_scroll_to_cursor(editor);
}
static void selected(GtkTreeSelection *selection,gpointer unused) {
    (void)selection;(void)unused;if(loading)return;
    if(!commit()) {
        loading=1;
        ze_entry_list_select(list,active);
        loading=0;return;
    }
    stop_timer();loading=1;active=-1;reset_history();
    char error[256]="No entry selected.",*text=NULL;
    int index=ze_entry_list_selected(list);
    CachedBuffer *cached=archive&&index>=0?cached_buffer(index):NULL;
    if(!cached&&archive&&index>=0) {
        text=ze_text(archive,(size_t)index,error,sizeof(error));
        if(text) {
            cached=g_new0(CachedBuffer,1);cached->buffer=gtk_text_buffer_new(NULL);
            gtk_text_buffer_set_text(cached->buffer,text,-1);
            cached->bom=archive->entries[index].bom;cached->newline=archive->entries[index].newline;
            g_signal_connect(cached->buffer,"insert-text",G_CALLBACK(record_insert),NULL);
            g_signal_connect(cached->buffer,"delete-range",G_CALLBACK(record_delete),NULL);
            cached->handler=g_signal_connect(cached->buffer,"changed",G_CALLBACK(changed),GSIZE_TO_POINTER((size_t)index+1));
            cached->index=index;g_ptr_array_add(buffer_cache,cached);
        }
    }
    if(cached) {
        active=index;cached->used=++cache_clock;use_buffer(cached->buffer,text);
        free(text);
        ze_entry *f=&archive->entries[index];
        char *s=g_strdup_printf("%s  ·  UTF-8%s  ·  %s",f->name,cached->bom?" BOM":"",cached->newline==1?"CRLF":cached->newline==2?"CR":"LF");
        gtk_label_set_text(GTK_LABEL(status),s);g_free(s);trim_cache(index);
    } else {
        use_buffer(empty_buffer,NULL);gtk_text_buffer_set_text(buffer,"",-1);
        gtk_label_set_text(GTK_LABEL(status),index>=0?error:"Open a ZIP and choose a text file.");
    }
    editor_editable(active>=0);
    buffer_dirty=0;loading=0;title();
}
static int save_zip(int as) {
    if(!archive||!commit())return 0;
    char *path=NULL;
    if(as) {
        GtkWidget *d=gtk_file_chooser_dialog_new("Save ZIP as",GTK_WINDOW(window),
            GTK_FILE_CHOOSER_ACTION_SAVE,"Cancel",GTK_RESPONSE_CANCEL,"Save",GTK_RESPONSE_ACCEPT,NULL);
        gtk_file_chooser_set_do_overwrite_confirmation(GTK_FILE_CHOOSER(d),TRUE);
        char *base=g_path_get_basename(archive->path);gtk_file_chooser_set_current_name(GTK_FILE_CHOOSER(d),base);g_free(base);
        if(gtk_dialog_run(GTK_DIALOG(d))==GTK_RESPONSE_ACCEPT)path=gtk_file_chooser_get_filename(GTK_FILE_CHOOSER(d));
        gtk_widget_destroy(d);if(!path)return 0;
    } else path=g_strdup(archive->path);
    char error[256];int ok=ze_save(archive,path,error,sizeof(error));g_free(path);
    if(!ok) {report(error);return 0;}
    buffer_dirty=0;gtk_widget_queue_draw(list);
    title();return 1;
}
static int can_leave(void) {
    if(!buffer_dirty&&!ze_dirty(archive))return 1;
    GtkWidget *d=gtk_message_dialog_new(GTK_WINDOW(window),GTK_DIALOG_MODAL,
        GTK_MESSAGE_QUESTION,GTK_BUTTONS_NONE,"Save changes to the ZIP?");
    gtk_dialog_add_buttons(GTK_DIALOG(d),"Cancel",GTK_RESPONSE_CANCEL,"Discard",GTK_RESPONSE_REJECT,
        "Save",GTK_RESPONSE_ACCEPT,NULL);
    int r=gtk_dialog_run(GTK_DIALOG(d));gtk_widget_destroy(d);
    return r==GTK_RESPONSE_REJECT||(r==GTK_RESPONSE_ACCEPT&&save_zip(0));
}
static void open_path(const char *path) {
    if(!can_leave())return;
    char error[256];ze_archive *next=ze_open(path,error,sizeof(error));
    if(!next) {report(error);return;}
    stop_timer();reset_history();loading=1;use_buffer(empty_buffer,NULL);g_ptr_array_set_size(buffer_cache,0);
    ze_entry_list_set_archive(list,next);
    ze_close(archive);archive=next;
    active=-1;buffer_dirty=0;gtk_text_buffer_set_text(buffer,"",-1);editor_editable(FALSE);loading=0;
    title();
    gtk_label_set_text(GTK_LABEL(status),"Choose an entry. UTF-8 text, up to 32 MiB per entry.");
    for(size_t i=0;i<archive->count;i++)if(!archive->entries[i].directory) {
        ze_entry_list_select(list,(int)i);break;
    }
}
static void open_clicked(GtkWidget *w,gpointer unused) {
    (void)w;(void)unused;
    GtkWidget *d=gtk_file_chooser_dialog_new("Open ZIP",GTK_WINDOW(window),GTK_FILE_CHOOSER_ACTION_OPEN,
        "Cancel",GTK_RESPONSE_CANCEL,"Open",GTK_RESPONSE_ACCEPT,NULL);
    GtkFileFilter *filter=gtk_file_filter_new();gtk_file_filter_set_name(filter,"ZIP archives");
    gtk_file_filter_add_pattern(filter,"*.zip");gtk_file_filter_add_pattern(filter,"*.ZIP");
    gtk_file_chooser_add_filter(GTK_FILE_CHOOSER(d),filter);
    filter=gtk_file_filter_new();gtk_file_filter_set_name(filter,"All files");gtk_file_filter_add_pattern(filter,"*");
    gtk_file_chooser_add_filter(GTK_FILE_CHOOSER(d),filter);
    char *path=NULL;
    if(gtk_dialog_run(GTK_DIALOG(d))==GTK_RESPONSE_ACCEPT)path=gtk_file_chooser_get_filename(GTK_FILE_CHOOSER(d));
    gtk_widget_destroy(d);if(path) {open_path(path);g_free(path);}
}
static void save_clicked(GtkWidget *w,gpointer as) {(void)w;save_zip(GPOINTER_TO_INT(as));}
static gboolean closing(GtkWidget *w,GdkEvent *event,gpointer unused) {(void)w;(void)event;(void)unused;return !can_leave();}

static GtkWidget *search_bar,*find_entry,*replace_entry,*replace_box,*search_info,*search_scope;
static void editor_reveal(void) {
    if(native_editor)gtk_text_view_scroll_mark_onscreen(GTK_TEXT_VIEW(editor),gtk_text_buffer_get_insert(buffer));
    else ze_fast_view_scroll_to_cursor(editor);
}
static gboolean search_iter(GtkTextIter *start,const char *query,gboolean backwards,
                            GtkTextIter *a,GtkTextIter *b) {
    return backwards?gtk_text_iter_backward_search(start,query,GTK_TEXT_SEARCH_TEXT_ONLY,a,b,NULL):
        gtk_text_iter_forward_search(start,query,GTK_TEXT_SEARCH_TEXT_ONLY,a,b,NULL);
}
static gboolean archive_scope(void) {
    return gtk_combo_box_get_active(GTK_COMBO_BOX(search_scope))==1;
}
static gboolean find_archive_entry(const char *query,gboolean backwards,GtkTextIter *a,GtkTextIter *b) {
    if(!archive||!archive->count)return FALSE;
    int count=(int)archive->count;
    int start=active;
    if(start<0) {
        start=ze_entry_list_selected(list);
        if(start<0)start=backwards?0:count-1;
    }
    int index=start;
    for(int step=0;step<count;step++) {
        if(backwards)index=index==0?count-1:index-1;
        else index=index==count-1?0:index+1;
        if(index==active)break;
        char *text=ze_text(archive,(size_t)index,NULL,0);
        if(!text)continue;
        const char *match=backwards?g_strrstr(text,query):strstr(text,query);
        if(!match) {free(text);continue;}
        int offset=(int)g_utf8_pointer_to_offset(text,match);
        free(text);
        ze_entry_list_select(list,index);
        if(active!=index)return FALSE;
        gtk_text_buffer_get_iter_at_offset(buffer,a,offset);
        gtk_text_buffer_get_iter_at_offset(buffer,b,offset+(int)g_utf8_strlen(query,-1));
        return TRUE;
    }
    return FALSE;
}
static gboolean find_text(gboolean backwards) {
    if(!find_entry)return FALSE;
    const char *query=gtk_entry_get_text(GTK_ENTRY(find_entry));
    if(!*query||(!archive_scope()&&active<0))return FALSE;
    GtkTextIter a,b,start;
    gboolean found=FALSE;
    if(active>=0) {
        if(gtk_text_buffer_get_selection_bounds(buffer,&a,&b))start=backwards?a:b;
        else gtk_text_buffer_get_iter_at_mark(buffer,&start,gtk_text_buffer_get_insert(buffer));
        found=search_iter(&start,query,backwards,&a,&b);
    }
    if(!found&&archive_scope())found=find_archive_entry(query,backwards,&a,&b);
    if(!found&&active>=0) {
        if(backwards)gtk_text_buffer_get_end_iter(buffer,&start);
        else gtk_text_buffer_get_start_iter(buffer,&start);
        found=search_iter(&start,query,backwards,&a,&b);
    }
    if(found){gtk_text_buffer_select_range(buffer,&b,&a);editor_reveal();}
    gtk_label_set_text(GTK_LABEL(search_info),found?"":"No matches");
    return found;
}
static void find_clicked(GtkWidget *w,gpointer previous) {(void)w;find_text(GPOINTER_TO_INT(previous));}
static void action_begin(void) {stop_timer();snapshot();gtk_text_buffer_begin_user_action(buffer);}
static void action_end(void) {gtk_text_buffer_end_user_action(buffer);stop_timer();snapshot();editor_reveal();}
static void replace_one(GtkWidget *w,gpointer unused) {
    (void)w;(void)unused;
    const char *query=gtk_entry_get_text(GTK_ENTRY(find_entry));
    if(!*query)return;
    GtkTextIter a,b;gboolean matches=FALSE;
    if(active>=0&&gtk_text_buffer_get_selection_bounds(buffer,&a,&b)) {
        char *text=gtk_text_buffer_get_text(buffer,&a,&b,TRUE);matches=!strcmp(text,query);g_free(text);
    }
    if(!matches&&!find_text(FALSE))return;
    gtk_text_buffer_get_selection_bounds(buffer,&a,&b);
    action_begin();gtk_text_buffer_delete(buffer,&a,&b);
    gtk_text_buffer_insert(buffer,&a,gtk_entry_get_text(GTK_ENTRY(replace_entry)),-1);
    gtk_text_buffer_place_cursor(buffer,&a);action_end();find_text(FALSE);
}
static void replace_buffer(const char *text) {
    GtkTextIter cursor;
    gtk_text_buffer_get_iter_at_mark(buffer,&cursor,gtk_text_buffer_get_insert(buffer));
    int offset=gtk_text_iter_get_offset(&cursor);
    action_begin();
    gtk_text_buffer_set_text(buffer,text,-1);
    gtk_text_buffer_get_iter_at_offset(buffer,&cursor,MIN(offset,gtk_text_buffer_get_char_count(buffer)));
    gtk_text_buffer_place_cursor(buffer,&cursor);
    action_end();
}
static void replace_archive(const char *query,const char *value) {
    if(!archive||!commit())return;
    char error[512];ze_edit_plan plan={0};
    if(!ze_plan_archive(archive,query,value,active,&plan,error,sizeof(error))) {report(error);return;}
    for(size_t i=0;i<plan.count;i++) {
        StagedEdit *edit=&plan.edits[i];size_t index=edit->index;
        ze_install_text(archive,index,edit->change);edit->change.data=NULL;
        if(active>=0&&(size_t)active==index) {
            replace_buffer(plan.active_text);buffer_dirty=0;
        } else {
            guint slot=cache_slot((int)index);
            if(slot<buffer_cache->len)g_ptr_array_remove_index_fast(buffer_cache,slot);
        }
        ze_entry_list_changed(list,(int)index);
    }
    title();
    char *message=g_strdup_printf("%zu matches · %zu entries updated · %zu skipped",
        plan.counts.matches,plan.count,plan.counts.skipped);
    gtk_label_set_text(GTK_LABEL(search_info),message);g_free(message);ze_plan_clear(&plan);
}
static void replace_all(GtkWidget *w,gpointer unused) {
    (void)w;(void)unused;
    const char *query=gtk_entry_get_text(GTK_ENTRY(find_entry));
    const char *value=gtk_entry_get_text(GTK_ENTRY(replace_entry));
    if(!*query)return;
    if(archive_scope()) {replace_archive(query,value);return;}
    if(active<0)return;
    char *source=buffer_text();
    size_t count=ze_match_count(source,query,strlen(query));
    if(!count||!strcmp(query,value)) {
        g_free(source);
        gtk_label_set_text(GTK_LABEL(search_info),count?"Text is unchanged":"No matches");
        return;
    }
    char *output=ze_replace_literal(source,query,value,count);
    g_free(source);
    if(!output) {
        gtk_label_set_text(GTK_LABEL(search_info),"Replacement exceeds 32 MiB");
        return;
    }
    replace_buffer(output);
    free(output);
    char *message=g_strdup_printf("%zu replaced",count);
    gtk_label_set_text(GTK_LABEL(search_info),message);g_free(message);
}
typedef struct {
    ze_folder_job core;
    GCancellable *cancel;
    gboolean apply;
} FolderSearch;
static int folder_cancelled(void *data) { return g_cancellable_is_cancelled(data); }
static void folder_worker(GTask *task,gpointer source,gpointer data,GCancellable *cancel) {
    (void)source;(void)cancel;
    FolderSearch *job=data;
    job->core.cancel = folder_cancelled;
    job->core.cancel_data = job->cancel;
    if(job->apply)ze_apply_folder(&job->core);
    else ze_preview_folder(&job->core);
    g_task_return_boolean(task,TRUE);
}
static void folder_finished(GObject *source,GAsyncResult *result,gpointer data) {
    (void)source;
    g_task_propagate_boolean(G_TASK(result),NULL);
    gtk_dialog_response(GTK_DIALOG(data),GTK_RESPONSE_OK);
}
static void run_folder_worker(FolderSearch *job) {
    GtkWidget *dialog=gtk_dialog_new_with_buttons(job->apply?"Replacing in ZIP folder":"Searching ZIP folder",
        GTK_WINDOW(window),GTK_DIALOG_MODAL,"Cancel",GTK_RESPONSE_CANCEL,NULL);
    GtkWidget *label=gtk_label_new(job->apply?"Saving matching ZIPs…":"Reading ZIPs and their entries…");
    gtk_widget_set_margin_top(label,16);gtk_widget_set_margin_bottom(label,16);
    gtk_widget_set_margin_start(label,24);gtk_widget_set_margin_end(label,24);
    gtk_box_pack_start(GTK_BOX(gtk_dialog_get_content_area(GTK_DIALOG(dialog))),label,FALSE,FALSE,0);
    gtk_widget_show(label);
    GTask *task=g_task_new(NULL,NULL,folder_finished,dialog);
    g_task_set_task_data(task,job,NULL);
    g_task_run_in_thread(task,folder_worker);
    g_object_unref(task);
    while(gtk_dialog_run(GTK_DIALOG(dialog))!=GTK_RESPONSE_OK) {
        g_cancellable_cancel(job->cancel);
        gtk_dialog_set_response_sensitive(GTK_DIALOG(dialog),GTK_RESPONSE_CANCEL,FALSE);
        gtk_label_set_text(GTK_LABEL(label),"Stopping after the current ZIP…");
    }
    gtk_widget_destroy(dialog);
}
static gboolean folder_report(FolderSearch *job,gboolean can_apply) {
    GtkWidget *dialog=gtk_dialog_new_with_buttons(job->apply?"ZIP folder replacement":job->core.value?"ZIP folder replacement preview":"ZIP folder search results",
        GTK_WINDOW(window),GTK_DIALOG_MODAL,"Close",GTK_RESPONSE_CLOSE,NULL);
    if(can_apply)gtk_dialog_add_button(GTK_DIALOG(dialog),"Replace and Save",GTK_RESPONSE_ACCEPT);
    gtk_dialog_set_default_response(GTK_DIALOG(dialog),GTK_RESPONSE_CLOSE);
    gtk_window_set_default_size(GTK_WINDOW(dialog),720,440);
    char *summary;
    if(job->apply)
        summary=g_strdup_printf("%zu replacements in %zu entries · %zu ZIPs saved · %zu errors%s",
            job->core.counts.matches,job->core.counts.files,job->core.saved,job->core.failed,
            g_cancellable_is_cancelled(job->cancel)?" · Stopped":"");
    else
        summary=g_strdup_printf("%zu matches in %zu entries · %zu ZIPs found · %zu unreadable entries · %zu errors%s",
            job->core.counts.matches,job->core.counts.files,job->core.archives,job->core.counts.skipped,job->core.failed,
            job->core.invalid_plan?" · Replacement exceeds an entry limit or could not be prepared":"");
    GtkWidget *content=gtk_dialog_get_content_area(GTK_DIALOG(dialog));
    gtk_container_set_border_width(GTK_CONTAINER(content),12);
    gtk_box_set_spacing(GTK_BOX(content),8);
    GtkWidget *label=gtk_label_new(summary);
    gtk_label_set_xalign(GTK_LABEL(label),0);gtk_label_set_line_wrap(GTK_LABEL(label),TRUE);
    gtk_box_pack_start(GTK_BOX(content),label,FALSE,FALSE,0);g_free(summary);
    if(can_apply) {
        label=gtk_label_new("Replace and Save writes each matching ZIP to disk. To keep the originals, choose Close.");
        gtk_label_set_xalign(GTK_LABEL(label),0);gtk_label_set_line_wrap(GTK_LABEL(label),TRUE);
        gtk_box_pack_start(GTK_BOX(content),label,FALSE,FALSE,0);
    }

    GtkWidget *scroll=gtk_scrolled_window_new(NULL,NULL);
    GtkWidget *view=gtk_text_view_new();
    gtk_text_view_set_editable(GTK_TEXT_VIEW(view),FALSE);
    gtk_text_view_set_monospace(GTK_TEXT_VIEW(view),TRUE);
    gtk_text_view_set_wrap_mode(GTK_TEXT_VIEW(view),GTK_WRAP_WORD_CHAR);
    char *valid=g_utf8_make_valid(job->core.results?job->core.results:"",-1);
    GtkTextBuffer *report_buffer=gtk_text_view_get_buffer(GTK_TEXT_VIEW(view));
    gtk_text_buffer_set_text(report_buffer,valid,-1);g_free(valid);
    gtk_container_add(GTK_CONTAINER(scroll),view);
    gtk_box_pack_start(GTK_BOX(content),scroll,TRUE,TRUE,0);
    gtk_widget_show_all(content);
    gboolean accepted=gtk_dialog_run(GTK_DIALOG(dialog))==GTK_RESPONSE_ACCEPT;
    gtk_widget_destroy(dialog);
    return accepted;
}
static void folder_clicked(GtkWidget *widget,gpointer replace) {
    (void)widget;
    char *query=g_strdup(gtk_entry_get_text(GTK_ENTRY(find_entry)));
    if(!*query) {g_free(query);gtk_widget_grab_focus(find_entry);return;}
    char *value=replace?g_strdup(gtk_entry_get_text(GTK_ENTRY(replace_entry))):NULL;
    GtkWidget *chooser=gtk_file_chooser_dialog_new("Choose a ZIP folder",GTK_WINDOW(window),
        GTK_FILE_CHOOSER_ACTION_SELECT_FOLDER,"Cancel",GTK_RESPONSE_CANCEL,"Scan",GTK_RESPONSE_ACCEPT,NULL);
    if(archive) {
        char *dir=g_path_get_dirname(archive->path);
        gtk_file_chooser_set_current_folder(GTK_FILE_CHOOSER(chooser),dir);
        g_free(dir);
    }
    char *folder=gtk_dialog_run(GTK_DIALOG(chooser))==GTK_RESPONSE_ACCEPT?
        gtk_file_chooser_get_filename(GTK_FILE_CHOOSER(chooser)):NULL;
    gtk_widget_destroy(chooser);
    if(folder) {
        FolderSearch job={.core={.folder=folder,.query=query,.value=value},.cancel=g_cancellable_new()};
        run_folder_worker(&job);
        if(!g_cancellable_is_cancelled(job.cancel)) {
            gboolean can_apply=value&&strcmp(query,value)&&job.core.match_count&&!job.core.invalid_plan;
            if(folder_report(&job,can_apply)) {
                ZipMatch *reload=ze_folder_open_match(&job.core,archive);
                if(reload&&(buffer_dirty||ze_dirty(archive)))
                    report("Save the open ZIP before replacing it from the folder, then preview again.");
                else {
                    char *path=reload?g_strdup(archive->path):NULL;
                    int index=active;
                    job.apply=TRUE;
                    run_folder_worker(&job);
                    if(reload&&reload->saved) {
                        open_path(path);
                        if(index>=0&&(size_t)index<archive->count)
                            ze_entry_list_select(list,index);
                    }
                    g_free(path);
                    folder_report(&job,FALSE);
                }
            }
        }
        g_object_unref(job.cancel);
        ze_folder_clear(&job.core);g_free(folder);
    }
    g_free(value);g_free(query);
}
static void duplicate_line(void) {
    if(active<0)return;
    GtkTextIter cursor,a,b;gtk_text_buffer_get_iter_at_mark(buffer,&cursor,gtk_text_buffer_get_insert(buffer));
    a=cursor;gtk_text_iter_set_line_offset(&a,0);b=a;gtk_text_iter_forward_line(&b);
    /* forward_line can return FALSE after reaching the end of an unterminated last line. */
    gboolean newline=gtk_text_iter_get_line(&b)>gtk_text_iter_get_line(&a);
    char *line=gtk_text_buffer_get_text(buffer,&a,&b,TRUE);
    int column=gtk_text_iter_get_line_offset(&cursor),row=gtk_text_iter_get_line(&cursor);
    action_begin();
    if(!newline)gtk_text_buffer_insert(buffer,&b,"\n",1);
    gtk_text_buffer_insert(buffer,&b,line,-1);g_free(line);
    gtk_text_buffer_get_iter_at_line_offset(buffer,&cursor,row+1,column);
    gtk_text_buffer_place_cursor(buffer,&cursor);action_end();
}
static void close_search(GtkWidget *w,gpointer unused) {
    (void)w;(void)unused;gtk_widget_hide(search_bar);gtk_widget_grab_focus(editor);
}
static void build_search(GtkWidget *box);
static void show_search(gboolean replace) {
    if(!search_bar)build_search(gtk_bin_get_child(GTK_BIN(window)));
    GtkTextIter a,b;
    if(active>=0&&gtk_text_buffer_get_selection_bounds(buffer,&a,&b)) {
        char *text=gtk_text_buffer_get_text(buffer,&a,&b,TRUE);
        if(*text&&!strchr(text,'\n'))gtk_entry_set_text(GTK_ENTRY(find_entry),text);
        g_free(text);
    }
    gtk_widget_show(search_bar);gtk_widget_set_visible(replace_box,replace);
    gtk_label_set_text(GTK_LABEL(search_info),"");gtk_widget_grab_focus(find_entry);
    gtk_editable_select_region(GTK_EDITABLE(find_entry),0,-1);
}
static void build_search(GtkWidget *box) {
    search_bar=gtk_box_new(GTK_ORIENTATION_VERTICAL,4);gtk_widget_set_no_show_all(search_bar,TRUE);
    gtk_widget_set_margin_start(search_bar,8);gtk_widget_set_margin_end(search_bar,8);
    GtkWidget *row=gtk_box_new(GTK_ORIENTATION_HORIZONTAL,6);gtk_box_pack_start(GTK_BOX(search_bar),row,FALSE,FALSE,3);
    find_entry=gtk_entry_new();gtk_entry_set_placeholder_text(GTK_ENTRY(find_entry),"Find (literal, case sensitive)");
    gtk_box_pack_start(GTK_BOX(row),find_entry,TRUE,TRUE,0);
    search_scope=gtk_combo_box_text_new();
    gtk_combo_box_text_append_text(GTK_COMBO_BOX_TEXT(search_scope),"Current entry");
    gtk_combo_box_text_append_text(GTK_COMBO_BOX_TEXT(search_scope),"All ZIP entries");
    gtk_combo_box_set_active(GTK_COMBO_BOX(search_scope),0);
    gtk_box_pack_start(GTK_BOX(row),search_scope,FALSE,FALSE,0);
    GtkWidget *prev=gtk_button_new_with_label("Previous"),*next=gtk_button_new_with_label("Next"),*close=gtk_button_new_with_label("Close");
    gtk_box_pack_start(GTK_BOX(row),prev,FALSE,FALSE,0);gtk_box_pack_start(GTK_BOX(row),next,FALSE,FALSE,0);
    GtkWidget *folder=gtk_button_new_with_label("Search ZIP Folder…");
    gtk_box_pack_start(GTK_BOX(row),folder,FALSE,FALSE,0);
    gtk_box_pack_end(GTK_BOX(row),close,FALSE,FALSE,0);
    search_info=gtk_label_new("");gtk_box_pack_start(GTK_BOX(row),search_info,FALSE,FALSE,0);
    replace_box=gtk_box_new(GTK_ORIENTATION_HORIZONTAL,6);replace_entry=gtk_entry_new();
    gtk_entry_set_placeholder_text(GTK_ENTRY(replace_entry),"Replace with");
    gtk_box_pack_start(GTK_BOX(replace_box),replace_entry,TRUE,TRUE,0);
    GtkWidget *one=gtk_button_new_with_label("Replace"),*all=gtk_button_new_with_label("Replace All");
    gtk_box_pack_start(GTK_BOX(replace_box),one,FALSE,FALSE,0);gtk_box_pack_start(GTK_BOX(replace_box),all,FALSE,FALSE,0);
    GtkWidget *folder_replace=gtk_button_new_with_label("Replace in ZIP Folder…");
    gtk_box_pack_start(GTK_BOX(replace_box),folder_replace,FALSE,FALSE,0);
    g_signal_connect(folder,"clicked",G_CALLBACK(folder_clicked),NULL);
    g_signal_connect(folder_replace,"clicked",G_CALLBACK(folder_clicked),GINT_TO_POINTER(1));
    gtk_box_pack_start(GTK_BOX(search_bar),replace_box,FALSE,FALSE,3);gtk_box_pack_start(GTK_BOX(box),search_bar,FALSE,FALSE,0);
    gtk_box_reorder_child(GTK_BOX(box),search_bar,0);
    gtk_widget_show_all(row);gtk_widget_show_all(replace_box);
    g_signal_connect(find_entry,"activate",G_CALLBACK(find_clicked),GINT_TO_POINTER(0));
    g_signal_connect(prev,"clicked",G_CALLBACK(find_clicked),GINT_TO_POINTER(1));g_signal_connect(next,"clicked",G_CALLBACK(find_clicked),GINT_TO_POINTER(0));
    g_signal_connect(close,"clicked",G_CALLBACK(close_search),NULL);
    g_signal_connect(one,"clicked",G_CALLBACK(replace_one),NULL);g_signal_connect(all,"clicked",G_CALLBACK(replace_all),NULL);
    g_signal_connect(replace_entry,"activate",G_CALLBACK(replace_one),NULL);
}

static gboolean key(GtkWidget *w,GdkEventKey *event,gpointer unused) {
    (void)w;(void)unused;
    if(event->keyval==GDK_KEY_Escape&&search_bar&&gtk_widget_get_visible(search_bar)){close_search(NULL,NULL);return TRUE;}
    if(event->keyval==GDK_KEY_F3){find_text((event->state&GDK_SHIFT_MASK)!=0);return TRUE;}
    if((event->state&GDK_CONTROL_MASK)&&!(event->state&GDK_MOD1_MASK)) {
        guint k=gdk_keyval_to_lower(event->keyval);
        if(k==GDK_KEY_f||k==GDK_KEY_h){show_search(k==GDK_KEY_h);return TRUE;}
        if(k==GDK_KEY_g){find_text((event->state&GDK_SHIFT_MASK)!=0);return TRUE;}
        if(gtk_window_get_focus(GTK_WINDOW(window))!=editor)return FALSE;
        if(k==GDK_KEY_a){GtkTextIter a,b;gtk_text_buffer_get_bounds(buffer,&a,&b);gtk_text_buffer_select_range(buffer,&b,&a);return TRUE;}
        GtkClipboard *clipboard=gtk_widget_get_clipboard(editor,GDK_SELECTION_CLIPBOARD);
        if(k==GDK_KEY_c){gtk_text_buffer_copy_clipboard(buffer,clipboard);return TRUE;}
        if(k==GDK_KEY_v){gtk_text_buffer_paste_clipboard(buffer,clipboard,NULL,active>=0);return TRUE;}
        if(k==GDK_KEY_d){duplicate_line();return TRUE;}
        if(k==GDK_KEY_z) {undo(event->state&GDK_SHIFT_MASK?1:-1);return TRUE;}
        if(k==GDK_KEY_y) {undo(1);return TRUE;}
    }
    return FALSE;
}
static void dropped(GtkWidget *w,GdkDragContext *context,gint x,gint y,
    GtkSelectionData *data,guint info,guint time,gpointer unused) {
    (void)w;(void)x;(void)y;(void)info;(void)unused;gboolean success=FALSE;
    gchar **uris=gtk_selection_data_get_uris(data);
    if(uris&&uris[0]) {gchar *path=g_filename_from_uri(uris[0],NULL,NULL);if(path){open_path(path);g_free(path);success=TRUE;}}
    g_strfreev(uris);gtk_drag_finish(context,success,FALSE,time);
}
int main(int argc,char **argv) {
    int help_status=ze_help_dispatch(argc,argv);if(help_status>=0)return help_status;
    int terminal_status=ze_terminal_dispatch(argc,argv);if(terminal_status>=0)return terminal_status;
    int vim_status=ze_vim_dispatch(argc,argv);if(vim_status>=0)return vim_status;
    gtk_init(&argc,&argv);history=g_ptr_array_new_with_free_func(group_free);
    buffer_cache=g_ptr_array_new_with_free_func(cached_free);
    const char *startup_path=NULL;
    for(int i=1;i<argc;i++) {
        if(!strcmp(argv[i],"--native-text-view"))native_editor=TRUE;
        else if(!startup_path)startup_path=argv[i];
    }
    window=gtk_window_new(GTK_WINDOW_TOPLEVEL);gtk_window_set_default_size(GTK_WINDOW(window),1100,740);
    GtkWidget *header=gtk_header_bar_new();gtk_header_bar_set_show_close_button(GTK_HEADER_BAR(header),TRUE);
    gtk_header_bar_set_title(GTK_HEADER_BAR(header),"zedit");
    GtkWidget *open=gtk_button_new_with_label("Open ZIP");
    save_button=gtk_button_new_with_label("Save");save_as_button=gtk_button_new_with_label("Save As…");
    gtk_header_bar_pack_start(GTK_HEADER_BAR(header),open);
    gtk_header_bar_pack_end(GTK_HEADER_BAR(header),save_as_button);gtk_header_bar_pack_end(GTK_HEADER_BAR(header),save_button);
    gtk_window_set_titlebar(GTK_WINDOW(window),header);
    GtkWidget *box=gtk_box_new(GTK_ORIENTATION_VERTICAL,0),*paned=gtk_paned_new(GTK_ORIENTATION_HORIZONTAL);
    gtk_container_add(GTK_CONTAINER(window),box);gtk_box_pack_start(GTK_BOX(box),paned,TRUE,TRUE,0);
    GtkWidget *left=gtk_scrolled_window_new(NULL,NULL);gtk_widget_set_size_request(left,130,-1);
    list=ze_entry_list_new();
    gtk_container_add(GTK_CONTAINER(left),list);gtk_paned_pack1(GTK_PANED(paned),left,FALSE,FALSE);gtk_paned_set_position(GTK_PANED(paned),130);
    GtkWidget *right=gtk_scrolled_window_new(NULL,NULL);if(native_editor) {
        editor=gtk_text_view_new();buffer=gtk_text_view_get_buffer(GTK_TEXT_VIEW(editor));
        gtk_text_view_set_monospace(GTK_TEXT_VIEW(editor),TRUE);
        gtk_text_view_set_left_margin(GTK_TEXT_VIEW(editor),16);
        gtk_text_view_set_right_margin(GTK_TEXT_VIEW(editor),16);
        gtk_text_view_set_top_margin(GTK_TEXT_VIEW(editor),12);
        gtk_text_view_set_bottom_margin(GTK_TEXT_VIEW(editor),12);
    } else {editor=ze_fast_view_new();buffer=ze_fast_view_buffer(editor);}
    empty_buffer=g_object_ref(buffer);editor_editable(FALSE);
    gtk_container_add(GTK_CONTAINER(right),editor);gtk_paned_pack2(GTK_PANED(paned),right,TRUE,FALSE);
    status=gtk_label_new("Open a ZIP and choose a text file.");gtk_label_set_xalign(GTK_LABEL(status),0);
    gtk_label_set_ellipsize(GTK_LABEL(status),PANGO_ELLIPSIZE_MIDDLE);gtk_widget_set_margin_start(status,10);
    gtk_widget_set_margin_top(status,6);gtk_widget_set_margin_bottom(status,6);
    gtk_box_pack_end(GTK_BOX(box),status,FALSE,FALSE,0);
    GtkAccelGroup *acc=gtk_accel_group_new();gtk_window_add_accel_group(GTK_WINDOW(window),acc);
    gtk_widget_add_accelerator(open,"clicked",acc,GDK_KEY_o,GDK_CONTROL_MASK,GTK_ACCEL_VISIBLE);
    gtk_widget_add_accelerator(save_button,"clicked",acc,GDK_KEY_s,GDK_CONTROL_MASK,GTK_ACCEL_VISIBLE);
    gtk_widget_add_accelerator(save_as_button,"clicked",acc,GDK_KEY_s,GDK_CONTROL_MASK|GDK_SHIFT_MASK,GTK_ACCEL_VISIBLE);
    g_object_unref(acc);
    g_signal_connect(open,"clicked",G_CALLBACK(open_clicked),NULL);
    g_signal_connect(save_button,"clicked",G_CALLBACK(save_clicked),GINT_TO_POINTER(0));
    g_signal_connect(save_as_button,"clicked",G_CALLBACK(save_clicked),GINT_TO_POINTER(1));
    g_signal_connect(gtk_tree_view_get_selection(GTK_TREE_VIEW(list)),"changed",G_CALLBACK(selected),NULL);g_signal_connect(buffer,"changed",G_CALLBACK(changed),NULL);
    g_signal_connect(window,"delete-event",G_CALLBACK(closing),NULL);
    g_signal_connect(window,"destroy",G_CALLBACK(gtk_main_quit),NULL);g_signal_connect(window,"key-press-event",G_CALLBACK(key),NULL);
    GtkTargetEntry target={"text/uri-list",0,0};gtk_drag_dest_set(window,GTK_DEST_DEFAULT_ALL,&target,1,GDK_ACTION_COPY);
    g_signal_connect(window,"drag-data-received",G_CALLBACK(dropped),NULL);
    title();gtk_widget_show_all(window);if(startup_path)open_path(startup_path);gtk_main();
    stop_timer();g_ptr_array_free(buffer_cache,TRUE);g_object_unref(empty_buffer);
    ze_close(archive);reset_history();g_ptr_array_free(history,TRUE);return 0;
}
