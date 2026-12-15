/* File operations run in a worker thread; the UI only shows progress.
 * Rules: never overwrite without asking, never follow symlinks, never delete a
 * source unless it was fully copied or moved.
 *
 * Undo: every operation records what it did while it runs. Copies are undone by
 * moving the new items to the trash (nothing is deleted for good), moves by moving
 * the items back, trashing by restoring from the trash. Items that were replaced
 * after a conflict cannot be brought back, so they are not recorded. */
#include "nema-files.h"

#define POLICY_ASK (-2)
#define UNDO_MAX   20

/* ---------------------------------------------------------------- undo */

typedef enum { UK_MOVE_BACK, UK_TRASH, UK_RESTORE } UndoKind;

typedef struct {
    UndoKind kind;
    GFile   *a;   /* MOVE_BACK: where it is now.  TRASH: item to trash.  RESTORE: original path */
    GFile   *b;   /* MOVE_BACK: where it was */
} UndoItem;

typedef struct {
    char  *label;
    GList *items;
} UndoEntry;

static GQueue undo_stack = G_QUEUE_INIT;

static UndoItem *undo_item(UndoKind kind, GFile *a, GFile *b)
{
    UndoItem *u = g_new0(UndoItem, 1);
    u->kind = kind;
    u->a = g_object_ref(a);
    u->b = b ? g_object_ref(b) : NULL;
    return u;
}

static void undo_item_free(UndoItem *u)
{
    g_object_unref(u->a);
    g_clear_object(&u->b);
    g_free(u);
}

static void undo_entry_free(UndoEntry *e)
{
    g_free(e->label);
    g_list_free_full(e->items, (GDestroyNotify)undo_item_free);
    g_free(e);
}

/* takes ownership of items */
static void undo_push(const char *label, GList *items)
{
    if (!items)
        return;
    UndoEntry *e = g_new0(UndoEntry, 1);
    e->label = g_strdup(label);
    e->items = items;
    g_queue_push_head(&undo_stack, e);
    while (g_queue_get_length(&undo_stack) > UNDO_MAX)
        undo_entry_free(g_queue_pop_tail(&undo_stack));
}

const char *nf_undo_label(void)
{
    UndoEntry *e = g_queue_peek_head(&undo_stack);
    return e ? e->label : NULL;
}

void nf_undo_push_rename(GFile *renamed, GFile *original)
{
    undo_push(_("Rename"), g_list_prepend(NULL, undo_item(UK_MOVE_BACK, renamed, original)));
}

void nf_undo_push_created(GFile *created)
{
    undo_push(_("Create"), g_list_prepend(NULL, undo_item(UK_TRASH, created, NULL)));
}

/* ------------------------------------------------------------ operation */

typedef struct {
    NfOpKind      kind;
    GList        *files;      /* GFile*, the items to work on */
    GList        *undo_run;   /* NF_UNDO: UndoItem*, what to undo */
    GList        *undo;       /* UndoItem*, recorded while running */
    GFile        *dest;
    GCancellable *cancel;
    GtkWindow    *parent;
    GtkWidget    *dialog, *label, *bar;
    guint         timer;
    GMutex        lock;
    char         *current;
    guint         done, total;
    gboolean      asking;     /* a question is on screen: keep the progress window away */
    int           policy;     /* POLICY_ASK or an NfConflict chosen with "apply to all" */
} Op;

int (*nf_conflict_hook)(GFile *src, GFile *dst, gboolean *apply_all) = NULL;

static void set_current(Op *op, GFile *f)
{
    g_mutex_lock(&op->lock);
    g_free(op->current);
    op->current = g_file_get_basename(f);
    g_mutex_unlock(&op->lock);
}

static void rec(Op *op, UndoKind kind, GFile *a, GFile *b)
{
    op->undo = g_list_prepend(op->undo, undo_item(kind, a, b));
}

