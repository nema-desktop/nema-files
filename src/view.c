#include "nema-files.h"
#include <sys/stat.h>

enum { C_ICON, C_NAME, C_SIZE_TEXT, C_TYPE, C_TIME_TEXT, C_SIZE, C_TIME, C_ISDIR, C_FILE, C_THUMB, C_PERM, C_OWNER, C_GROUP, C_ATIME_TEXT, N_COLS };

#define ATTRS "standard::name,standard::display-name,standard::type,standard::size,standard::icon," \
              "standard::content-type,standard::is-hidden,standard::is-backup,standard::target-uri,time::modified,time::access,unix::mode,owner::user,owner::group"

struct _NfView {
    GtkWidget    *stack, *tree, *icons;
    GtkListStore *store;
    GtkTreeModel *filter, *sort;
    GFile        *dir;
    GList        *back, *forward;
    GCancellable *cancel;
    GFileMonitor *monitor;
    guint         reload_id;
    gboolean      hidden, use_icons, clearing;
    char         *needle;
    guint         scroll_id;      /* autoscroll while dragging near an edge */
    int           drag_y;
    GtkWidget    *drag_w;
    guint         thumbs;         /* thumbnails requested for this folder */
    GHashTable   *reselect;
    gboolean      searching, search_limited;
    GtkCellRenderer *pix_list, *pix_icons;
    gboolean content;           /* search inside text files too */
    gboolean content_flat;      /* ...but only in this folder, not below it */
    gboolean detached;          /* folder still loading: the views are not attached (see load) */

    GList        *saved;               /* icon view: the selection before a press, put back afterwards */
    gboolean      keep_sel, dragged;   /* a press on a selected row must not drop the other selected rows */
    char         *free_text;      /* free space of the disk this folder is on */
    char          status[200];
    NfViewNotify  changed;
    gpointer      data;
};

static void load(NfView *v);
static void query_free_space(NfView *v);
static void detach(NfView *v);
static void attach(NfView *v);
static void build_models(NfView *v);

static void notify(NfView *v) { v->changed(v, v->data); }

static void update_status(NfView *v)
{
    if (v->detached) {
        g_strlcpy(v->status, _("Loading…"), sizeof v->status);
        notify(v);
        return;
    }
    int items = gtk_tree_model_iter_n_children(v->sort, NULL);
    GList *sel = nf_view_selected(v);
    int n = g_list_length(sel);
    g_list_free_full(sel, g_object_unref);
    char text[120];
    if (n)
        g_snprintf(text, sizeof text, _("%d of %d selected"), n, items);
    else if (v->searching && v->search_limited)
        g_snprintf(text, sizeof text, _("First %d results shown"), items);
    else if (v->searching)
        g_snprintf(text, sizeof text, ngettext("%d result", "%d results", items), items);
    else
        g_snprintf(text, sizeof text, ngettext("%d item", "%d items", items), items);
    if (v->free_text)
        g_snprintf(v->status, sizeof v->status, _("%s · %s free"), text, v->free_text);
    else
        g_strlcpy(v->status, text, sizeof v->status);
    notify(v);
}

static void restore_selection(NfView *v)
{
    if (!v->reselect)
        return;
    GtkTreeIter it;
    for (gboolean ok = gtk_tree_model_get_iter_first(v->sort, &it); ok; ok = gtk_tree_model_iter_next(v->sort, &it)) {
        GFile *f;
        gtk_tree_model_get(v->sort, &it, C_FILE, &f, -1);
        if (g_hash_table_contains(v->reselect, f)) {
            GtkTreePath *p = gtk_tree_model_get_path(v->sort, &it);
            if (v->use_icons)
                gtk_icon_view_select_path(GTK_ICON_VIEW(v->icons), p);
            else
                gtk_tree_selection_select_iter(gtk_tree_view_get_selection(GTK_TREE_VIEW(v->tree)), &it);
            gtk_tree_path_free(p);
        }
        g_object_unref(f);
    }
    g_clear_pointer(&v->reselect, g_hash_table_destroy);
}

typedef struct { NfView *v; GCancellable *cancel; GFileEnumerator *en; } Load;

static void load_free(Load *l)
{
    g_clear_object(&l->en);
    g_object_unref(l->cancel);
    g_free(l);
}


/* ---- thumbnails: images are decoded in two background threads ---- */
#define NF_THUMB_SIZE 64
#define NF_THUMB_MAX  1000                 /* per folder, to keep memory in check */
#define NF_THUMB_FILE (40 * 1024 * 1024)   /* bigger files only get the type icon */

typedef struct {
    NfView              *v;
    GCancellable        *cancel;
    GFile               *file;
    GtkTreeRowReference *ref;
    GdkPixbuf           *pixbuf;
} Thumb;

static gboolean thumb_done(gpointer data)
{
    Thumb *t = data;
    /* a cancelled job belongs to a folder that was left or a view that was closed */
    if (!g_cancellable_is_cancelled(t->cancel) && t->pixbuf) {
        GtkTreePath *p = gtk_tree_row_reference_get_path(t->ref);
        GtkTreeIter it;
        if (p && gtk_tree_model_get_iter(GTK_TREE_MODEL(t->v->store), &it, p))
            gtk_list_store_set(t->v->store, &it, C_THUMB, t->pixbuf, -1);
        if (p)
            gtk_tree_path_free(p);
    }
    gtk_tree_row_reference_free(t->ref);
    g_clear_object(&t->pixbuf);
    g_object_unref(t->file);
    g_object_unref(t->cancel);
    g_free(t);
    return G_SOURCE_REMOVE;
}

static void thumb_worker(gpointer data, gpointer user)
{
    (void)user;
    Thumb *t = data;
    if (!g_cancellable_is_cancelled(t->cancel)) {
        GFileInputStream *in = g_file_read(t->file, t->cancel, NULL);
        if (in) {
            GdkPixbuf *p = gdk_pixbuf_new_from_stream_at_scale(G_INPUT_STREAM(in), NF_THUMB_SIZE, NF_THUMB_SIZE,
                                                               TRUE, t->cancel, NULL);
            g_object_unref(in);
            if (p) {
                t->pixbuf = gdk_pixbuf_apply_embedded_orientation(p);
                g_object_unref(p);
            }
        }
    }
    g_idle_add(thumb_done, t);
}

static void thumb_request(NfView *v, GtkTreeIter *it, GFile *file)
{
    static GThreadPool *pool;
    if (v->thumbs >= NF_THUMB_MAX)
        return;
    v->thumbs++;
    if (!pool)
        pool = g_thread_pool_new(thumb_worker, NULL, 2, FALSE, NULL);
    GtkTreePath *p = gtk_tree_model_get_path(GTK_TREE_MODEL(v->store), it);
    Thumb *t = g_new0(Thumb, 1);
    t->v = v;
    t->cancel = g_object_ref(v->cancel);
    t->file = g_object_ref(file);
    t->ref = gtk_tree_row_reference_new(GTK_TREE_MODEL(v->store), p);
    gtk_tree_path_free(p);
    g_thread_pool_push(pool, t, NULL);
}

/* the icon view shows the thumbnail when there is one, the type icon otherwise */
static void icon_data(GtkCellLayout *layout, GtkCellRenderer *cell, GtkTreeModel *m, GtkTreeIter *it, gpointer data)
{
    (void)layout; (void)data;
    GdkPixbuf *thumb = NULL;
    GIcon *icon = NULL;
    gtk_tree_model_get(m, it, C_THUMB, &thumb, C_ICON, &icon, -1);
    if (thumb)
        g_object_set(cell, "pixbuf", thumb, NULL);
    else
        g_object_set(cell, "gicon", icon, NULL);
    g_clear_object(&thumb);
    g_clear_object(&icon);
}

