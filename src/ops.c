/* File operations run in a worker thread; the UI only shows progress.
 * Rules: never overwrite, never follow symlinks, never delete a source
 * unless it was fully copied. */
#include "nema-files.h"

typedef struct {
    NfOpKind      kind;
    GList        *files;
    GFile        *dest;
    GCancellable *cancel;
    GtkWindow    *parent;
    GtkWidget    *dialog, *label, *bar;
    guint         timer;
    GMutex        lock;
    char         *current;
    guint         done, total;
} Op;

static gpointer ref_file(gconstpointer f, gpointer data)
{
    (void)data;
    return g_object_ref((gpointer)f);
}

static void set_current(Op *op, GFile *f)
{
    g_mutex_lock(&op->lock);
    g_free(op->current);
    op->current = g_file_get_basename(f);
    g_mutex_unlock(&op->lock);
}

static gboolean delete_tree(Op *op, GFile *f, GError **error)
{
    if (g_cancellable_set_error_if_cancelled(op->cancel, error))
        return FALSE;
    set_current(op, f);
    if (g_file_query_file_type(f, G_FILE_QUERY_INFO_NOFOLLOW_SYMLINKS, op->cancel) == G_FILE_TYPE_DIRECTORY
        && !g_file_has_uri_scheme(f, "trash")) {
        GFileEnumerator *en = g_file_enumerate_children(f, G_FILE_ATTRIBUTE_STANDARD_NAME,
                                  G_FILE_QUERY_INFO_NOFOLLOW_SYMLINKS, op->cancel, error);
        if (!en)
            return FALSE;
        for (;;) {
            GFile *child = NULL;
            if (!g_file_enumerator_iterate(en, NULL, &child, op->cancel, error)) {
                g_object_unref(en);
                return FALSE;
            }
            if (!child)
                break;
            if (!delete_tree(op, child, error)) {
                g_object_unref(en);
                return FALSE;
            }
        }
        g_object_unref(en);
    }
    return g_file_delete(f, op->cancel, error);
}

static gboolean copy_tree(Op *op, GFile *src, GFile *dst, GError **error)
{
    if (g_cancellable_set_error_if_cancelled(op->cancel, error))
        return FALSE;
    set_current(op, src);
    GFileType type = g_file_query_file_type(src, G_FILE_QUERY_INFO_NOFOLLOW_SYMLINKS, op->cancel);

    if (type == G_FILE_TYPE_SPECIAL) {
        g_set_error(error, G_IO_ERROR, G_IO_ERROR_NOT_SUPPORTED, "Special files cannot be copied");
        return FALSE;
    }
    if (type != G_FILE_TYPE_DIRECTORY)
        return g_file_copy(src, dst, G_FILE_COPY_NOFOLLOW_SYMLINKS | G_FILE_COPY_ALL_METADATA,
                           op->cancel, NULL, NULL, error);

    if (!g_file_make_directory(dst, op->cancel, error))
        return FALSE;
    GFileEnumerator *en = g_file_enumerate_children(src, G_FILE_ATTRIBUTE_STANDARD_NAME,
                              G_FILE_QUERY_INFO_NOFOLLOW_SYMLINKS, op->cancel, error);
    if (!en)
        return FALSE;
    gboolean ok = TRUE;
    while (ok) {
        GFileInfo *info = NULL;
        GFile *child = NULL;
        ok = g_file_enumerator_iterate(en, &info, &child, op->cancel, error);
        if (!ok || !info)
            break;
        GFile *target = g_file_get_child(dst, g_file_info_get_name(info));
        ok = copy_tree(op, child, target, error);
        g_object_unref(target);
    }
    g_object_unref(en);
    /* permissions last, so a read-only folder can still be filled */
    if (ok)
        g_file_copy_attributes(src, dst, G_FILE_COPY_ALL_METADATA, op->cancel, NULL);
    return ok;
}