static gpointer ref_file(gconstpointer f, gpointer data)
{
    (void)data;
    return g_object_ref((gpointer)f);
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
        char *name = i == 1 ? g_strdup_printf(_("%s (copy)%s"), stem, dot ? dot : "")
                            : g_strdup_printf(_("%s (copy %d)%s"), stem, i, dot ? dot : "");
        g_object_unref(t);
        t = g_file_get_child(dir, name);
        g_free(name);
    }
    g_free(stem);
    g_free(base);
    return t;
}

/* --------------------------------------------------- conflict question */

typedef struct {
    Op      *op;
    GFile   *src, *dst;
    gboolean src_dir, dst_dir, apply_all;
    int      result;
    GMutex   m;
    GCond    c;
    gboolean done;
} Ask;

static char *describe(GFile *f)
{
    GFileInfo *i = g_file_query_info(f, "standard::type,standard::size,time::modified",
                                     G_FILE_QUERY_INFO_NOFOLLOW_SYMLINKS, NULL, NULL);
    if (!i)
        return g_strdup("?");
    char *what = g_file_info_get_file_type(i) == G_FILE_TYPE_DIRECTORY
        ? g_strdup(_("Folder"))
        : g_format_size(g_file_info_get_size(i));
    GDateTime *dt = g_date_time_new_from_unix_local(g_file_info_get_attribute_uint64(i, G_FILE_ATTRIBUTE_TIME_MODIFIED));
    char *when = dt ? g_date_time_format(dt, "%Y-%m-%d %H:%M") : g_strdup("?");
    char *text = g_strdup_printf(_("%s, modified %s"), what, when);
    if (dt)
        g_date_time_unref(dt);
    g_free(what);
    g_free(when);
    g_object_unref(i);
    return text;
}

/* runs in the main thread */
static gboolean ask_idle(gpointer data)
{
    Ask *a = data;
    int r;
    gboolean all = FALSE;

    if (nf_conflict_hook) {
        r = nf_conflict_hook(a->src, a->dst, &all);
    } else {
        a->op->asking = TRUE;
        gtk_widget_hide(a->op->dialog);
        char *name = g_file_get_basename(a->dst);
        char *shown = g_filename_display_name(name);
        char *mine = describe(a->dst), *theirs = describe(a->src);
        GtkWidget *d = gtk_message_dialog_new(a->op->parent, GTK_DIALOG_MODAL, GTK_MESSAGE_QUESTION, GTK_BUTTONS_NONE,
                           a->dst_dir ? _("A folder named “%s” already exists here")
                                      : _("A file named “%s” already exists here"), shown);
        gtk_message_dialog_format_secondary_text(GTK_MESSAGE_DIALOG(d), _("Existing: %s\nNew: %s"), mine, theirs);
        gtk_dialog_add_button(GTK_DIALOG(d), _("_Cancel"), NF_C_CANCEL);
        gtk_dialog_add_button(GTK_DIALOG(d), _("_Skip"), NF_C_SKIP);
        gtk_dialog_add_button(GTK_DIALOG(d), _("Keep _both"), NF_C_BOTH);
        GtkWidget *replace = gtk_dialog_add_button(GTK_DIALOG(d),
                                 a->dst_dir && a->src_dir ? _("_Merge") : _("_Replace"), NF_C_REPLACE);
        gtk_widget_set_sensitive(replace, a->src_dir == a->dst_dir); /* a folder and a file cannot replace each other */
        gtk_dialog_set_default_response(GTK_DIALOG(d), NF_C_BOTH);
        GtkWidget *check = gtk_check_button_new_with_label(_("Apply to all remaining conflicts"));
        gtk_box_pack_start(GTK_BOX(gtk_message_dialog_get_message_area(GTK_MESSAGE_DIALOG(d))), check, FALSE, FALSE, 4);
        gtk_widget_show_all(d);
        r = gtk_dialog_run(GTK_DIALOG(d));
        all = gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(check));
        gtk_widget_destroy(d);
        a->op->asking = FALSE;
        if (r != NF_C_SKIP && r != NF_C_BOTH && r != NF_C_REPLACE)
            r = NF_C_CANCEL;
        g_free(name);
        g_free(shown);
        g_free(mine);
        g_free(theirs);
    }

    g_mutex_lock(&a->m);
    a->result = r;
    a->apply_all = all;
    a->done = TRUE;
    g_cond_signal(&a->c);
    g_mutex_unlock(&a->m);
    return G_SOURCE_REMOVE;
}