static void add_row_in(NfView *v, GFileInfo *info, GFile *parent, const char *shown_name)
{
    gboolean hidden = g_file_info_get_attribute_boolean(info, G_FILE_ATTRIBUTE_STANDARD_IS_HIDDEN)
                   || g_file_info_get_attribute_boolean(info, G_FILE_ATTRIBUTE_STANDARD_IS_BACKUP);
    if (hidden && !v->hidden)
        return;
    gboolean is_dir = g_file_info_get_file_type(info) == G_FILE_TYPE_DIRECTORY;
    const char *ctype = g_file_info_get_attribute_string(info, G_FILE_ATTRIBUTE_STANDARD_CONTENT_TYPE);
    char *type = ctype ? g_content_type_get_description(ctype) : g_strdup("");
    goffset size = g_file_info_get_attribute_uint64(info, G_FILE_ATTRIBUTE_STANDARD_SIZE);
    char *size_text = is_dir ? g_strdup("") : g_format_size(size);
    gint64 mtime = g_file_info_get_attribute_uint64(info, G_FILE_ATTRIBUTE_TIME_MODIFIED);
    GDateTime *dt = g_date_time_new_from_unix_local(mtime);
    char *time_text = dt ? g_date_time_format(dt, "%Y-%m-%d %H:%M") : g_strdup("");

    /* computer:/// and network:/// entries point somewhere else */
    const char *target = g_file_info_get_attribute_string(info, G_FILE_ATTRIBUTE_STANDARD_TARGET_URI);
    GFile *file = target && !g_file_has_uri_scheme(parent, "trash")
                ? g_file_new_for_uri(target)
                : g_file_get_child(parent, g_file_info_get_name(info));
    if (g_file_info_get_file_type(info) == G_FILE_TYPE_MOUNTABLE ||
        g_file_info_get_file_type(info) == G_FILE_TYPE_SHORTCUT)
        is_dir = TRUE;

    GIcon *icon = g_file_info_get_icon(info) ? g_object_ref(g_file_info_get_icon(info)) : NULL;
    char *title = g_strdup(g_file_info_get_display_name(info));
    char perm[11] = "----------";
    if (g_file_info_has_attribute(info, G_FILE_ATTRIBUTE_UNIX_MODE)) {
        guint32 m = g_file_info_get_attribute_uint32(info, G_FILE_ATTRIBUTE_UNIX_MODE);
        perm[0] = is_dir ? 'd' : S_ISLNK(m) ? 'l' : '-';
        const char *rwx = "rwxrwxrwx";
        for (int i = 0; i < 9; i++)
            perm[i + 1] = (m & (1u << (8 - i))) ? rwx[i] : '-';
    } else {
        perm[0] = 0;
    }
    const char *owner = g_file_info_get_attribute_string(info, G_FILE_ATTRIBUTE_OWNER_USER);
    const char *group = g_file_info_get_attribute_string(info, G_FILE_ATTRIBUTE_OWNER_GROUP);
    GDateTime *adt = g_date_time_new_from_unix_local(g_file_info_get_attribute_uint64(info, G_FILE_ATTRIBUTE_TIME_ACCESS));
    char *atime_text = adt && g_file_info_has_attribute(info, G_FILE_ATTRIBUTE_TIME_ACCESS) ? g_date_time_format(adt, "%Y-%m-%d %H:%M") : g_strdup("");
    if (adt) g_date_time_unref(adt);
    GtkTreeIter row;
    gtk_list_store_append(v->store, &row);
    gtk_list_store_set(v->store, &row, C_PERM, perm, C_OWNER, owner ? owner : "", C_GROUP, group ? group : "",
                       C_ATIME_TEXT, atime_text, -1);
    g_free(atime_text);
    gtk_list_store_set(v->store, &row,
        C_ICON, icon, C_NAME, shown_name ? shown_name : title,
        C_SIZE_TEXT, size_text, C_TYPE, type, C_TIME_TEXT, time_text,
        C_SIZE, (gint64)size, C_TIME, mtime, C_ISDIR, is_dir, C_FILE, file, -1);
    if (!is_dir && ctype && g_str_has_prefix(ctype, "image/") && (guint64)size < NF_THUMB_FILE)
        thumb_request(v, &row, file);

    g_object_unref(file);
    g_clear_object(&icon);
    g_free(title);
    if (dt)
        g_date_time_unref(dt);
    g_free(type);
    g_free(size_text);
    g_free(time_text);
}

static void add_row(NfView *v, GFileInfo *info)
{
    add_row_in(v, info, v->dir, NULL);
}

static void finish_load(NfView *v);

static void on_batch(GObject *src, GAsyncResult *res, gpointer data)
{
    Load *l = data;
    GError *error = NULL;
    GList *infos = g_file_enumerator_next_files_finish(G_FILE_ENUMERATOR(src), res, &error);
    if (g_cancellable_is_cancelled(l->cancel)) { /* view moved on or was closed */
        g_list_free_full(infos, g_object_unref);
        g_clear_error(&error);
        load_free(l);
        return;
    }
    if (!infos) {
        if (error)
            g_snprintf(l->v->status, sizeof l->v->status, "%s", error->message), notify(l->v);
        else
            finish_load(l->v), restore_selection(l->v), update_status(l->v);
        finish_load(l->v);
        g_clear_error(&error);
        load_free(l);
        return;
    }
    for (GList *i = infos; i; i = i->next)
        add_row(l->v, i->data);
    g_list_free_full(infos, g_object_unref);
    g_file_enumerator_next_files_async(l->en, 200, G_PRIORITY_DEFAULT, l->cancel, on_batch, l);
}

/* ---- a place that is not mounted yet: mount it (asks for a password if needed), then load again ---- */
typedef struct { NfView *v; GCancellable *cancel; } MountJob;

static void on_mounted(GObject *src, GAsyncResult *res, gpointer data)
{
    MountJob *j = data;
    GError *error = NULL;
    gboolean ok = g_file_mount_enclosing_volume_finish(G_FILE(src), res, &error);
    if (!g_cancellable_is_cancelled(j->cancel)) {
        if (ok || g_error_matches(error, G_IO_ERROR, G_IO_ERROR_ALREADY_MOUNTED))
            load(j->v);
        else {
            g_snprintf(j->v->status, sizeof j->v->status, "%s", error->message);
            notify(j->v);
        }
    }
    g_clear_error(&error);
    g_object_unref(j->cancel);
    g_free(j);
}

static void mount_then_reload(NfView *v, GCancellable *cancel)
{
    GtkWidget *top = gtk_widget_get_toplevel(v->stack);
    GMountOperation *mo = gtk_mount_operation_new(GTK_IS_WINDOW(top) ? GTK_WINDOW(top) : NULL);
    MountJob *j = g_new0(MountJob, 1);
    j->v = v;
    j->cancel = g_object_ref(cancel);
    g_strlcpy(v->status, _("Connecting…"), sizeof v->status);
    notify(v);
    g_file_mount_enclosing_volume(v->dir, G_MOUNT_MOUNT_NONE, mo, cancel, on_mounted, j);
    g_object_unref(mo);
}

static void on_enumerate(GObject *src, GAsyncResult *res, gpointer data)
{
    Load *l = data;
    GError *error = NULL;
    l->en = g_file_enumerate_children_finish(G_FILE(src), res, &error);
    if (!l->en && !g_cancellable_is_cancelled(l->cancel) && g_error_matches(error, G_IO_ERROR, G_IO_ERROR_NOT_MOUNTED)) {
        mount_then_reload(l->v, l->cancel);   /* smb://, an unmounted disk, a phone... */
        g_clear_error(&error);
        load_free(l);
        return;
    }
    if (!l->en || g_cancellable_is_cancelled(l->cancel)) {
        if (!g_cancellable_is_cancelled(l->cancel)) {
            finish_load(l->v);
            g_snprintf(l->v->status, sizeof l->v->status, "%s", error->message);
            notify(l->v);
        }
        g_clear_error(&error);
        load_free(l);
        return;
    }
    g_file_enumerator_next_files_async(l->en, 200, G_PRIORITY_DEFAULT, l->cancel, on_batch, l);
}

/* ---- search in this folder and everything below it ---- */
#define NF_SEARCH_MAX 5000

typedef struct { GFileInfo *info; GFile *parent; char *rel; } Hit;

typedef struct {
    NfView       *v;               /* only touched in the main thread, and only if not cancelled */
    GCancellable *cancel;
    GFile        *root;
    char         *needle;          /* case-folded */
    gboolean      hidden, last, limited, content, flat;
    GList        *hits;            /* Hit*, handed over in batches */
} Search;

static void hit_free(gpointer p)
{
    Hit *h = p;
    g_object_unref(h->info);
    g_object_unref(h->parent);
    g_free(h->rel);
    g_free(h);
}

static gboolean search_deliver(gpointer data)
{
    Search *s = data;
    if (!g_cancellable_is_cancelled(s->cancel)) {
        for (GList *l = s->hits; l; l = l->next) {
            Hit *h = l->data;
            add_row_in(s->v, h->info, h->parent, h->rel);
        }
        if (s->last) {
            s->v->search_limited = s->limited;
        }
        update_status(s->v);
    }
    g_list_free_full(s->hits, hit_free);
    s->hits = NULL;
    g_object_unref(s->cancel);
    g_object_unref(s->root);
    g_free(s->needle);
    g_free(s);
    return G_SOURCE_REMOVE;
}

