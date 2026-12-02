#define main zedit_gui_main
#include "../src/gtk.c"
#undef main
static int result;
static int check(int condition,const char *message) {
    if(condition)return 1;
    fprintf(stderr,"GTK smoke: %s\n",message);result=1;return 0;
}
static gboolean discard(gpointer unused) {
    (void)unused;GList *windows=gtk_window_list_toplevels();
    for(GList *p=windows;p;p=p->next)if(GTK_IS_MESSAGE_DIALOG(p->data))
        gtk_dialog_response(GTK_DIALOG(p->data),GTK_RESPONSE_REJECT);
    g_list_free(windows);return G_SOURCE_REMOVE;
}
static int archive_search_scope(void) {
    gtk_combo_box_set_active(GTK_COMBO_BOX(search_scope),1);
    gtk_entry_set_text(GTK_ENTRY(find_entry),"cache fixture");
    if(!check(find_text(FALSE)&&active==3,"search advances to the first matching entry"))return 0;
    if(!check(find_text(TRUE)&&active==(int)archive->count-1,"reverse search wraps across the archive"))return 0;
    gtk_entry_set_text(GTK_ENTRY(replace_entry),"一致");
    replace_all(NULL,NULL);
    char *text=buffer_text();
    int ok=check(g_str_has_prefix(text,"一致")&&archive->entries[3].dirty,
        "archive replacement updates both visible and inactive entries");
    g_free(text);
    if(!ok)return 0;
    undo(-1);
    if(!check(commit()&&!archive->entries[active].dirty&&archive->entries[3].dirty,
        "undo restores just the active entry"))return 0;
    gtk_entry_set_text(GTK_ENTRY(find_entry),"一致");
    gtk_entry_set_text(GTK_ENTRY(replace_entry),"cache fixture");
    replace_all(NULL,NULL);
    if(!check(!ze_dirty(archive),"reverting the archive replacement clears dirty flags"))return 0;
    gtk_combo_box_set_active(GTK_COMBO_BOX(search_scope),0);
    ze_entry_list_select(list,0);
    return 1;
}
static int folder_search_scope(void) {
    char *root=g_path_get_dirname(archive->path);
    char *stale=g_build_filename(root,"stale.zip",NULL);
    FolderSearch job={.core={.folder=root,.query="needle",.value="東京"},.cancel=g_cancellable_new()};
    run_folder_worker(&job);
    int ok=check(job.core.archives==3&&job.core.match_count==2&&job.core.counts.matches==3&&
        strstr(job.core.results,"nested.ZIP")&&strstr(job.core.results,"notes.txt"),
        "folder preview finds matching entries in nested and sibling ZIPs");
    if(ok) {
        char error[256];
        ze_archive *external=ze_open(stale,error,sizeof(error));
        char *text=external?ze_text(external,0,error,sizeof(error)):NULL;
        ok=check(text&&!strcmp(text,"needle\n"),"preview leaves ZIPs unchanged");
        free(text);
        if(ok)ok=check(ze_set_text(external,0,"changed externally\n",error,sizeof(error))&&
            ze_save(external,stale,error,sizeof(error)),"simulate external edit after preview");
        ze_close(external);
    }
    if(ok) {
        job.apply=TRUE;job.core.counts=(SearchCounts){0};job.core.failed=0;
        run_folder_worker(&job);
        ok=check(job.core.saved==1&&job.core.failed==1&&job.core.counts.matches==2&&
            strstr(job.core.results,"ZIP changed since preview"),"folder replacement protects changed ZIPs");
    }
    g_free(stale);g_free(root);
    g_object_unref(job.cancel);ze_folder_clear(&job.core);
    return ok;
}
static gboolean exercise(gpointer unused) {
    (void)unused;
    if(!check(archive&&active==0,"initial text selection"))goto done;
    char *text=buffer_text();
    int ok=check(!strcmp(text,"one\ntwo\n"),"initial editor contents");g_free(text);if(!ok)goto done;
    GtkTextIter end;gtk_text_buffer_get_end_iter(buffer,&end);
    gtk_text_buffer_insert(buffer,&end,"追加\n",-1);
    if(!check(buffer_dirty,"editing marks buffer dirty"))goto done;
    ze_entry_list_select(list,1);
    if(!check(active==1&&archive->entries[0].dirty,"switching entries commits the old buffer"))goto done;
    if(!check(save_zip(0)&&!ze_dirty(archive),"saving clears modified state"))goto done;
    ze_entry_list_select(list,0);
    text=buffer_text();ok=check(!strcmp(text,"one\ntwo\n追加\n"),"edited text survives save and selection");g_free(text);if(!ok)goto done;
    gtk_text_buffer_get_end_iter(buffer,&end);gtk_text_buffer_insert(buffer,&end,"undo me",-1);
    undo(-1);text=buffer_text();ok=check(!strcmp(text,"one\ntwo\n追加\n"),"undo");g_free(text);if(!ok)goto done;
    undo(1);text=buffer_text();ok=check(strstr(text,"undo me")!=NULL,"redo");g_free(text);if(!ok)goto done;
    undo(-1);if(!check(commit()&&!ze_dirty(archive),"undoing to saved text clears modification"))goto done;
    GtkTextIter start,stop;
    gtk_text_buffer_get_iter_at_offset(buffer,&start,8);
    gtk_text_buffer_get_iter_at_offset(buffer,&stop,10);
    gtk_text_buffer_select_range(buffer,&stop,&start);
    action_begin();
    gtk_text_buffer_delete(buffer,&start,&stop);
    gtk_text_buffer_insert(buffer,&start,"東京駅",-1);
    action_end();
    undo(-1);
    text=buffer_text();
    ok=check(!strcmp(text,"one\ntwo\n追加\n")&&
        gtk_text_buffer_get_selection_bounds(buffer,&start,&stop)&&
        gtk_text_iter_get_offset(&start)==8&&gtk_text_iter_get_offset(&stop)==10,
        "undo restores Unicode replacement and selection");
    g_free(text);if(!ok)goto done;
    undo(1);
    text=buffer_text();ok=check(!strcmp(text,"one\ntwo\n東京駅\n"),"redo restores Unicode replacement");
    g_free(text);if(!ok)goto done;
    undo(-1);
    char *saved=buffer_text();
    gtk_text_buffer_set_text(buffer,"日本語 alpha\nalpha\nend",-1);
    GtkTextIter begin;gtk_text_buffer_get_start_iter(buffer,&begin);gtk_text_buffer_place_cursor(buffer,&begin);
    show_search(TRUE);
    gtk_entry_set_text(GTK_ENTRY(find_entry),"alpha");
    if(!check(find_text(FALSE),"find UTF-8 document")){g_free(saved);goto done;}
    GtkTextIter a,b;gtk_text_buffer_get_selection_bounds(buffer,&a,&b);
    if(!check(gtk_text_iter_get_line(&a)==0,"first match")){g_free(saved);goto done;}
    find_text(FALSE);gtk_text_buffer_get_selection_bounds(buffer,&a,&b);
    if(!check(gtk_text_iter_get_line(&a)==1,"next match")){g_free(saved);goto done;}
    find_text(FALSE);gtk_text_buffer_get_selection_bounds(buffer,&a,&b);
    if(!check(gtk_text_iter_get_line(&a)==0,"wrapped search")){g_free(saved);goto done;}
    find_text(TRUE);gtk_text_buffer_get_selection_bounds(buffer,&a,&b);
    if(!check(gtk_text_iter_get_line(&a)==1,"previous match")){g_free(saved);goto done;}
    gtk_entry_set_text(GTK_ENTRY(replace_entry),"日本語");replace_one(NULL,NULL);
    text=buffer_text();ok=check(!strcmp(text,"日本語 alpha\n日本語\nend"),"replace one Unicode");g_free(text);
    if(!ok){g_free(saved);goto done;}
    gtk_entry_set_text(GTK_ENTRY(replace_entry),"alphaalpha");replace_all(NULL,NULL);
    text=buffer_text();ok=check(!strcmp(text,"日本語 alphaalpha\n日本語\nend"),"replace all does not reprocess inserted matches");g_free(text);
    if(!ok){g_free(saved);goto done;}
    undo(-1);text=buffer_text();ok=check(!strcmp(text,"日本語 alpha\n日本語\nend"),"replace all is one undo");g_free(text);
    if(!ok){g_free(saved);goto done;}
    gtk_text_buffer_set_text(buffer,"last",-1);gtk_text_buffer_get_iter_at_offset(buffer,&begin,2);
    gtk_text_buffer_place_cursor(buffer,&begin);duplicate_line();
    text=buffer_text();ok=check(!strcmp(text,"last\nlast"),"duplicate unterminated last line");g_free(text);
    if(!ok){g_free(saved);goto done;}
    gtk_text_buffer_get_iter_at_mark(buffer,&begin,gtk_text_buffer_get_insert(buffer));
    if(!check(gtk_text_iter_get_line(&begin)==1&&gtk_text_iter_get_line_offset(&begin)==2,"duplicate preserves column")){g_free(saved);goto done;}
    undo(-1);text=buffer_text();ok=check(!strcmp(text,"last"),"duplicate undo");g_free(text);
    if(!ok){g_free(saved);goto done;}
    gtk_text_buffer_set_text(buffer,"line\nnext",-1);gtk_text_buffer_get_start_iter(buffer,&begin);
    gtk_text_buffer_place_cursor(buffer,&begin);duplicate_line();
    text=buffer_text();ok=check(!strcmp(text,"line\nline\nnext"),"duplicate middle line");g_free(text);
    if(!ok){g_free(saved);goto done;}
    gtk_widget_grab_focus(editor);GdkEventKey event={0};event.state=GDK_CONTROL_MASK;event.keyval=GDK_KEY_a;
    key(window,&event,NULL);gtk_text_buffer_get_selection_bounds(buffer,&a,&b);
    if(!check(gtk_text_iter_get_offset(&a)==0&&gtk_text_iter_is_end(&b),"Ctrl+A window shortcut")){g_free(saved);goto done;}
    event.keyval=GDK_KEY_f;key(window,&event,NULL);
    if(!check(gtk_widget_get_visible(search_bar)&&gtk_window_get_focus(GTK_WINDOW(window))==find_entry,"Ctrl+F search focus")){g_free(saved);goto done;}
    event.keyval=GDK_KEY_h;key(window,&event,NULL);
    if(!check(gtk_widget_get_visible(replace_box),"Ctrl+H replacement")){g_free(saved);goto done;}
    event.state=0;event.keyval=GDK_KEY_Escape;key(window,&event,NULL);
    if(!check(!gtk_widget_get_visible(search_bar)&&gtk_window_get_focus(GTK_WINDOW(window))==editor,"Escape search close")){g_free(saved);goto done;}
    gtk_text_buffer_set_text(buffer,saved,-1);g_free(saved);
    if(!check(commit()&&!ze_dirty(archive),"actions test restores saved text"))goto done;
    GtkTextBuffer *first_buffer=buffer;
    ze_entry_list_select(list,1);
    ze_entry_list_select(list,0);
    if(!check(buffer==first_buffer,"returning to an entry reuses its buffer"))goto done;
    CachedBuffer *second=cached_buffer(1);
    GtkTextIter background_end;gtk_text_buffer_get_end_iter(second->buffer,&background_end);
    gtk_text_buffer_insert(second->buffer,&background_end,"background paste",-1);
    if(!check(archive->entries[1].dirty,"late clipboard insertion updates its own archive entry"))goto done;
    gtk_text_buffer_set_text(second->buffer,"second\n",-1);
    if(!check(!ze_dirty(archive),"restoring inactive text clears its modification"))goto done;
    if(archive->count>11) {
        gtk_text_buffer_get_end_iter(buffer,&end);gtk_text_buffer_insert(buffer,&end,"cache eviction",-1);
        for(int i=3;i<12;i++)
            ze_entry_list_select(list,i);
        if(!check(cached_buffer(0)==NULL,"least recently used buffer is evicted"))goto done;
        if(!check(buffer_cache->len<=8,"buffer cache stays bounded"))goto done;
        ze_entry_list_select(list,0);
        text=buffer_text();ok=check(!strcmp(text,"one\ntwo\n追加\ncache eviction"),"unsaved changes survive eviction");g_free(text);
        if(!ok)goto done;
        gtk_text_buffer_set_text(buffer,"one\ntwo\n追加\n",-1);
        if(!check(commit()&&!ze_dirty(archive),"evicted buffer can revert to saved content"))goto done;
    }
    if(!archive_search_scope()||!folder_search_scope())goto done;
    GtkTextBuffer *stale=g_object_ref(buffer);
    open_path(archive->path);
    gtk_text_buffer_set_text(stale,"late insertion into a closed archive",-1);
    g_object_unref(stale);
    text=buffer_text();ok=check(!strcmp(text,"one\ntwo\n追加\n")&&!ze_dirty(archive),"reopening disconnects stale clipboard callbacks");g_free(text);
    if(!ok)goto done;
    gtk_text_buffer_get_end_iter(buffer,&end);gtk_text_buffer_insert(buffer,&end,"discard me",-1);
    g_idle_add(discard,NULL);
    if(!check(can_leave()&&buffer_dirty&&!ze_dirty(archive),"discard works without requiring a buffer commit"))goto done;
done:
    gtk_widget_destroy(window);return G_SOURCE_REMOVE;
}
int main(int argc,char **argv) {
    g_timeout_add(100,exercise,NULL);int rc=zedit_gui_main(argc,argv);return result?result:rc;
}