/* called from the worker thread: blocks until the person answers */
static int ask_conflict(Op *op, GFile *src, GFile *dst, gboolean src_dir, gboolean dst_dir)
{
    if (op->policy != POLICY_ASK)
        return op->policy;
    Ask a = { .op = op, .src = src, .dst = dst, .src_dir = src_dir, .dst_dir = dst_dir };
    g_mutex_init(&a.m);
    g_cond_init(&a.c);
    g_idle_add(ask_idle, &a);
    g_mutex_lock(&a.m);
    while (!a.done)
        g_cond_wait(&a.c, &a.m);
    g_mutex_unlock(&a.m);
    g_mutex_clear(&a.m);
    g_cond_clear(&a.c);
    if (a.result == NF_C_CANCEL)
        g_cancellable_cancel(op->cancel);
    else if (a.apply_all)
        op->policy = a.result;
    return a.result;
}

/* ------------------------------------------------------ copy and move */

/* Copies or moves src to dst (dst is the final name, not a folder).
 * inside_new: dst lies in a folder this operation created, so undoing the folder is enough. */
static gboolean transfer_item(Op *op, GFile *src, GFile *dst, gboolean move, gboolean inside_new, GError **error)
{
    if (g_cancellable_set_error_if_cancelled(op->cancel, error))
        return FALSE;
    set_current(op, src);

    GFileType st = g_file_query_file_type(src, G_FILE_QUERY_INFO_NOFOLLOW_SYMLINKS, op->cancel);
    if (st == G_FILE_TYPE_SPECIAL) {
        g_set_error(error, G_IO_ERROR, G_IO_ERROR_NOT_SUPPORTED, _("Special files cannot be copied"));
        return FALSE;
    }
    if (st == G_FILE_TYPE_UNKNOWN) {
        g_set_error(error, G_IO_ERROR, G_IO_ERROR_NOT_FOUND, _("The item no longer exists"));
        return FALSE;
    }
    GFileType dt = g_file_query_file_type(dst, G_FILE_QUERY_INFO_NOFOLLOW_SYMLINKS, op->cancel);
    gboolean merge = FALSE, overwrite = FALSE;

    if (dt != G_FILE_TYPE_UNKNOWN) {
        gboolean sd = st == G_FILE_TYPE_DIRECTORY, dd = dt == G_FILE_TYPE_DIRECTORY;
        int r = ask_conflict(op, src, dst, sd, dd);
        if (r == NF_C_CANCEL) {
            g_cancellable_set_error_if_cancelled(op->cancel, error);
            return FALSE;
        }
        if (r == NF_C_SKIP)
            return TRUE;
        if (r == NF_C_BOTH) {
            GFile *dir = g_file_get_parent(dst);
            GFile *other = free_name(dir, src, sd);
            g_object_unref(dir);
            gboolean ok = transfer_item(op, src, other, move, inside_new, error);
            g_object_unref(other);
            return ok;
        }
        if (sd != dd) {
            g_set_error(error, G_IO_ERROR, G_IO_ERROR_EXISTS, _("A folder and a file cannot replace each other"));
            return FALSE;
        }
        if (sd)
            merge = TRUE;
        else
            overwrite = TRUE;
    }

    if (st != G_FILE_TYPE_DIRECTORY) {
        GFileCopyFlags fl = G_FILE_COPY_NOFOLLOW_SYMLINKS | G_FILE_COPY_ALL_METADATA
                          | (overwrite ? G_FILE_COPY_OVERWRITE : 0);
        gboolean ok = move ? g_file_move(src, dst, fl, op->cancel, NULL, NULL, error)
                           : g_file_copy(src, dst, fl, op->cancel, NULL, NULL, error);
        if (ok && !overwrite) {
            if (move)
                rec(op, UK_MOVE_BACK, dst, src);
            else if (!inside_new)
                rec(op, UK_TRASH, dst, NULL);
        }
        return ok;
    }

    if (!merge) {
        if (move) {
            /* a plain rename when both are on the same filesystem */
            if (g_file_move(src, dst, G_FILE_COPY_NOFOLLOW_SYMLINKS | G_FILE_COPY_NO_FALLBACK_FOR_MOVE
                                      | G_FILE_COPY_ALL_METADATA, op->cancel, NULL, NULL, error)) {
                rec(op, UK_MOVE_BACK, dst, src);
                return TRUE;
            }
            if (!g_error_matches(*error, G_IO_ERROR, G_IO_ERROR_NOT_SUPPORTED) &&
                !g_error_matches(*error, G_IO_ERROR, G_IO_ERROR_WOULD_RECURSE))
                return FALSE;
            g_clear_error(error);
        }
        if (!g_file_make_directory(dst, op->cancel, error))
            return FALSE;
        if (!move && !inside_new)
            rec(op, UK_TRASH, dst, NULL);
    }

    /* the names first: moving children while reading the folder is unreliable */
    GFileEnumerator *en = g_file_enumerate_children(src, G_FILE_ATTRIBUTE_STANDARD_NAME,
                              G_FILE_QUERY_INFO_NOFOLLOW_SYMLINKS, op->cancel, error);
    if (!en)
        return FALSE;
    GList *names = NULL;
    gboolean ok = TRUE;
    for (;;) {
        GFileInfo *info = NULL;
        if (!g_file_enumerator_iterate(en, &info, NULL, op->cancel, error)) {
            ok = FALSE;
            break;
        }
        if (!info)
            break;
        names = g_list_prepend(names, g_strdup(g_file_info_get_name(info)));
    }
    g_object_unref(en);
    names = g_list_reverse(names);

    for (GList *l = names; ok && l; l = l->next) {
        GFile *from = g_file_get_child(src, l->data);
        GFile *to = g_file_get_child(dst, l->data);
        ok = transfer_item(op, from, to, move, inside_new || !merge, error);
        g_object_unref(from);
        g_object_unref(to);
    }
    g_list_free_full(names, g_free);
    if (!ok)
        return FALSE;

    if (!merge) /* permissions last, so a read-only folder can still be filled */
        g_file_copy_attributes(src, dst, G_FILE_COPY_ALL_METADATA, op->cancel, NULL);
    if (move) {
        GError *e = NULL;
        if (!g_file_delete(src, op->cancel, &e)) {
            if (g_error_matches(e, G_IO_ERROR, G_IO_ERROR_NOT_EMPTY)) { /* something was skipped: it stays */
                g_clear_error(&e);
            } else {
                g_propagate_error(error, e);
                return FALSE;
            }
        }
    }
    return TRUE;
}

