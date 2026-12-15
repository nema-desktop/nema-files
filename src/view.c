#include "nema-files.h"

enum { C_ICON, C_NAME, C_SIZE_TEXT, C_TYPE, C_TIME_TEXT, C_SIZE, C_TIME, C_ISDIR, C_FILE, N_COLS };

#define ATTRS "standard::name,standard::display-name,standard::type,standard::size,standard::icon," \
              "standard::content-type,standard::is-hidden,standard::is-backup,standard::target-uri,time::modified"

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
    GHashTable   *reselect;
    char          status[160];
    NfViewNotify  changed;
    gpointer      data;
};

static void load(NfView *v);
static void detach(NfView *v);
static void attach(NfView *v);

static void notify(NfView *v) { v->changed(v, v->data); }

static void update_status(NfView *v)
{
    int items = gtk_tree_model_iter_n_children(v->sort, NULL);
    GList *sel = nf_view_selected(v);
    int n = g_list_length(sel);
    g_list_free_full(sel, g_object_unref);
    if (n)
        g_snprintf(v->status, sizeof v->status, "%d of %d selected", n, items);
    else
        g_snprintf(v->status, sizeof v->status, "%d items", items);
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

static void add_row(NfView *v, GFileInfo *info)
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
    GFile *file = target && !g_file_has_uri_scheme(v->dir, "trash")
                ? g_file_new_for_uri(target)
                : g_file_get_child(v->dir, g_file_info_get_name(info));
    if (g_file_info_get_file_type(info) == G_FILE_TYPE_MOUNTABLE ||
        g_file_info_get_file_type(info) == G_FILE_TYPE_SHORTCUT)
        is_dir = TRUE;

    gtk_list_store_insert_with_values(v->store, NULL, -1,
        C_ICON, g_file_info_get_icon(info), C_NAME, g_file_info_get_display_name(info),
        C_SIZE_TEXT, size_text, C_TYPE, type, C_TIME_TEXT, time_text,
        C_SIZE, (gint64)size, C_TIME, mtime, C_ISDIR, is_dir, C_FILE, file, -1);

    g_object_unref(file);
    if (dt)
        g_date_time_unref(dt);
    g_free(type);
    g_free(size_text);
    g_free(time_text);
}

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
            restore_selection(l->v), update_status(l->v);
        g_clear_error(&error);
        load_free(l);
        return;
    }
    for (GList *i = infos; i; i = i->next)
        add_row(l->v, i->data);
    g_list_free_full(infos, g_object_unref);
    g_file_enumerator_next_files_async(l->en, 200, G_PRIORITY_DEFAULT, l->cancel, on_batch, l);
}

