/* Rename many items at once: find/replace in names, or a numbered sequence.
 * The preview is live; nothing happens until OK. The renames go through temporary names, so a set
 * like a->b, b->a cannot trip over itself, and the whole batch is one undo step. */
#include "nema-files.h"
#include <unistd.h>

typedef struct {
    GList     *files;                 /* GFile* */
    guint      n;
    char     **olds, **news;
    GtkWidget *mode, *find, *repl, *tmpl, *start, *digits, *grid_find, *grid_num, *ok, *warn;
    GtkListStore *store;
} Batch;

static char *ext_of(const char *name)       /* ".txt", or "" */
{
    const char *dot = strrchr(name, '.');
    return dot && dot != name ? g_strdup(dot) : g_strdup("");
}

static char *replace_all(const char *s, const char *find, const char *repl)
{
    if (!*find)
        return g_strdup(s);
    char **parts = g_strsplit(s, find, -1);
    char *out = g_strjoinv(repl, parts);
    g_strfreev(parts);
    return out;
}

static void recompute(Batch *b)
{
    gboolean numbering = gtk_combo_box_get_active(GTK_COMBO_BOX(b->mode)) == 1;
    const char *find = gtk_entry_get_text(GTK_ENTRY(b->find));
    const char *repl = gtk_entry_get_text(GTK_ENTRY(b->repl));
    const char *tmpl = gtk_entry_get_text(GTK_ENTRY(b->tmpl));
    int start = gtk_spin_button_get_value_as_int(GTK_SPIN_BUTTON(b->start));
    int digits = gtk_spin_button_get_value_as_int(GTK_SPIN_BUTTON(b->digits));

    gtk_widget_set_visible(b->grid_find, !numbering);
    gtk_widget_set_visible(b->grid_num, numbering);
    gtk_list_store_clear(b->store);

    GHashTable *taken = g_hash_table_new(g_str_hash, g_str_equal);
    const char *problem = NULL;
    gboolean changed = FALSE;
    for (guint i = 0; i < b->n; i++) {
        g_free(b->news[i]);
        if (numbering) {
            char *ext = g_file_query_file_type(g_list_nth_data(b->files, i), G_FILE_QUERY_INFO_NONE, NULL) == G_FILE_TYPE_DIRECTORY
                      ? g_strdup("") : ext_of(b->olds[i]);
            char *num = g_strdup_printf("%0*d", digits, start + (int)i);
            char *pattern = strstr(tmpl, "{n}") ? g_strdup(tmpl) : g_strconcat(tmpl, " {n}", NULL);
            char *name = replace_all(pattern, "{n}", num);
            b->news[i] = g_strconcat(name, ext, NULL);
            g_free(ext); g_free(num); g_free(pattern); g_free(name);
        } else {
            b->news[i] = replace_all(b->olds[i], find, repl);
        }
        const char *nn = b->news[i];
        if (strcmp(nn, b->olds[i]))
            changed = TRUE;
        if (!*nn || strchr(nn, '/') || !strcmp(nn, ".") || !strcmp(nn, ".."))
            problem = _("A name is empty or contains “/”.");
        else if (g_hash_table_contains(taken, nn))
            problem = _("Two items would get the same name.");
        g_hash_table_add(taken, b->news[i]);

        GtkTreeIter it;
        gtk_list_store_append(b->store, &it);
        gtk_list_store_set(b->store, &it, 0, b->olds[i], 1, nn, -1);
    }
    /* a new name must not be taken by something that is not itself being renamed */
    for (guint i = 0; i < b->n && !problem; i++) {
        if (!strcmp(b->news[i], b->olds[i]))
            continue;
        GFile *parent = g_file_get_parent(g_list_nth_data(b->files, i));
        GFile *target = g_file_get_child(parent, b->news[i]);
        gboolean exists = g_file_query_exists(target, NULL);
        g_object_unref(parent);
        g_object_unref(target);
        if (exists) {
            gboolean moving = FALSE;       /* ...unless that item is renamed away in this batch */
            for (guint k = 0; k < b->n; k++)
                if (k != i && !strcmp(b->olds[k], b->news[i]) && strcmp(b->news[k], b->olds[k]))
                    moving = TRUE;
            if (!moving)
                problem = _("A name is already used in this folder.");
        }
    }
    g_hash_table_destroy(taken);
    gtk_label_set_text(GTK_LABEL(b->warn), problem ? problem : "");
    gtk_widget_set_sensitive(b->ok, changed && !problem);
}

static void on_changed(GtkWidget *w, Batch *b)
{
    (void)w;
    recompute(b);
}

static void unref_maybe(gpointer p)
{
    if (p)
        g_object_unref(p);
}