/* "a.txt" -> "a (copy).txt", "a (copy 2).txt", ... */
static GFile *free_name(GFile *dir, GFile *src, gboolean is_dir)
{
    char *base = g_file_get_basename(src);
    GFile *t = g_file_get_child(dir, base);
    const char *dot = is_dir ? NULL : strrchr(base, '.');
    if (dot == base)
        dot = NULL;
    char *stem = dot ? g_strndup(base, dot - base) : g_strdup(base);

    for (int i = 1; g_file_query_file_type(t, G_FILE_QUERY_INFO_NOFOLLOW_SYMLINKS, NULL) != G_FILE_TYPE_UNKNOWN; i++) {
        char *name = i == 1 ? g_strdup_printf("%s (copy)%s", stem, dot ? dot : "")
                            : g_strdup_printf("%s (copy %d)%s", stem, i, dot ? dot : "");
        g_object_unref(t);
        t = g_file_get_child(dir, name);
        g_free(name);
    }
    g_free(stem);
    g_free(base);
    return t;
}

static gboolean transfer(Op *op, GFile *src, GError **error)
{
    if (g_file_equal(src, op->dest) || g_file_has_prefix(op->dest, src)) {
        g_set_error(error, G_IO_ERROR, G_IO_ERROR_WOULD_RECURSE, "A folder cannot be put inside itself");
        return FALSE;
    }
    GFile *parent = g_file_get_parent(src);
    gboolean same_dir = parent && g_file_equal(parent, op->dest);
    g_clear_object(&parent);
    if (op->kind == NF_MOVE && same_dir)
        return TRUE;

    gboolean is_dir = g_file_query_file_type(src, G_FILE_QUERY_INFO_NOFOLLOW_SYMLINKS, NULL) == G_FILE_TYPE_DIRECTORY;
    GFile *target = free_name(op->dest, src, is_dir);
    gboolean ok = FALSE;

    if (op->kind == NF_MOVE) {
        /* a plain rename when both are on the same filesystem */
        ok = g_file_move(src, target, G_FILE_COPY_NOFOLLOW_SYMLINKS | G_FILE_COPY_NO_FALLBACK_FOR_MOVE,
                         op->cancel, NULL, NULL, error);
        if (!ok && (g_error_matches(*error, G_IO_ERROR, G_IO_ERROR_NOT_SUPPORTED) ||
                    g_error_matches(*error, G_IO_ERROR, G_IO_ERROR_WOULD_RECURSE))) {
            g_clear_error(error);
            ok = copy_tree(op, src, target, error) && delete_tree(op, src, error);
        }
    } else {
        ok = copy_tree(op, src, target, error);
    }
    g_object_unref(target);
    return ok;
}

static gboolean restore(Op *op, GFile *f, GError **error)
{
    GFileInfo *info = g_file_query_info(f, G_FILE_ATTRIBUTE_TRASH_ORIG_PATH, G_FILE_QUERY_INFO_NOFOLLOW_SYMLINKS,
                                        op->cancel, error);
    if (!info)
        return FALSE;
    const char *path = g_file_info_get_attribute_byte_string(info, G_FILE_ATTRIBUTE_TRASH_ORIG_PATH);
    gboolean ok = FALSE;
    if (path) {
        GFile *target = g_file_new_for_path(path);
        ok = g_file_move(f, target, G_FILE_COPY_NOFOLLOW_SYMLINKS, op->cancel, NULL, NULL, error);
        g_object_unref(target);
    } else {
        g_set_error(error, G_IO_ERROR, G_IO_ERROR_FAILED, "The original location is unknown");
    }
    g_object_unref(info);
    return ok;
}

static void worker(GTask *task, gpointer source, gpointer data, GCancellable *cancel)
{
    (void)source; (void)cancel;
    Op *op = data;
    GString *errors = g_string_new(NULL);
    guint failed = 0;

    for (GList *l = op->files; l && !g_cancellable_is_cancelled(op->cancel); l = l->next) {
        GFile *f = l->data;
        GError *error = NULL;
        gboolean ok = FALSE;
        set_current(op, f);
        switch (op->kind) {
        case NF_COPY:
        case NF_MOVE:    ok = transfer(op, f, &error); break;
        case NF_TRASH:   ok = g_file_trash(f, op->cancel, &error); break;
        case NF_DELETE:  ok = delete_tree(op, f, &error); break;
        case NF_RESTORE: ok = restore(op, f, &error); break;
        }
        if (!ok && !g_error_matches(error, G_IO_ERROR, G_IO_ERROR_CANCELLED) && failed++ < 8) {
            char *name = g_file_get_basename(f);
            g_string_append_printf(errors, "%s: %s\n", name, error ? error->message : "failed");
            g_free(name);
        }
        g_clear_error(&error);
        g_mutex_lock(&op->lock);
        op->done++;
        g_mutex_unlock(&op->lock);
    }
    if (failed > 8)
        g_string_append_printf(errors, "… and %u more\n", failed - 8);
    g_task_return_pointer(task, g_string_free(errors, FALSE), g_free);
}