static void on_enumerate(GObject *src, GAsyncResult *res, gpointer data)
{
    Load *l = data;
    GError *error = NULL;
    l->en = g_file_enumerate_children_finish(G_FILE(src), res, &error);
    if (!l->en || g_cancellable_is_cancelled(l->cancel)) {
        if (!g_cancellable_is_cancelled(l->cancel)) {
            g_snprintf(l->v->status, sizeof l->v->status, "%s", error->message);
            notify(l->v);
        }
        g_clear_error(&error);
        load_free(l);
        return;
    }
    g_file_enumerator_next_files_async(l->en, 200, G_PRIORITY_DEFAULT, l->cancel, on_batch, l);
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
    gtk_tree_view_set_model(GTK_TREE_VIEW(v->tree), v->sort);
    gtk_icon_view_set_model(GTK_ICON_VIEW(v->icons), v->sort);
    gtk_tree_view_set_search_column(GTK_TREE_VIEW(v->tree), C_NAME);
    v->clearing = FALSE;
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
    attach(v);
    g_strlcpy(v->status, "Loading…", sizeof v->status);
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
        nf_error(win, "This file is in the trash", "Restore it first, then open it.");
        return;
    }
    char *uri = g_file_get_uri(file);
    GError *error = NULL;
    if (!gtk_show_uri_on_window(win, uri, GDK_CURRENT_TIME, &error)) {
        nf_error(win, "Cannot open the file", error->message);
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
static gboolean on_button(GtkWidget *w, GdkEventButton *e, NfView *v)
{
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

static void add_column(NfView *v, const char *title, int text_col, int sort_col, gboolean expand)
{
    GtkTreeViewColumn *c = gtk_tree_view_column_new();
    gtk_tree_view_column_set_title(c, title);
    if (text_col == C_NAME) {
        GtkCellRenderer *icon = gtk_cell_renderer_pixbuf_new();
        gtk_tree_view_column_pack_start(c, icon, FALSE);
        gtk_tree_view_column_add_attribute(c, icon, "gicon", C_ICON);
    }
    GtkCellRenderer *text = gtk_cell_renderer_text_new();
    if (expand)
        g_object_set(text, "ellipsize", PANGO_ELLIPSIZE_END, NULL);
    gtk_tree_view_column_pack_start(c, text, TRUE);
    gtk_tree_view_column_add_attribute(c, text, "text", text_col);
    gtk_tree_view_column_set_expand(c, expand);
    gtk_tree_view_column_set_resizable(c, TRUE);
    gtk_tree_view_column_set_sort_column_id(c, sort_col);
    gtk_tree_view_append_column(GTK_TREE_VIEW(v->tree), c);
}

static void on_destroy(GtkWidget *w, NfView *v)
{
    (void)w;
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
    g_clear_object(&v->sort);
    g_clear_object(&v->filter);
    g_clear_object(&v->store);
    g_clear_object(&v->dir);
    g_list_free_full(v->back, g_object_unref);
    g_list_free_full(v->forward, g_object_unref);
    g_clear_pointer(&v->reselect, g_hash_table_destroy);
    g_free(v->needle);
    g_free(v);
}

static void on_selection(gpointer widget, NfView *v)
{
    (void)widget;
    if (v->sort && !v->clearing)
        update_status(v);
}

NfView *nf_view_new(GFile *dir, NfViewNotify changed, gpointer data)
{
    NfView *v = g_new0(NfView, 1);
    v->changed = changed;
    v->data = data;
    v->store = gtk_list_store_new(N_COLS, G_TYPE_ICON, G_TYPE_STRING, G_TYPE_STRING, G_TYPE_STRING,
                                  G_TYPE_STRING, G_TYPE_INT64, G_TYPE_INT64, G_TYPE_BOOLEAN, G_TYPE_FILE);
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
    gtk_tree_sortable_set_sort_column_id(GTK_TREE_SORTABLE(v->sort), C_NAME, GTK_SORT_ASCENDING);

    v->tree = gtk_tree_view_new_with_model(v->sort);
    add_column(v, "Name", C_NAME, C_NAME, TRUE);
    add_column(v, "Size", C_SIZE_TEXT, C_SIZE, FALSE);
    add_column(v, "Type", C_TYPE, C_TYPE, FALSE);
    add_column(v, "Modified", C_TIME_TEXT, C_TIME, FALSE);
    gtk_tree_view_set_enable_search(GTK_TREE_VIEW(v->tree), TRUE);
    gtk_tree_view_set_search_column(GTK_TREE_VIEW(v->tree), C_NAME);
    gtk_tree_view_set_rubber_banding(GTK_TREE_VIEW(v->tree), TRUE);
    GtkTreeSelection *sel = gtk_tree_view_get_selection(GTK_TREE_VIEW(v->tree));
    gtk_tree_selection_set_mode(sel, GTK_SELECTION_MULTIPLE);

    v->icons = gtk_icon_view_new_with_model(v->sort);
    GtkCellLayout *layout = GTK_CELL_LAYOUT(v->icons);
    GtkCellRenderer *pix = gtk_cell_renderer_pixbuf_new();
    g_object_set(pix, "stock-size", GTK_ICON_SIZE_DIALOG, NULL);
    gtk_cell_layout_pack_start(layout, pix, FALSE);
    gtk_cell_layout_add_attribute(layout, pix, "gicon", C_ICON);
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
    }
    g_signal_connect(v->tree, "row-activated", G_CALLBACK(on_row_activated), v);
    g_signal_connect(v->icons, "item-activated", G_CALLBACK(on_item_activated), v);
    g_signal_connect(sel, "changed", G_CALLBACK(on_selection), v);
    g_signal_connect(v->icons, "selection-changed", G_CALLBACK(on_selection), v);
    g_signal_connect(v->stack, "destroy", G_CALLBACK(on_destroy), v);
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

void nf_view_set_filter(NfView *v, const char *text)
{
    g_free(v->needle);
    v->needle = text && *text ? g_utf8_casefold(text, -1) : NULL;
    detach(v);
    gtk_tree_model_filter_refilter(GTK_TREE_MODEL_FILTER(v->filter));
    attach(v);
    update_status(v);
}