static gboolean transfer(Op *op, GFile *src, GError **error)
{
    if (g_file_equal(src, op->dest) || g_file_has_prefix(op->dest, src)) {
        g_set_error(error, G_IO_ERROR, G_IO_ERROR_WOULD_RECURSE, _("A folder cannot be put inside itself"));
        return FALSE;
    }
    GFile *parent = g_file_get_parent(src);
    gboolean same_dir = parent && g_file_equal(parent, op->dest);
    g_clear_object(&parent);
    if (op->kind == NF_MOVE && same_dir)
        return TRUE;

    char *base = g_file_get_basename(src);
    GFile *dst = g_file_get_child(op->dest, base);
    g_free(base);
    if (same_dir) { /* copying into its own folder makes "name (copy)" */
        gboolean is_dir = g_file_query_file_type(src, G_FILE_QUERY_INFO_NOFOLLOW_SYMLINKS, NULL) == G_FILE_TYPE_DIRECTORY;
        GFile *other = free_name(op->dest, src, is_dir);
        g_object_unref(dst);
        dst = other;
    }
    gboolean ok = transfer_item(op, src, dst, op->kind == NF_MOVE, FALSE, error);
    g_object_unref(dst);
    return ok;
}

/* ------------------------------------------------------- trash, restore */

static gboolean restore(Op *op, GFile *f, GFile **restored, GError **error)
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
        if (ok && restored)
            *restored = g_object_ref(target);
        g_object_unref(target);
    } else {
        g_set_error(error, G_IO_ERROR, G_IO_ERROR_FAILED, _("The original location is unknown"));
    }
    g_object_unref(info);
    return ok;
}