static gboolean tick(gpointer data)
{
    Op *op = data;
    g_mutex_lock(&op->lock);
    gtk_label_set_text(GTK_LABEL(op->label), op->current ? op->current : "");
    char *count = g_strdup_printf("%u / %u", op->done, op->total);
    g_mutex_unlock(&op->lock);
    gtk_progress_bar_set_text(GTK_PROGRESS_BAR(op->bar), count);
    gtk_progress_bar_pulse(GTK_PROGRESS_BAR(op->bar));
    g_free(count);
    gtk_widget_show_all(op->dialog); /* only appears for slow operations */
    return G_SOURCE_CONTINUE;
}

static void finished(GObject *source, GAsyncResult *res, gpointer data)
{
    (void)source;
    Op *op = data;
    char *errors = g_task_propagate_pointer(G_TASK(res), NULL);
    g_source_remove(op->timer);
    gtk_widget_destroy(op->dialog);
    if (errors && *errors)
        nf_error(op->parent, "Some items could not be processed", errors);
    g_free(errors);

    g_list_free_full(op->files, g_object_unref);
    g_clear_object(&op->dest);
    g_clear_object(&op->parent);
    g_object_unref(op->cancel);
    g_mutex_clear(&op->lock);
    g_free(op->current);
    g_free(op);
    g_application_release(g_application_get_default());
}

static void on_response(GtkDialog *d, int response, gpointer data)
{
    (void)d; (void)response;
    g_cancellable_cancel(((Op *)data)->cancel);
}

void nf_ops_start(GtkWindow *parent, NfOpKind kind, GList *files, GFile *dest)
{
    static const char *titles[] = { "Copying", "Moving", "Moving to trash", "Deleting", "Restoring" };
    if (!files)
        return;
    Op *op = g_new0(Op, 1);
    op->kind = kind;
    op->files = g_list_copy_deep(files, ref_file, NULL);
    op->total = g_list_length(files);
    op->dest = dest ? g_object_ref(dest) : NULL;
    op->parent = parent ? g_object_ref(parent) : NULL;
    op->cancel = g_cancellable_new();
    g_mutex_init(&op->lock);

    op->dialog = gtk_dialog_new_with_buttons(titles[kind], parent, GTK_DIALOG_DESTROY_WITH_PARENT,
                                             "_Cancel", GTK_RESPONSE_CANCEL, NULL);
    g_object_ref(op->dialog);
    GtkWidget *box = gtk_dialog_get_content_area(GTK_DIALOG(op->dialog));
    gtk_container_set_border_width(GTK_CONTAINER(box), 12);
    op->label = gtk_label_new("");
    gtk_label_set_ellipsize(GTK_LABEL(op->label), PANGO_ELLIPSIZE_MIDDLE);
    gtk_widget_set_size_request(op->label, 360, -1);
    op->bar = gtk_progress_bar_new();
    gtk_progress_bar_set_show_text(GTK_PROGRESS_BAR(op->bar), TRUE);
    gtk_box_pack_start(GTK_BOX(box), op->label, FALSE, FALSE, 4);
    gtk_box_pack_start(GTK_BOX(box), op->bar, FALSE, FALSE, 4);
    g_signal_connect(op->dialog, "response", G_CALLBACK(on_response), op);
    g_signal_connect(op->dialog, "delete-event", G_CALLBACK(gtk_true), NULL);

    g_application_hold(g_application_get_default()); /* finish even if the window closes */
    op->timer = g_timeout_add(400, tick, op);
    GTask *task = g_task_new(NULL, NULL, finished, op);
    g_task_set_task_data(task, op, NULL);
    g_task_run_in_thread(task, worker);
    g_object_unref(task);
}