static void apply(GtkWindow *parent, Batch *b)
{
    GList *renamed = NULL, *originals = NULL;
    GPtrArray *tmp = g_ptr_array_new_with_free_func(unref_maybe);
    GError *error = NULL;
    guint stage1 = 0;
    guint pid = (guint)getpid();

    for (guint i = 0; i < b->n; i++) {      /* phase 1: out of the way */
        GFile *f = g_list_nth_data(b->files, i);
        if (!strcmp(b->news[i], b->olds[i])) {
            g_ptr_array_add(tmp, NULL);
            continue;
        }
        GFile *parent_dir = g_file_get_parent(f);
        char *tn = g_strdup_printf(".nf-rename-%u-%u", pid, i);
        GFile *t = g_file_get_child(parent_dir, tn);
        g_free(tn);
        g_object_unref(parent_dir);
        if (!g_file_move(f, t, G_FILE_COPY_NOFOLLOW_SYMLINKS | G_FILE_COPY_NO_FALLBACK_FOR_MOVE, NULL, NULL, NULL, &error)) {
            g_object_unref(t);
            break;
        }
        g_ptr_array_add(tmp, t);
        stage1++;
    }
    gboolean ok = !error;
    if (ok) {                                /* phase 2: to the final names */
        for (guint i = 0; i < b->n; i++) {
            GFile *t = g_ptr_array_index(tmp, i);
            if (!t)
                continue;
            GFile *f = g_list_nth_data(b->files, i);
            GFile *parent_dir = g_file_get_parent(f);
            GFile *final = g_file_get_child(parent_dir, b->news[i]);
            g_object_unref(parent_dir);
            if (g_file_move(t, final, G_FILE_COPY_NOFOLLOW_SYMLINKS | G_FILE_COPY_NO_FALLBACK_FOR_MOVE, NULL, NULL, NULL, &error)) {
                renamed = g_list_append(renamed, final);
                originals = g_list_append(originals, g_object_ref(f));
                g_ptr_array_index(tmp, i) = NULL;
                g_object_unref(t);
            } else {
                g_object_unref(final);
                break;
            }
        }
    }
    if (error) {                             /* put back whatever is still under a temporary name */
        for (guint i = 0; i < tmp->len; i++) {
            GFile *t = g_ptr_array_index(tmp, i);
            if (t)
                g_file_move(t, g_list_nth_data(b->files, i), G_FILE_COPY_NOFOLLOW_SYMLINKS, NULL, NULL, NULL, NULL);
        }
        nf_error(parent, _("Cannot rename"), error->message);
        g_clear_error(&error);
    }
    (void)stage1;
    nf_undo_push_renames(renamed, originals);
    g_list_free_full(renamed, g_object_unref);
    g_list_free_full(originals, g_object_unref);
    g_ptr_array_free(tmp, TRUE);
}