/* hands the hits found so far to the main thread; a fresh Search-sized carrier keeps the thread free to go on */
static void search_flush(Search *s, GList **hits, gboolean last, gboolean limited)
{
    Search *b = g_new0(Search, 1);
    *b = *s;
    b->hits = g_list_reverse(*hits);
    b->last = last;
    b->limited = limited;
    b->cancel = g_object_ref(s->cancel);      /* every carrier owns its own references */
    b->root = g_object_ref(s->root);
    b->needle = g_strdup(s->needle);
    *hits = NULL;
    g_idle_add(search_deliver, b);
}

#define NF_CONTENT_MAX (1024 * 1024)        /* bigger files are not searched inside */

/* does this text file contain the (case-folded) needle? binary files and big files are skipped */
static gboolean file_contains(GFile *file, const char *needle)
{
    char *data = NULL;
    gsize len = 0;
    if (!g_file_load_contents(file, NULL, &data, &len, NULL, NULL))
        return FALSE;
    gboolean found = FALSE;
    if (!memchr(data, 0, len)) {           /* a NUL anywhere: binary */
        char *text = g_strndup(data, len);
        char *fold = g_utf8_validate(text, -1, NULL) ? g_utf8_casefold(text, -1) : g_ascii_strdown(text, -1);
        found = strstr(fold, needle) != NULL;
        g_free(fold);
        g_free(text);
    }
    g_free(data);
    return found;
}

static void search_thread(GTask *task, gpointer src, gpointer data, GCancellable *c)
{
    (void)src; (void)c;
    Search *s = data;
    GQueue todo = G_QUEUE_INIT;
    g_queue_push_tail(&todo, g_object_ref(s->root));
    GList *hits = NULL;
    guint found = 0, pending = 0;
    gboolean limited = FALSE;

    while (!g_queue_is_empty(&todo) && !limited && !g_cancellable_is_cancelled(s->cancel)) {
        GFile *dir = g_queue_pop_head(&todo);
        GFileEnumerator *en = g_file_enumerate_children(dir, ATTRS ",id::file", G_FILE_QUERY_INFO_NOFOLLOW_SYMLINKS, s->cancel, NULL);
        while (en && !limited) {
            GFileInfo *info = NULL;
            if (!g_file_enumerator_iterate(en, &info, NULL, s->cancel, NULL) || !info)
                break;
            gboolean hidden = g_file_info_get_attribute_boolean(info, G_FILE_ATTRIBUTE_STANDARD_IS_HIDDEN)
                           || g_file_info_get_attribute_boolean(info, G_FILE_ATTRIBUTE_STANDARD_IS_BACKUP);
            if (hidden && !s->hidden)
                continue;
            const char *name = g_file_info_get_display_name(info);
            char *fold = g_utf8_casefold(name, -1);
            gboolean is_file = g_file_info_get_file_type(info) == G_FILE_TYPE_REGULAR;
            gboolean match = strstr(fold, s->needle) != NULL;
            const char *ct = g_file_info_get_content_type(info);
            gboolean texty = ct && (g_content_type_is_a(ct, "text/plain") || g_content_type_is_a(ct, "application/json") ||
                                    g_content_type_is_a(ct, "application/xml") || g_content_type_is_a(ct, "application/x-shellscript") ||
                                    g_content_type_is_a(ct, "application/javascript") || g_content_type_is_a(ct, "application/x-yaml") ||
                                    g_content_type_is_a(ct, "application/toml"));
            if (!match && s->content && is_file && texty && g_file_info_get_size(info) > 0 &&
                g_file_info_get_size(info) <= NF_CONTENT_MAX) {
                GFile *cf = g_file_get_child(dir, g_file_info_get_name(info));
                match = file_contains(cf, s->needle);
                g_object_unref(cf);
            }
            if (match) {
                char *rel_dir = g_file_get_relative_path(s->root, dir);
                char *rel = rel_dir && *rel_dir ? g_strconcat(rel_dir, "/", name, NULL) : g_strdup(name);
                Hit *h = g_new0(Hit, 1);
                h->info = g_object_ref(info);
                h->parent = g_object_ref(dir);
                h->rel = rel;
                hits = g_list_prepend(hits, h);
                g_free(rel_dir);
                if (++found >= NF_SEARCH_MAX)
                    limited = TRUE;
                if (++pending >= 100) {
                    search_flush(s, &hits, FALSE, FALSE);
                    pending = 0;
                }
            }
            g_free(fold);
            if (!s->flat && g_file_info_get_file_type(info) == G_FILE_TYPE_DIRECTORY) {   /* symlinks are not directories here: never followed */
                GFile *child = g_file_get_child(dir, g_file_info_get_name(info));
                g_queue_push_tail(&todo, child);
            }
        }
        g_clear_object(&en);
        g_object_unref(dir);
    }
    g_queue_clear_full(&todo, g_object_unref);
    search_flush(s, &hits, TRUE, limited);
    g_task_return_boolean(task, TRUE);
}

static void search_free(gpointer p)
{
    Search *s = p;
    g_object_unref(s->cancel);
    g_object_unref(s->root);
    g_free(s->needle);
    g_free(s);
}

static void search_done(GObject *src, GAsyncResult *res, gpointer data)
{
    (void)src; (void)res; (void)data;   /* the last batch frees the job */
}

static void start_search(NfView *v, const char *text)
{
    if (v->cancel) {
        g_cancellable_cancel(v->cancel);
        g_object_unref(v->cancel);
    }
    v->cancel = g_cancellable_new();
    detach(v);
    gtk_list_store_clear(v->store);
    attach(v);
    v->thumbs = 0;
    finish_load(v);
    v->searching = TRUE;
    v->search_limited = FALSE;
    g_strlcpy(v->status, _("Searching…"), sizeof v->status);
    notify(v);
    Search *s = g_new0(Search, 1);
    s->v = v;
    s->cancel = g_object_ref(v->cancel);
    s->root = g_object_ref(v->dir);
    s->needle = g_utf8_casefold(text, -1);
    s->hidden = v->hidden;
    s->content = v->content;
    s->flat = v->content_flat;
    GTask *t = g_task_new(NULL, NULL, search_done, NULL);
    g_task_set_task_data(t, s, search_free);
    g_task_run_in_thread(t, search_thread);
    g_object_unref(t);
}

/* GTK's filter+sort stack dislikes rows vanishing under a live view */
static void detach(NfView *v)
{
    v->clearing = TRUE;
    gtk_tree_view_set_model(GTK_TREE_VIEW(v->tree), NULL);
    gtk_icon_view_set_model(GTK_ICON_VIEW(v->icons), NULL);
}

static void attach(NfView *v)
{
    if (v->detached)          /* still loading: finish_load() attaches */
        return;
    gtk_tree_view_set_model(GTK_TREE_VIEW(v->tree), v->sort);
    gtk_icon_view_set_model(GTK_ICON_VIEW(v->icons), v->sort);
    gtk_tree_view_set_search_column(GTK_TREE_VIEW(v->tree), C_NAME);
    v->clearing = FALSE;
}

static void on_free(GObject *src, GAsyncResult *res, gpointer data)
{
    NfView *v = data;     /* the cancellable guards it: see on_destroy */
    GFileInfo *i = g_file_query_filesystem_info_finish(G_FILE(src), res, NULL);
    if (i) {
        g_free(v->free_text);
        v->free_text = g_file_info_has_attribute(i, G_FILE_ATTRIBUTE_FILESYSTEM_FREE)
            ? g_format_size(g_file_info_get_attribute_uint64(i, G_FILE_ATTRIBUTE_FILESYSTEM_FREE)) : NULL;
        update_status(v);
        g_object_unref(i);
    }
}

static void query_free_space(NfView *v)
{
    g_clear_pointer(&v->free_text, g_free);
    g_file_query_filesystem_info_async(v->dir, G_FILE_ATTRIBUTE_FILESYSTEM_FREE, G_PRIORITY_LOW, v->cancel, on_free, v);
}

static void on_sort_changed(GtkTreeSortable *sortable, NfView *v);

static void finish_load(NfView *v)
{
    if (!v->detached)
        return;
    v->detached = FALSE;
    build_models(v);
    attach(v);
}