/* the newest item in the trash that came from this path */
static gboolean restore_by_origin(Op *op, GFile *orig, GError **error)
{
    char *path = g_file_get_path(orig);
    if (!path) {
        g_set_error(error, G_IO_ERROR, G_IO_ERROR_FAILED, _("The original location is unknown"));
        return FALSE;
    }
    GFile *trash = g_file_new_for_uri("trash:///");
    GFileEnumerator *en = g_file_enumerate_children(trash,
        "standard::name,trash::orig-path,trash::deletion-date", G_FILE_QUERY_INFO_NOFOLLOW_SYMLINKS, op->cancel, error);
    g_object_unref(trash);
    if (!en) {
        g_free(path);
        return FALSE;
    }
    GFile *best = NULL;
    char *best_date = NULL;
    for (;;) {
        GFileInfo *info = NULL;
        GFile *child = NULL;
        if (!g_file_enumerator_iterate(en, &info, &child, op->cancel, NULL) || !info)
            break;
        const char *from = g_file_info_get_attribute_byte_string(info, G_FILE_ATTRIBUTE_TRASH_ORIG_PATH);
        const char *date = g_file_info_get_attribute_string(info, "trash::deletion-date");
        if (from && !strcmp(from, path) && (!best || g_strcmp0(date, best_date) > 0)) {
            g_clear_object(&best);
            g_free(best_date);
            best = g_object_ref(child);
            best_date = g_strdup(date);
        }
    }
    g_object_unref(en);
    g_free(path);
    g_free(best_date);
    if (!best) {
        g_set_error(error, G_IO_ERROR, G_IO_ERROR_NOT_FOUND, _("The item is no longer in the trash"));
        return FALSE;
    }
    gboolean ok = restore(op, best, NULL, error);
    g_object_unref(best);
    return ok;
}

static gboolean undo_one(Op *op, UndoItem *u, GError **error)
{
    switch (u->kind) {
    case UK_MOVE_BACK: {
        GFile *parent = g_file_get_parent(u->b);
        if (parent) { /* the folder may be gone after a move across disks */
            GError *e = NULL;
            if (!g_file_make_directory_with_parents(parent, op->cancel, &e) &&
                !g_error_matches(e, G_IO_ERROR, G_IO_ERROR_EXISTS)) {
                g_propagate_error(error, e);
                g_object_unref(parent);
                return FALSE;
            }
            g_clear_error(&e);
            g_object_unref(parent);
        }
        return g_file_move(u->a, u->b, G_FILE_COPY_NOFOLLOW_SYMLINKS | G_FILE_COPY_ALL_METADATA,
                           op->cancel, NULL, NULL, error);
    }
    case UK_TRASH:
        return g_file_trash(u->a, op->cancel, error);
    case UK_RESTORE:
        return restore_by_origin(op, u->a, error);
    }
    return FALSE;
}

/* -------------------------------------------------------------- worker */