void nf_batch_rename(GtkWindow *parent, GList *files)
{
    if (!files || !files->next)
        return;
    Batch b = { 0 };
    b.files = files;
    b.n = g_list_length(files);
    b.olds = g_new0(char *, b.n + 1);
    b.news = g_new0(char *, b.n + 1);
    int i = 0;
    for (GList *l = files; l; l = l->next)
        b.olds[i++] = g_file_get_basename(l->data);

    GtkWidget *d = gtk_dialog_new_with_buttons(_("Rename items"), parent, GTK_DIALOG_MODAL,
                       _("_Cancel"), GTK_RESPONSE_CANCEL, _("_Rename"), GTK_RESPONSE_OK, NULL);
    b.ok = gtk_dialog_get_widget_for_response(GTK_DIALOG(d), GTK_RESPONSE_OK);
    gtk_dialog_set_default_response(GTK_DIALOG(d), GTK_RESPONSE_OK);
    gtk_window_set_default_size(GTK_WINDOW(d), 520, 460);
    GtkWidget *box = gtk_dialog_get_content_area(GTK_DIALOG(d));
    gtk_container_set_border_width(GTK_CONTAINER(box), 12);
    gtk_box_set_spacing(GTK_BOX(box), 8);

    b.mode = gtk_combo_box_text_new();
    gtk_combo_box_text_append_text(GTK_COMBO_BOX_TEXT(b.mode), _("Find and replace"));
    gtk_combo_box_text_append_text(GTK_COMBO_BOX_TEXT(b.mode), _("Number sequence"));
    gtk_combo_box_set_active(GTK_COMBO_BOX(b.mode), 0);
    gtk_box_pack_start(GTK_BOX(box), b.mode, FALSE, FALSE, 0);

    b.grid_find = gtk_grid_new();
    gtk_grid_set_row_spacing(GTK_GRID(b.grid_find), 6);
    gtk_grid_set_column_spacing(GTK_GRID(b.grid_find), 10);
    b.find = gtk_entry_new();
    b.repl = gtk_entry_new();
    gtk_entry_set_activates_default(GTK_ENTRY(b.find), TRUE);
    gtk_entry_set_activates_default(GTK_ENTRY(b.repl), TRUE);
    gtk_widget_set_hexpand(b.find, TRUE);
    gtk_widget_set_hexpand(b.repl, TRUE);
    gtk_grid_attach(GTK_GRID(b.grid_find), gtk_label_new(_("Find:")), 0, 0, 1, 1);
    gtk_grid_attach(GTK_GRID(b.grid_find), b.find, 1, 0, 1, 1);
    gtk_grid_attach(GTK_GRID(b.grid_find), gtk_label_new(_("Replace with:")), 0, 1, 1, 1);
    gtk_grid_attach(GTK_GRID(b.grid_find), b.repl, 1, 1, 1, 1);
    gtk_box_pack_start(GTK_BOX(box), b.grid_find, FALSE, FALSE, 0);

    b.grid_num = gtk_grid_new();
    gtk_grid_set_row_spacing(GTK_GRID(b.grid_num), 6);
    gtk_grid_set_column_spacing(GTK_GRID(b.grid_num), 10);
    b.tmpl = gtk_entry_new();
    gtk_entry_set_activates_default(GTK_ENTRY(b.tmpl), TRUE);
    gtk_entry_set_text(GTK_ENTRY(b.tmpl), _("Item {n}"));
    gtk_widget_set_hexpand(b.tmpl, TRUE);
    b.start = gtk_spin_button_new_with_range(0, 999999, 1);
    gtk_spin_button_set_value(GTK_SPIN_BUTTON(b.start), 1);
    b.digits = gtk_spin_button_new_with_range(1, 6, 1);
    gtk_grid_attach(GTK_GRID(b.grid_num), gtk_label_new(_("Name ({n} = number):")), 0, 0, 1, 1);
    gtk_grid_attach(GTK_GRID(b.grid_num), b.tmpl, 1, 0, 1, 1);
    gtk_grid_attach(GTK_GRID(b.grid_num), gtk_label_new(_("Start at:")), 0, 1, 1, 1);
    gtk_grid_attach(GTK_GRID(b.grid_num), b.start, 1, 1, 1, 1);
    gtk_grid_attach(GTK_GRID(b.grid_num), gtk_label_new(_("Digits:")), 0, 2, 1, 1);
    gtk_grid_attach(GTK_GRID(b.grid_num), b.digits, 1, 2, 1, 1);
    gtk_box_pack_start(GTK_BOX(box), b.grid_num, FALSE, FALSE, 0);

    b.store = gtk_list_store_new(2, G_TYPE_STRING, G_TYPE_STRING);
    GtkWidget *tree = gtk_tree_view_new_with_model(GTK_TREE_MODEL(b.store));
    gtk_tree_view_append_column(GTK_TREE_VIEW(tree), gtk_tree_view_column_new_with_attributes(_("Current name"), gtk_cell_renderer_text_new(), "text", 0, NULL));
    gtk_tree_view_append_column(GTK_TREE_VIEW(tree), gtk_tree_view_column_new_with_attributes(_("New name"), gtk_cell_renderer_text_new(), "text", 1, NULL));
    GtkWidget *sc = gtk_scrolled_window_new(NULL, NULL);
    gtk_widget_set_vexpand(sc, TRUE);
    gtk_container_add(GTK_CONTAINER(sc), tree);
    gtk_box_pack_start(GTK_BOX(box), sc, TRUE, TRUE, 0);
    b.warn = gtk_label_new("");
    gtk_label_set_xalign(GTK_LABEL(b.warn), 0);
    gtk_box_pack_start(GTK_BOX(box), b.warn, FALSE, FALSE, 0);

    g_signal_connect(b.mode, "changed", G_CALLBACK(on_changed), &b);
    g_signal_connect(b.find, "changed", G_CALLBACK(on_changed), &b);
    g_signal_connect(b.repl, "changed", G_CALLBACK(on_changed), &b);
    g_signal_connect(b.tmpl, "changed", G_CALLBACK(on_changed), &b);
    g_signal_connect(b.start, "value-changed", G_CALLBACK(on_changed), &b);
    g_signal_connect(b.digits, "value-changed", G_CALLBACK(on_changed), &b);
    gtk_widget_show_all(d);
    recompute(&b);

    if (gtk_dialog_run(GTK_DIALOG(d)) == GTK_RESPONSE_OK) {
        gtk_widget_hide(d);
        apply(parent, &b);
    }
    gtk_widget_destroy(d);
    g_object_unref(b.store);
    g_strfreev(b.olds);
    g_strfreev(b.news);
}