static void load(NfView *v)
{
    if (v->cancel) {
        g_cancellable_cancel(v->cancel);
        g_object_unref(v->cancel);
    }
    v->cancel = g_cancellable_new();
    v->clearing = TRUE; /* selection signals fire while the rows are going away */
    detach(v);
    gtk_list_store_clear(v->store);
    g_signal_handlers_disconnect_by_data(v->sort, v);
    g_clear_object(&v->sort);
    g_clear_object(&v->filter);
    v->detached = TRUE;   /* a live sorted view re-lays-out for every row: 50 000 files never finished */
    g_strlcpy(v->status, _("Loading…"), sizeof v->status);
    v->thumbs = 0;
    v->searching = v->search_limited = FALSE;
    query_free_space(v);
    Load *l = g_new0(Load, 1);
    l->v = v;
    l->cancel = g_object_ref(v->cancel);
    g_file_enumerate_children_async(v->dir, ATTRS, G_FILE_QUERY_INFO_NONE, G_PRIORITY_DEFAULT,
                                    v->cancel, on_enumerate, l);
}

static gboolean reload_later(gpointer data)
{
    NfView *v = data;
    v->reload_id = 0;
    if (!v->searching)      /* a reload would end the search */
        nf_view_reload(v);
    return G_SOURCE_REMOVE;
}

static void on_monitor(GFileMonitor *m, GFile *a, GFile *b, GFileMonitorEvent ev, gpointer data)
{
    (void)m; (void)a; (void)b; (void)ev;
    NfView *v = data;
    if (!v->reload_id) /* many events in a row cause one reload */
        v->reload_id = g_timeout_add(300, reload_later, v);
}

static void set_dir(NfView *v, GFile *dir)
{
    g_object_ref(dir);
    g_clear_pointer(&v->reselect, g_hash_table_destroy);
    g_clear_object(&v->dir);
    v->dir = dir;
    if (v->monitor) {
        g_file_monitor_cancel(v->monitor);
        g_clear_object(&v->monitor);
    }
    v->monitor = g_file_monitor_directory(dir, G_FILE_MONITOR_NONE, NULL, NULL);
    if (v->monitor)
        g_signal_connect(v->monitor, "changed", G_CALLBACK(on_monitor), v);
    load(v);
    notify(v);
}

void nf_view_reload(NfView *v)
{
    GList *sel = nf_view_selected(v);
    if (sel) {
        g_clear_pointer(&v->reselect, g_hash_table_destroy);
        v->reselect = g_hash_table_new_full(g_file_hash, (GEqualFunc)g_file_equal, g_object_unref, NULL);
        for (GList *l = sel; l; l = l->next)
            g_hash_table_add(v->reselect, l->data);
        g_list_free(sel);
    }
    load(v);
    notify(v);
}

void nf_view_go(NfView *v, GFile *dir)
{
    if (g_file_equal(dir, v->dir)) {
        nf_view_reload(v);
        return;
    }
    v->back = g_list_prepend(v->back, g_object_ref(v->dir));
    g_list_free_full(v->forward, g_object_unref);
    v->forward = NULL;
    set_dir(v, dir);
}

static void history_step(NfView *v, GList **from, GList **to)
{
    if (!*from)
        return;
    GFile *next = (*from)->data;
    *from = g_list_delete_link(*from, *from);
    *to = g_list_prepend(*to, g_object_ref(v->dir));
    set_dir(v, next);
    g_object_unref(next);
}

void     nf_view_back(NfView *v)        { history_step(v, &v->back, &v->forward); }
void     nf_view_forward(NfView *v)     { history_step(v, &v->forward, &v->back); }
gboolean nf_view_can_back(NfView *v)    { return v->back != NULL; }
gboolean nf_view_can_forward(NfView *v) { return v->forward != NULL; }

void nf_view_up(NfView *v)
{
    GFile *up = g_file_get_parent(v->dir);
    if (up) {
        nf_view_go(v, up);
        g_object_unref(up);
    }
}

GList *nf_view_selected(NfView *v)
{
    GList *paths = v->use_icons
        ? gtk_icon_view_get_selected_items(GTK_ICON_VIEW(v->icons))
        : gtk_tree_selection_get_selected_rows(gtk_tree_view_get_selection(GTK_TREE_VIEW(v->tree)), NULL);
    GList *files = NULL;
    for (GList *l = paths; l; l = l->next) {
        GtkTreeIter it;
        GFile *f;
        if (gtk_tree_model_get_iter(v->sort, &it, l->data)) {
            gtk_tree_model_get(v->sort, &it, C_FILE, &f, -1);
            files = g_list_prepend(files, f);
        }
    }
    g_list_free_full(paths, (GDestroyNotify)gtk_tree_path_free);
    return g_list_reverse(files);
}

void nf_view_select_all(NfView *v)
{
    if (v->use_icons)
        gtk_icon_view_select_all(GTK_ICON_VIEW(v->icons));
    else
        gtk_tree_selection_select_all(gtk_tree_view_get_selection(GTK_TREE_VIEW(v->tree)));
}

static void open_file(NfView *v, GFile *file, gboolean is_dir)
{
    if (is_dir) {
        nf_view_go(v, file);
        return;
    }

    GtkWindow *win = GTK_WINDOW(gtk_widget_get_toplevel(v->stack));
    if (g_file_has_uri_scheme(file, "trash")) {
        nf_error(win, _("This file is in the trash"), _("Restore it first, then open it."));
        return;
    }
    char *uri = g_file_get_uri(file);
    GError *error = NULL;
    if (!gtk_show_uri_on_window(win, uri, GDK_CURRENT_TIME, &error)) {
        nf_error(win, _("Cannot open the file"), error->message);
        g_clear_error(&error);
    }
    g_free(uri);
}

static void activate_path(NfView *v, GtkTreePath *path)
{
    GtkTreeIter it;
    GFile *f;
    gboolean is_dir;
    if (!gtk_tree_model_get_iter(v->sort, &it, path))
        return;
    gtk_tree_model_get(v->sort, &it, C_FILE, &f, C_ISDIR, &is_dir, -1);
    open_file(v, f, is_dir);
    g_object_unref(f);
}

void nf_view_open_selected(NfView *v)
{
    GList *sel = nf_view_selected(v);
    for (GList *l = sel; l; l = l->next) {
        gboolean is_dir = g_file_query_file_type(l->data, G_FILE_QUERY_INFO_NONE, NULL) == G_FILE_TYPE_DIRECTORY;
        if (is_dir && l != sel)
            nf_window_open_tab(v->stack, l->data);
        else
            open_file(v, l->data, is_dir);
        if (is_dir && !sel->next)
            break;
    }
    g_list_free_full(sel, g_object_unref);
}

static void on_row_activated(GtkTreeView *t, GtkTreePath *p, GtkTreeViewColumn *c, NfView *v)
{
    (void)t; (void)c;
    activate_path(v, p);
}

static void on_item_activated(GtkIconView *i, GtkTreePath *p, NfView *v)
{
    (void)i;
    activate_path(v, p);
}

/* right click selects and opens the menu, middle click opens a folder in a tab */
/* while the button is down on a selected row, GTK must not change the selection: the person may be
 * starting to drag the whole selection. A plain click (no drag) selects just that row on release. */
static gboolean sel_allowed(GtkTreeSelection *s, GtkTreeModel *m, GtkTreePath *p, gboolean now, gpointer data)
{
    (void)s; (void)m; (void)p; (void)now;
    return !((NfView *)data)->keep_sel;
}

static gboolean on_release(GtkWidget *w, GdkEventButton *e, NfView *v)
{
    if (!v->keep_sel)
        return FALSE;
    v->keep_sel = FALSE;
    if (!v->dragged && e->button == 1) {       /* it was a click, not a drag */
        if (w == v->tree) {
            GtkTreePath *under = NULL;
            GtkTreeSelection *s = gtk_tree_view_get_selection(GTK_TREE_VIEW(w));
            if (gtk_tree_view_get_path_at_pos(GTK_TREE_VIEW(w), e->x, e->y, &under, NULL, NULL, NULL)) {
                gtk_tree_selection_unselect_all(s);
                gtk_tree_selection_select_path(s, under);
                gtk_tree_view_set_cursor(GTK_TREE_VIEW(w), under, NULL, FALSE);
                gtk_tree_path_free(under);
            }
        } else {
            GtkTreePath *under = gtk_icon_view_get_path_at_pos(GTK_ICON_VIEW(w), e->x, e->y);
            if (under) {
                gtk_icon_view_unselect_all(GTK_ICON_VIEW(w));
                gtk_icon_view_select_path(GTK_ICON_VIEW(w), under);
                gtk_tree_path_free(under);
            }
        }
    }
    return FALSE;
}