static void worker(GTask *task, gpointer source, gpointer data, GCancellable *cancel)
{
    (void)source; (void)cancel;
    Op *op = data;
    GString *errors = g_string_new(NULL);
    guint failed = 0;

    GList *items = op->kind == NF_UNDO ? op->undo_run : op->files;
    for (GList *l = items; l && !g_cancellable_is_cancelled(op->cancel); l = l->next) {
        GFile *f = op->kind == NF_UNDO ? ((UndoItem *)l->data)->a : l->data;
        GError *error = NULL;
        gboolean ok = FALSE;
        set_current(op, f);
        switch (op->kind) {
        case NF_COPY:
        case NF_MOVE:    ok = transfer(op, f, &error); break;
        case NF_TRASH:
            ok = g_file_trash(f, op->cancel, &error);
            if (ok)
                rec(op, UK_RESTORE, f, NULL);
            break;
        case NF_DELETE:  ok = delete_tree(op, f, &error); break;
        case NF_RESTORE: {
            GFile *back = NULL;
            ok = restore(op, f, &back, &error);
            if (ok) {
                rec(op, UK_TRASH, back, NULL);
                g_object_unref(back);
            }
            break;
        }
        case NF_UNDO:    ok = undo_one(op, l->data, &error); break;
        }
        if (!ok && !g_error_matches(error, G_IO_ERROR, G_IO_ERROR_CANCELLED) && failed++ < 8) {
            char *name = g_file_get_basename(f);
            g_string_append_printf(errors, "%s: %s\n", name, error ? error->message : _("failed"));
            g_free(name);
        }
        g_clear_error(&error);
        g_mutex_lock(&op->lock);
        op->done++;
        g_mutex_unlock(&op->lock);
    }
    if (failed > 8)
        g_string_append_printf(errors, _("… and %u more\n"), failed - 8);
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
    if (!op->asking)
        gtk_widget_show_all(op->dialog); /* only appears for slow operations */
    return G_SOURCE_CONTINUE;
}

static void finished(GObject *source, GAsyncResult *res, gpointer data)
{
    static const char *names[] = { N_("Copy"), N_("Move"), N_("Move to trash"), NULL, N_("Restore"), NULL };
    (void)source;
    Op *op = data;
    char *errors = g_task_propagate_pointer(G_TASK(res), NULL);
    g_source_remove(op->timer);
    gtk_widget_destroy(op->dialog);
    g_object_unref(op->dialog);
    if (errors && *errors)
        nf_error(op->parent, _("Some items could not be processed"), errors);
    g_free(errors);

    if (op->undo && names[op->kind]) {
        undo_push(_(names[op->kind]), op->undo);
    } else {
        g_list_free_full(op->undo, (GDestroyNotify)undo_item_free);
    }
    g_list_free_full(op->files, g_object_unref);
    g_list_free_full(op->undo_run, (GDestroyNotify)undo_item_free);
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

static void op_launch(Op *op)
{
    static const char *titles[] = { N_("Copying"), N_("Moving"), N_("Moving to trash"), N_("Deleting"),
                                    N_("Restoring"), N_("Undoing") };
    op->cancel = g_cancellable_new();
    op->policy = POLICY_ASK;
    g_mutex_init(&op->lock);

    op->dialog = gtk_dialog_new_with_buttons(_(titles[op->kind]), op->parent, GTK_DIALOG_DESTROY_WITH_PARENT,
                                             _("_Cancel"), GTK_RESPONSE_CANCEL, NULL);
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

void nf_ops_start(GtkWindow *parent, NfOpKind kind, GList *files, GFile *dest)
{
    if (!files || kind == NF_UNDO)
        return;
    Op *op = g_new0(Op, 1);
    op->kind = kind;
    op->files = g_list_copy_deep(files, ref_file, NULL);
    op->total = g_list_length(files);
    op->dest = dest ? g_object_ref(dest) : NULL;
    op->parent = parent ? g_object_ref(parent) : NULL;
    op_launch(op);
}

void nf_ops_undo(GtkWindow *parent)
{
    UndoEntry *e = g_queue_pop_head(&undo_stack);
    if (!e)
        return;
    Op *op = g_new0(Op, 1);
    op->kind = NF_UNDO;
    op->undo_run = e->items;
    e->items = NULL;
    op->total = g_list_length(op->undo_run);
    op->parent = parent ? g_object_ref(parent) : NULL;
    undo_entry_free(e);
    op_launch(op);
}