/* icon view: GTK drops the other items while handling the press (and then stops the signal, so
 * there is no "after" handler); put them back as soon as the press has been processed */
static gboolean restore_icon_selection(gpointer data)
{
    NfView *v = data;
    if (v->saved) {
        for (GList *l = v->saved; l; l = l->next)
            gtk_icon_view_select_path(GTK_ICON_VIEW(v->icons), l->data);
        g_list_free_full(v->saved, (GDestroyNotify)gtk_tree_path_free);
        v->saved = NULL;
    }
    return G_SOURCE_REMOVE;
}

static void on_drag_begin_flag(GtkWidget *w, GdkDragContext *ctx, NfView *v)
{
    (void)w; (void)ctx;
    v->dragged = TRUE;
}

static void on_drag_end_flag(GtkWidget *w, GdkDragContext *ctx, NfView *v)
{
    (void)w; (void)ctx;
    v->dragged = FALSE;
    v->keep_sel = FALSE;
}

static gboolean on_button(GtkWidget *w, GdkEventButton *e, NfView *v)
{
    /* pressing on an unselected row selects it first, so that dragging moves that row
     * instead of starting a rubber band */
    if (e->type == GDK_BUTTON_PRESS && e->button == 1 && w == v->tree && !(e->state & (GDK_CONTROL_MASK | GDK_SHIFT_MASK))
        && e->window == gtk_tree_view_get_bin_window(GTK_TREE_VIEW(w))) {
        GtkTreePath *under = NULL;
        if (gtk_tree_view_get_path_at_pos(GTK_TREE_VIEW(w), e->x, e->y, &under, NULL, NULL, NULL)) {
            GtkTreeSelection *s = gtk_tree_view_get_selection(GTK_TREE_VIEW(w));
            if (!gtk_tree_selection_path_is_selected(s, under)) {
                gtk_tree_selection_unselect_all(s);
                gtk_tree_selection_select_path(s, under);
            } else if (gtk_tree_selection_count_selected_rows(s) > 1) {
                v->keep_sel = TRUE;      /* released below, in on_release or at the end of a drag */
                v->dragged = FALSE;
            }
            gtk_tree_path_free(under);
        }
        return FALSE;
    }
    if (e->type == GDK_BUTTON_PRESS && e->button == 1 && w == v->icons && !(e->state & (GDK_CONTROL_MASK | GDK_SHIFT_MASK))) {
        GtkTreePath *under = gtk_icon_view_get_path_at_pos(GTK_ICON_VIEW(w), e->x, e->y);
        if (under && gtk_icon_view_path_is_selected(GTK_ICON_VIEW(w), under)) {
            GList *sel = gtk_icon_view_get_selected_items(GTK_ICON_VIEW(w));
            if (sel && sel->next) {
                g_list_free_full(v->saved, (GDestroyNotify)gtk_tree_path_free);
                v->saved = sel;
                g_idle_add_full(G_PRIORITY_HIGH, restore_icon_selection, v, NULL);
                v->keep_sel = TRUE;
                v->dragged = FALSE;
                sel = NULL;
            }
            g_list_free_full(sel, (GDestroyNotify)gtk_tree_path_free);
        }
        if (under)
            gtk_tree_path_free(under);
        return FALSE;
    }
    if (e->type != GDK_BUTTON_PRESS || (e->button != 2 && e->button != 3))
        return FALSE;
    GtkTreePath *path = NULL;
    if (w == v->tree) {
        if (e->window != gtk_tree_view_get_bin_window(GTK_TREE_VIEW(w)))
            return FALSE;
        gtk_tree_view_get_path_at_pos(GTK_TREE_VIEW(w), e->x, e->y, &path, NULL, NULL, NULL);
        GtkTreeSelection *s = gtk_tree_view_get_selection(GTK_TREE_VIEW(w));
        if (!path)
            gtk_tree_selection_unselect_all(s);
        else if (!gtk_tree_selection_path_is_selected(s, path)) {
            gtk_tree_selection_unselect_all(s);
            gtk_tree_selection_select_path(s, path);
        }
    } else {
        path = gtk_icon_view_get_path_at_pos(GTK_ICON_VIEW(w), e->x, e->y);
        if (!path)
            gtk_icon_view_unselect_all(GTK_ICON_VIEW(w));
        else if (!gtk_icon_view_path_is_selected(GTK_ICON_VIEW(w), path)) {
            gtk_icon_view_unselect_all(GTK_ICON_VIEW(w));
            gtk_icon_view_select_path(GTK_ICON_VIEW(w), path);
        }
    }
    gtk_widget_grab_focus(w);
    if (e->button == 3) {
        nf_window_context_menu(v->stack, (GdkEvent *)e);
    } else if (path) {
        GtkTreeIter it;
        GFile *f;
        gboolean is_dir;
        if (gtk_tree_model_get_iter(v->sort, &it, path)) {
            gtk_tree_model_get(v->sort, &it, C_FILE, &f, C_ISDIR, &is_dir, -1);
            if (is_dir)
                nf_window_open_tab(v->stack, f);
            g_object_unref(f);
        }
    }
    gtk_tree_path_free(path);
    return TRUE;
}

static gboolean visible(GtkTreeModel *m, GtkTreeIter *it, gpointer data)
{
    NfView *v = data;
    if (!v->needle)
        return TRUE;
    char *name = NULL;
    gtk_tree_model_get(m, it, C_NAME, &name, -1);
    if (!name)
        return FALSE;
    char *fold = g_utf8_casefold(name, -1);
    gboolean match = strstr(fold, v->needle) != NULL;
    g_free(fold);
    g_free(name);
    return match;
}

/* folders always come first, whatever the sort column or direction */
typedef struct { NfView *v; int col; } SortKey;

static int compare(GtkTreeModel *m, GtkTreeIter *a, GtkTreeIter *b, gpointer data)
{
    SortKey *key = data;
    int col = key->col, result = 0;
    gboolean da, db;
    gtk_tree_model_get(m, a, C_ISDIR, &da, -1);
    gtk_tree_model_get(m, b, C_ISDIR, &db, -1);
    if (da != db) {
        int column;
        GtkSortType order = GTK_SORT_ASCENDING;
        gtk_tree_sortable_get_sort_column_id(GTK_TREE_SORTABLE(key->v->sort), &column, &order);
        result = da ? -1 : 1;
        return order == GTK_SORT_ASCENDING ? result : -result;
    }
    if (col == C_SIZE || col == C_TIME) {
        gint64 x, y;
        gtk_tree_model_get(m, a, col, &x, -1);
        gtk_tree_model_get(m, b, col, &y, -1);
        result = (x > y) - (x < y);
    } else {
        char *x = NULL, *y = NULL;
        gtk_tree_model_get(m, a, col, &x, -1);
        gtk_tree_model_get(m, b, col, &y, -1);
        if (x && y) {
            char *kx = g_utf8_collate_key_for_filename(x, -1);
            char *ky = g_utf8_collate_key_for_filename(y, -1);
            result = strcmp(kx, ky);
            g_free(kx);
            g_free(ky);
        }
        g_free(x);
        g_free(y);
    }
    return result;
}

static void on_sort_changed(GtkTreeSortable *sortable, NfView *v)
{
    (void)v;
    int col;
    GtkSortType order;
    if (!gtk_tree_sortable_get_sort_column_id(sortable, &col, &order))
        return;
    NfSettings *cfg = nf_settings();
    g_free(cfg->sort);
    cfg->sort = g_strdup(col == C_SIZE ? "size" : col == C_TYPE ? "type" : col == C_TIME ? "modified" : "name");
    cfg->sort_desc = order == GTK_SORT_DESCENDING;
    nf_settings_save();
}

static GtkTreeViewColumn *add_column(NfView *v, const char *title, int text_col, int sort_col, gboolean expand)
{
    GtkTreeViewColumn *c = gtk_tree_view_column_new();
    gtk_tree_view_column_set_title(c, title);
    if (text_col == C_NAME) {
        GtkCellRenderer *icon = gtk_cell_renderer_pixbuf_new();
        gtk_tree_view_column_pack_start(c, icon, FALSE);
        gtk_tree_view_column_add_attribute(c, icon, "gicon", C_ICON);
        v->pix_list = icon;
    }
    GtkCellRenderer *text = gtk_cell_renderer_text_new();
    if (expand)
        g_object_set(text, "ellipsize", PANGO_ELLIPSIZE_END, NULL);
    gtk_tree_view_column_pack_start(c, text, TRUE);
    gtk_tree_view_column_add_attribute(c, text, "text", text_col);
    gtk_tree_view_column_set_expand(c, expand);
    gtk_tree_view_column_set_resizable(c, TRUE);
    gtk_tree_view_column_set_sort_column_id(c, sort_col);
    g_object_set_data(G_OBJECT(c), "nf-colid", GINT_TO_POINTER(text_col));
    gtk_tree_view_append_column(GTK_TREE_VIEW(v->tree), c);
    return c;
}


/* ---- drag and drop ----
 * Dragging out: the selected files leave as a text/uri-list.
 * Dropping in: onto a folder (row or icon) the files go into that folder, anywhere
 * else into the folder being shown. Move is the default, Ctrl asks for copy. */
static const GtkTargetEntry dnd_targets[] = { { (char *)"text/uri-list", 0, 0 } };

static void on_drag_data_get(GtkWidget *w, GdkDragContext *ctx, GtkSelectionData *sel, guint info, guint time, NfView *v)
{
    (void)w; (void)ctx; (void)info; (void)time;
    GList *files = nf_view_selected(v);
    if (!files)
        return;
    char **uris = g_new0(char *, g_list_length(files) + 1);
    int i = 0;
    for (GList *l = files; l; l = l->next)
        uris[i++] = g_file_get_uri(l->data);
    gtk_selection_data_set_uris(sel, uris);
    g_strfreev(uris);
    g_list_free_full(files, g_object_unref);
}

/* the rows are not removed from here: the operation itself does the work */
static void on_drag_data_delete(GtkWidget *w, GdkDragContext *ctx, gpointer data)
{
    (void)ctx; (void)data;
    g_signal_stop_emission_by_name(w, "drag-data-delete");
}

static gboolean row_selected(NfView *v, GtkWidget *w, GtkTreePath *p)
{
    return w == v->tree ? gtk_tree_selection_path_is_selected(gtk_tree_view_get_selection(GTK_TREE_VIEW(w)), p)
                        : gtk_icon_view_path_is_selected(GTK_ICON_VIEW(w), p);
}

static void drop_highlight(NfView *v, GtkTreePath *row)
{
    gtk_tree_view_set_drag_dest_row(GTK_TREE_VIEW(v->tree), row, GTK_TREE_VIEW_DROP_INTO_OR_BEFORE);
    gtk_icon_view_set_drag_dest_item(GTK_ICON_VIEW(v->icons), row, GTK_ICON_VIEW_DROP_INTO);
}

/* the folder a drop at x,y would go to (new reference), or NULL if nothing may be dropped there */
static GFile *drop_target(NfView *v, GtkWidget *w, GdkDragContext *ctx, int x, int y, GtkTreePath **row_out)
{
    GtkTreePath *row = NULL;
    GtkTreeViewDropPosition tpos;
    GtkIconViewDropPosition ipos;
    if (w == v->tree)
        gtk_tree_view_get_dest_row_at_pos(GTK_TREE_VIEW(w), x, y, &row, &tpos);
    else
        gtk_icon_view_get_dest_item_at_pos(GTK_ICON_VIEW(w), x, y, &row, &ipos);

    gboolean from_here = gtk_drag_get_source_widget(ctx) == w;
    GFile *target = NULL;
    if (row && !(from_here && row_selected(v, w, row))) {
        GtkTreeIter it;
        gboolean is_dir = FALSE;
        GFile *f = NULL;
        if (gtk_tree_model_get_iter(v->sort, &it, row)) {
            gtk_tree_model_get(v->sort, &it, C_ISDIR, &is_dir, C_FILE, &f, -1);
            if (is_dir)
                target = f;
            else
                g_clear_object(&f);
        }
    }
    if (!target) {
        if (row) {
            gtk_tree_path_free(row);
            row = NULL;
        }
        /* dropping on the empty part of the folder the files came from changes nothing */
        if (!from_here)
            target = g_object_ref(v->dir);
    }
    if (target && g_file_has_uri_scheme(target, "trash")) /* the sidebar's Trash is the way to trash things */
        g_clear_object(&target);
    if (row_out)
        *row_out = target ? row : NULL;
    else if (row)
        gtk_tree_path_free(row);
    if (!target && row_out && row)
        gtk_tree_path_free(row);
    return target;
}

static gboolean autoscroll(gpointer data)
{
    NfView *v = data;
    GtkWidget *w = v->drag_w;
    if (!w) {
        v->scroll_id = 0;
        return G_SOURCE_REMOVE;
    }
    int top = (w == v->tree ? 25 : 0) + 36, h = gtk_widget_get_allocated_height(w);
    GtkAdjustment *adj = gtk_scrollable_get_vadjustment(GTK_SCROLLABLE(w));
    double step = 0;
    if (v->drag_y < top)
        step = -(double)(top - v->drag_y) / 2 - 4;
    else if (v->drag_y > h - 36)
        step = (double)(v->drag_y - (h - 36)) / 2 + 4;
    if (step == 0) {
        v->scroll_id = 0;
        return G_SOURCE_REMOVE;
    }
    gtk_adjustment_set_value(adj, CLAMP(gtk_adjustment_get_value(adj) + step, gtk_adjustment_get_lower(adj),
                             gtk_adjustment_get_upper(adj) - gtk_adjustment_get_page_size(adj)));
    return G_SOURCE_CONTINUE;
}

static void stop_autoscroll(NfView *v)
{
    v->drag_w = NULL;
    if (v->scroll_id) {
        g_source_remove(v->scroll_id);
        v->scroll_id = 0;
    }
}

GdkDragAction nf_drag_action(GtkWidget *w, GdkDragContext *ctx)
{
    GdkDragAction avail = gdk_drag_context_get_actions(ctx);
    GdkModifierType mods = 0;
    GdkSeat *seat = gdk_display_get_default_seat(gtk_widget_get_display(w));
    gdk_window_get_device_position(gtk_widget_get_window(w), gdk_seat_get_pointer(seat), NULL, NULL, &mods);
    if ((mods & GDK_CONTROL_MASK) && (avail & GDK_ACTION_COPY))
        return GDK_ACTION_COPY;
    if (avail & GDK_ACTION_MOVE)
        return GDK_ACTION_MOVE;
    return avail & GDK_ACTION_COPY ? GDK_ACTION_COPY : 0;
}

static gboolean on_drag_motion(GtkWidget *w, GdkDragContext *ctx, int x, int y, guint time, NfView *v)
{
    GtkTreePath *row = NULL;
    GFile *target = drop_target(v, w, ctx, x, y, &row);

    GdkDragAction act = nf_drag_action(w, ctx);
    if (!target)
        act = 0;
    gdk_drag_status(ctx, act, time);
    drop_highlight(v, act ? row : NULL);
    if (row)
        gtk_tree_path_free(row);
    g_clear_object(&target);

    v->drag_w = w;
    v->drag_y = y;
    if (!v->scroll_id)
        v->scroll_id = g_timeout_add(40, autoscroll, v);
    return TRUE;
}

static void on_drag_leave(GtkWidget *w, GdkDragContext *ctx, guint time, NfView *v)
{
    (void)w; (void)ctx; (void)time;
    drop_highlight(v, NULL);
    stop_autoscroll(v);
}

static gboolean on_drag_drop(GtkWidget *w, GdkDragContext *ctx, int x, int y, guint time, NfView *v)
{
    (void)x; (void)y; (void)v;
    gtk_drag_get_data(w, ctx, gdk_atom_intern_static_string("text/uri-list"), time);
    return TRUE;
}

static void on_drag_data_received(GtkWidget *w, GdkDragContext *ctx, int x, int y, GtkSelectionData *sel,
                                  guint info, guint time, NfView *v)
{
    (void)info;
    g_signal_stop_emission_by_name(w, "drag-data-received"); /* the stock handler would finish the drag again */
    drop_highlight(v, NULL);
    stop_autoscroll(v);

    GdkDragAction act = gdk_drag_context_get_selected_action(ctx);
    GFile *dest = drop_target(v, w, ctx, x, y, NULL);
    char **uris = gtk_selection_data_get_uris(sel);
    gboolean ok = FALSE;
    if (uris && dest && (act & (GDK_ACTION_COPY | GDK_ACTION_MOVE))) {
        GList *files = NULL;
        for (int i = 0; uris[i]; i++)
            files = g_list_prepend(files, g_file_new_for_uri(uris[i]));
        files = g_list_reverse(files);
        nf_ops_start(GTK_WINDOW(gtk_widget_get_toplevel(v->stack)),
                     act & GDK_ACTION_MOVE ? NF_MOVE : NF_COPY, files, dest);
        g_list_free_full(files, g_object_unref);
        ok = TRUE;
    }
    g_strfreev(uris);
    g_clear_object(&dest);
    gtk_drag_finish(ctx, ok, FALSE, time); /* never "delete": moving is done by the operation */
}

static void dnd_setup(NfView *v)
{
    const GdkDragAction actions = GDK_ACTION_COPY | GDK_ACTION_MOVE;
    gtk_tree_view_enable_model_drag_source(GTK_TREE_VIEW(v->tree), GDK_BUTTON1_MASK, dnd_targets, 1, actions);
    gtk_icon_view_enable_model_drag_source(GTK_ICON_VIEW(v->icons), GDK_BUTTON1_MASK, dnd_targets, 1, actions);
    GtkWidget *views[] = { v->tree, v->icons };
    for (int i = 0; i < 2; i++) {
        gtk_drag_dest_set(views[i], 0, dnd_targets, 1, actions);
        g_signal_connect(views[i], "drag-data-get", G_CALLBACK(on_drag_data_get), v);
        g_signal_connect(views[i], "drag-data-delete", G_CALLBACK(on_drag_data_delete), v);
        g_signal_connect(views[i], "drag-motion", G_CALLBACK(on_drag_motion), v);
        g_signal_connect(views[i], "drag-leave", G_CALLBACK(on_drag_leave), v);
        g_signal_connect(views[i], "drag-drop", G_CALLBACK(on_drag_drop), v);
        g_signal_connect(views[i], "drag-data-received", G_CALLBACK(on_drag_data_received), v);
    }
}

static void on_destroy(GtkWidget *w, NfView *v)
{
    (void)w;
    stop_autoscroll(v);
    g_cancellable_cancel(v->cancel);
    g_clear_object(&v->cancel);
    if (v->monitor) {
        g_file_monitor_cancel(v->monitor);
        g_clear_object(&v->monitor);
    }
    if (v->reload_id)
        g_source_remove(v->reload_id);
    g_signal_handlers_disconnect_by_data(gtk_tree_view_get_selection(GTK_TREE_VIEW(v->tree)), v);
    g_signal_handlers_disconnect_by_data(v->icons, v);
    g_signal_handlers_disconnect_by_data(v->tree, v);
    g_signal_handlers_disconnect_by_data(v->sort, v);
    g_clear_object(&v->sort);
    g_clear_object(&v->filter);
    g_clear_object(&v->store);
    g_clear_object(&v->dir);
    g_list_free_full(v->back, g_object_unref);
    g_list_free_full(v->forward, g_object_unref);
    g_clear_pointer(&v->reselect, g_hash_table_destroy);
    g_list_free_full(v->saved, (GDestroyNotify)gtk_tree_path_free);
    g_free(v->needle);
    g_free(v->free_text);
    g_free(v);
}

static void on_selection(gpointer widget, NfView *v)
{
    (void)widget;
    if (v->sort && !v->clearing)
        update_status(v);
}

/* filter + sort on top of the store. load() builds them anew: a sort model that has been used re-numbers all its
 * rows on every insert, so a 50 000-file folder took minutes to fill. */
static void on_sort_changed(GtkTreeSortable *sortable, NfView *v);
static gboolean visible(GtkTreeModel *m, GtkTreeIter *it, gpointer data);

static void build_models(NfView *v)
{
    v->filter = gtk_tree_model_filter_new(GTK_TREE_MODEL(v->store), NULL);
    gtk_tree_model_filter_set_visible_func(GTK_TREE_MODEL_FILTER(v->filter), visible, v, NULL);
    v->sort = gtk_tree_model_sort_new_with_model(v->filter);
    static const int cols[] = { C_NAME, C_SIZE, C_TYPE, C_TIME };
    for (guint i = 0; i < G_N_ELEMENTS(cols); i++) {
        SortKey *key = g_new0(SortKey, 1);
        key->v = v;
        key->col = cols[i];
        gtk_tree_sortable_set_sort_func(GTK_TREE_SORTABLE(v->sort), cols[i], compare, key, g_free);
    }
    {   /* the order the person chose last time */
        NfSettings *cfg = nf_settings();
        int col = !strcmp(cfg->sort, "size") ? C_SIZE : !strcmp(cfg->sort, "type") ? C_TYPE
                : !strcmp(cfg->sort, "modified") ? C_TIME : C_NAME;
        gtk_tree_sortable_set_sort_column_id(GTK_TREE_SORTABLE(v->sort), col,
                                             cfg->sort_desc ? GTK_SORT_DESCENDING : GTK_SORT_ASCENDING);
        g_signal_connect(v->sort, "sort-column-changed", G_CALLBACK(on_sort_changed), v);
    }

}

NfView *nf_view_new(GFile *dir, NfViewNotify changed, gpointer data)
{
    NfView *v = g_new0(NfView, 1);
    v->changed = changed;
    v->data = data;
    v->store = gtk_list_store_new(N_COLS, G_TYPE_ICON, G_TYPE_STRING, G_TYPE_STRING, G_TYPE_STRING,
                                  G_TYPE_STRING, G_TYPE_INT64, G_TYPE_INT64, G_TYPE_BOOLEAN, G_TYPE_FILE, GDK_TYPE_PIXBUF,
                                  G_TYPE_STRING, G_TYPE_STRING, G_TYPE_STRING, G_TYPE_STRING);
    build_models(v);

    v->tree = gtk_tree_view_new_with_model(v->sort);
    add_column(v, _("Name"), C_NAME, C_NAME, TRUE);
    add_column(v, _("Size"), C_SIZE_TEXT, C_SIZE, FALSE);
    add_column(v, _("Type"), C_TYPE, C_TYPE, FALSE);
    add_column(v, _("Modified"), C_TIME_TEXT, C_TIME, FALSE);
    add_column(v, _("Permissions"), C_PERM, C_PERM, FALSE);
    add_column(v, _("Owner"), C_OWNER, C_OWNER, FALSE);
    add_column(v, _("Group"), C_GROUP, C_GROUP, FALSE);
    add_column(v, _("Accessed"), C_ATIME_TEXT, C_ATIME_TEXT, FALSE);
    nf_view_set_columns(v, nf_settings()->columns);
    gtk_tree_view_set_enable_search(GTK_TREE_VIEW(v->tree), TRUE);
    gtk_tree_view_set_search_column(GTK_TREE_VIEW(v->tree), C_NAME);
    gtk_tree_view_set_rubber_banding(GTK_TREE_VIEW(v->tree), TRUE);
    GtkTreeSelection *sel = gtk_tree_view_get_selection(GTK_TREE_VIEW(v->tree));
    gtk_tree_selection_set_mode(sel, GTK_SELECTION_MULTIPLE);
    gtk_tree_selection_set_select_function(sel, sel_allowed, v, NULL);

    v->icons = gtk_icon_view_new_with_model(v->sort);
    GtkCellLayout *layout = GTK_CELL_LAYOUT(v->icons);
    GtkCellRenderer *pix = gtk_cell_renderer_pixbuf_new();
    g_object_set(pix, "stock-size", GTK_ICON_SIZE_DIALOG, NULL);
    v->pix_icons = pix;

    gtk_cell_layout_pack_start(layout, pix, FALSE);
    gtk_cell_layout_set_cell_data_func(layout, pix, icon_data, NULL, NULL);
    GtkCellRenderer *label = gtk_cell_renderer_text_new();
    g_object_set(label, "wrap-mode", PANGO_WRAP_WORD_CHAR, "wrap-width", 100,
                 "alignment", PANGO_ALIGN_CENTER, "xalign", 0.5, NULL);
    gtk_cell_layout_pack_start(layout, label, FALSE);
    gtk_cell_layout_add_attribute(layout, label, "text", C_NAME);
    gtk_icon_view_set_item_width(GTK_ICON_VIEW(v->icons), 110);
    gtk_icon_view_set_selection_mode(GTK_ICON_VIEW(v->icons), GTK_SELECTION_MULTIPLE);

    v->stack = gtk_stack_new();
    GtkWidget *pages[] = { v->tree, v->icons };
    for (int i = 0; i < 2; i++) {
        GtkWidget *scroll = gtk_scrolled_window_new(NULL, NULL);
        gtk_container_add(GTK_CONTAINER(scroll), pages[i]);
        gtk_stack_add_named(GTK_STACK(v->stack), scroll, i ? "icons" : "list");
        g_signal_connect(pages[i], "button-press-event", G_CALLBACK(on_button), v);
        g_signal_connect(pages[i], "button-release-event", G_CALLBACK(on_release), v);
        g_signal_connect(pages[i], "drag-begin", G_CALLBACK(on_drag_begin_flag), v);
        g_signal_connect(pages[i], "drag-end", G_CALLBACK(on_drag_end_flag), v);
    }
    g_signal_connect(v->tree, "row-activated", G_CALLBACK(on_row_activated), v);
    g_signal_connect(v->icons, "item-activated", G_CALLBACK(on_item_activated), v);
    g_signal_connect(sel, "changed", G_CALLBACK(on_selection), v);
    g_signal_connect(v->icons, "selection-changed", G_CALLBACK(on_selection), v);
    g_signal_connect(v->stack, "destroy", G_CALLBACK(on_destroy), v);
    dnd_setup(v);
    gtk_widget_show_all(v->stack);

    v->dir = g_object_ref(dir);
    set_dir(v, dir);
    return v;
}

GtkWidget  *nf_view_widget(NfView *v) { return v->stack; }
GFile      *nf_view_dir(NfView *v)    { return v->dir; }
const char *nf_view_status(NfView *v) { return v->status; }
void        nf_view_focus(NfView *v)  { gtk_widget_grab_focus(v->use_icons ? v->icons : v->tree); }

void nf_view_set_hidden(NfView *v, gboolean show)
{
    if (v->hidden != show) {
        v->hidden = show;
        load(v);
    }
}

void nf_view_set_icons(NfView *v, gboolean icons)
{
    v->use_icons = icons;
    gtk_stack_set_visible_child_name(GTK_STACK(v->stack), icons ? "icons" : "list");
    update_status(v);
}

void nf_view_set_filter(NfView *v, const char *text, gboolean recursive)
{
    gboolean want_search = recursive && text && *text;
    g_free(v->needle);
    v->needle = NULL;
    if (want_search) {
        finish_load(v);
        detach(v);
        gtk_tree_model_filter_refilter(GTK_TREE_MODEL_FILTER(v->filter));
        attach(v);
        start_search(v, text);
        return;
    }
    if (v->searching) {          /* leaving a search: show the folder again */
        v->needle = text && *text ? g_utf8_casefold(text, -1) : NULL;
        load(v);
        return;
    }
    v->needle = text && *text ? g_utf8_casefold(text, -1) : NULL;
    if (!v->filter) { update_status(v); return; }
    detach(v);
    gtk_tree_model_filter_refilter(GTK_TREE_MODEL_FILTER(v->filter));
    attach(v);
    update_status(v);
}

/* ---- menu bar helpers: sort, selection, zoom ---- */
void nf_view_set_sort(NfView *v, const char *key, gboolean descending)
{
    int col = !strcmp(key, "size") ? C_SIZE : !strcmp(key, "type") ? C_TYPE : !strcmp(key, "modified") ? C_TIME : C_NAME;
    if (!v->sort)         /* still loading: the models are built from the settings when it ends */
        return;
    gtk_tree_sortable_set_sort_column_id(GTK_TREE_SORTABLE(v->sort), col,
                                         descending ? GTK_SORT_DESCENDING : GTK_SORT_ASCENDING);
}

static void select_row(NfView *v, GtkTreeIter *it, gboolean on)
{
    if (v->use_icons) {
        GtkTreePath *p = gtk_tree_model_get_path(v->sort, it);
        if (on) gtk_icon_view_select_path(GTK_ICON_VIEW(v->icons), p);
        else gtk_icon_view_unselect_path(GTK_ICON_VIEW(v->icons), p);
        gtk_tree_path_free(p);
    } else {
        GtkTreeSelection *s = gtk_tree_view_get_selection(GTK_TREE_VIEW(v->tree));
        if (on) gtk_tree_selection_select_iter(s, it);
        else gtk_tree_selection_unselect_iter(s, it);
    }
}

static gboolean nf_row_is_selected(NfView *v, GtkTreeIter *it)
{
    if (v->use_icons) {
        GtkTreePath *p = gtk_tree_model_get_path(v->sort, it);
        gboolean r = gtk_icon_view_path_is_selected(GTK_ICON_VIEW(v->icons), p);
        gtk_tree_path_free(p);
        return r;
    }
    return gtk_tree_selection_iter_is_selected(gtk_tree_view_get_selection(GTK_TREE_VIEW(v->tree)), it);
}

void nf_view_invert_selection(NfView *v)
{
    if (!v->sort)
        return;
    GtkTreeIter it;
    for (gboolean ok = gtk_tree_model_get_iter_first(v->sort, &it); ok; ok = gtk_tree_model_iter_next(v->sort, &it))
        select_row(v, &it, !nf_row_is_selected(v, &it));
}

/* select (or deselect) the items whose name matches a pattern such as *.txt; returns how many matched */
int nf_view_select_pattern(NfView *v, const char *pattern, gboolean select)
{
    if (!v->sort)
        return 0;
    char *pat = g_utf8_casefold(pattern, -1);
    int n = 0;
    GtkTreeIter it;
    if (!select) gtk_tree_selection_unselect_all(gtk_tree_view_get_selection(GTK_TREE_VIEW(v->tree)));
    for (gboolean ok = gtk_tree_model_get_iter_first(v->sort, &it); ok; ok = gtk_tree_model_iter_next(v->sort, &it)) {
        char *name = NULL;
        gtk_tree_model_get(v->sort, &it, C_NAME, &name, -1);
        char *fold = name ? g_utf8_casefold(name, -1) : NULL;
        if (fold && g_pattern_match_simple(pat, fold)) { select_row(v, &it, select); n++; }
        g_free(fold);
        g_free(name);
    }
    g_free(pat);
    return n;
}

/* Icon sizes are GTK's stock steps: the list goes 16/18/24/32 px, the icon view 24/32/48 px.
 * delta: +1 bigger, -1 smaller, 0 back to normal (applies to the view that is showing) */
void nf_view_zoom(NfView *v, int delta)
{
    static const GtkIconSize list_sizes[] = { GTK_ICON_SIZE_MENU, GTK_ICON_SIZE_SMALL_TOOLBAR,
                                              GTK_ICON_SIZE_LARGE_TOOLBAR, GTK_ICON_SIZE_DND };
    static const GtkIconSize icon_sizes[] = { GTK_ICON_SIZE_LARGE_TOOLBAR, GTK_ICON_SIZE_DND, GTK_ICON_SIZE_DIALOG };
    static int zoom_list, zoom_icons = 2;
    (void)v;
    if (v->use_icons) {
        zoom_icons = delta == 0 ? 2 : CLAMP(zoom_icons + delta, 0, 2);
        g_object_set(v->pix_icons, "stock-size", icon_sizes[zoom_icons], NULL);
        gtk_icon_view_set_item_width(GTK_ICON_VIEW(v->icons), 70 + zoom_icons * 20);
        gtk_widget_queue_resize(v->icons);
    } else {
        zoom_list = delta == 0 ? 0 : CLAMP(zoom_list + delta, 0, 3);
        g_object_set(v->pix_list, "stock-size", list_sizes[zoom_list], NULL);
        gtk_widget_queue_resize(v->tree);
    }
}

/* which list columns show: comma list of name,size,type,modified,perm,owner,group,accessed */
void nf_view_set_columns(NfView *v, const char *csv)
{
    static const struct { int col; const char *id; } ids[] = {
        { C_SIZE_TEXT, "size" }, { C_TYPE, "type" }, { C_TIME_TEXT, "modified" },
        { C_PERM, "perm" }, { C_OWNER, "owner" }, { C_GROUP, "group" }, { C_ATIME_TEXT, "accessed" } };
    char **want = g_strsplit(csv && *csv ? csv : "size,type,modified", ",", -1);
    GList *cols = gtk_tree_view_get_columns(GTK_TREE_VIEW(v->tree));
    for (GList *l = cols; l; l = l->next) {
        int col = GPOINTER_TO_INT(g_object_get_data(G_OBJECT(l->data), "nf-colid"));
        gboolean show = col == C_NAME;
        for (guint i = 0; i < G_N_ELEMENTS(ids); i++)
            if (ids[i].col == col)
                show = g_strv_contains((const char *const *)want, ids[i].id);
        gtk_tree_view_column_set_visible(l->data, show);
    }
    g_list_free(cols);
    g_strfreev(want);
}

void nf_view_set_content(NfView *v, gboolean on, gboolean subfolders)
{
    v->content = on;
    v->content_flat = on && !subfolders;
}
