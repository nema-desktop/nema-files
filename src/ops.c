/* File operations run in a worker thread; the UI only shows progress.
 * Rules: never overwrite without asking, never follow symlinks, never delete a
 * source unless it was fully copied or moved.
 *
 * Undo / redo: every operation records what it did while it runs. A copy is undone by
 * moving the new items to the trash (nothing is deleted for good), a move by moving the
 * items back, trashing by restoring from the trash. A file that is replaced after a
 * conflict is first moved to the trash, so undoing the replace brings it back. Running an
 * undo records the opposite steps, which is what redo runs. Steps that fail or are
 * cancelled stay on the stack they came from. */
#include "nema-files.h"

#define POLICY_ASK (-2)
#define UNDO_MAX   20

/* ---------------------------------------------------------------- undo */

typedef enum {
    UK_MOVE_BACK,     /* a: where it is now, b: where it was */
    UK_TRASH,         /* a: item to trash */
    UK_RESTORE,       /* a: original path; the newest matching trash item is restored */
    UK_RESTORE_ITEM   /* a: an item in the trash */
} UndoKind;

typedef struct {
    UndoKind kind;
    GFile   *a, *b;
} UndoItem;

typedef struct {
    char  *label;
    GList *items;
} UndoEntry;

static GQueue undo_stack = G_QUEUE_INIT;
static GQueue redo_stack = G_QUEUE_INIT;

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
static void stack_push(GQueue *q, const char *label, GList *items)
{
    if (!items)
        return;
    UndoEntry *e = g_new0(UndoEntry, 1);
    e->label = g_strdup(label);
    e->items = items;
    g_queue_push_head(q, e);
    while (g_queue_get_length(q) > UNDO_MAX)
        undo_entry_free(g_queue_pop_tail(q));
}

/* a new operation makes the redo history meaningless */
static void redo_clear(void)
{
    UndoEntry *e;
    while ((e = g_queue_pop_head(&redo_stack)))
        undo_entry_free(e);
}

static void undo_push(const char *label, GList *items)
{
    if (!items)
        return;
    redo_clear();
    stack_push(&undo_stack, label, items);
}

const char *nf_undo_label(void)
{
    UndoEntry *e = g_queue_peek_head(&undo_stack);
    return e ? e->label : NULL;
}

const char *nf_redo_label(void)
{
    UndoEntry *e = g_queue_peek_head(&redo_stack);
    return e ? e->label : NULL;
}

void nf_undo_push_rename(GFile *renamed, GFile *original)
{
    undo_push(_("Rename"), g_list_prepend(NULL, undo_item(UK_MOVE_BACK, renamed, original)));
}

void nf_undo_push_renames(GList *renamed, GList *originals)
{
    GList *items = NULL;
    for (; renamed && originals; renamed = renamed->next, originals = originals->next)
        items = g_list_prepend(items, undo_item(UK_MOVE_BACK, renamed->data, originals->data));
    undo_push(_("Rename"), items);
}

void nf_undo_push_created(GFile *created)
{
    undo_push(_("Create"), g_list_prepend(NULL, undo_item(UK_TRASH, created, NULL)));
}

/* ------------------------------------------------------------ operation */

typedef struct {
    NfOpKind      kind;
    GList        *files;      /* GFile*, the items to work on */
    GList        *undo_run;   /* NF_UNDO, NF_REDO: UndoItem*, what to run */
    char         *entry_label;
    GList        *undo;       /* UndoItem*, recorded while running */
    GList        *left;       /* NF_UNDO, NF_REDO: steps that did not happen */
    GFile        *dest;
    GCancellable *cancel;
    GtkWindow    *parent;
    GtkWidget    *dialog, *label, *bar;
    guint         timer;
    GMutex        lock;
    char         *current;
    guint         done, total;
    guint64       total_bytes, done_bytes, last_bytes;   /* bytes are known for copies */
    double        speed;
    gboolean      asking;     /* a question is on screen: keep the progress window away */
    int           policy;     /* POLICY_ASK or an NfConflict chosen with "apply to all" */
    guint         skipped;    /* items left alone because of the answer to a conflict */
} Op;

int (*nf_conflict_hook)(GFile *src, GFile *dst, gboolean *apply_all) = NULL;

static gboolean is_entry_run(Op *op) { return op->kind == NF_UNDO || op->kind == NF_REDO; }

static void set_current(Op *op, GFile *f)
{
    g_mutex_lock(&op->lock);
    g_free(op->current);
    op->current = g_file_get_basename(f);
    g_mutex_unlock(&op->lock);
}

static void rec(GList **list, UndoKind kind, GFile *a, GFile *b)
{
    *list = g_list_prepend(*list, undo_item(kind, a, b));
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

/* ----------------------------------------------------------- the trash */

typedef struct { char *date; GFile *file; } TrashCand;

static void cand_free(gpointer p)
{
    TrashCand *c = p;
    g_free(c->date);
    g_object_unref(c->file);
    g_free(c);
}

/* original path -> newest item in the trash that came from it. A missing deletion date counts as oldest. */
static GHashTable *trash_index(GCancellable *cancel, GError **error)
{
    GFile *trash = g_file_new_for_uri("trash:///");
    GFileEnumerator *en = g_file_enumerate_children(trash,
        "standard::name,trash::orig-path,trash::deletion-date", G_FILE_QUERY_INFO_NOFOLLOW_SYMLINKS, cancel, error);
    g_object_unref(trash);
    if (!en)
        return NULL;
    GHashTable *idx = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, cand_free);
    for (;;) {
        GFileInfo *info = NULL;
        GFile *child = NULL;
        if (!g_file_enumerator_iterate(en, &info, &child, cancel, NULL) || !info)
            break;
        const char *from = g_file_info_get_attribute_byte_string(info, G_FILE_ATTRIBUTE_TRASH_ORIG_PATH);
        if (!from)
            continue;
        const char *date = g_file_info_get_attribute_string(info, "trash::deletion-date");
        TrashCand *cur = g_hash_table_lookup(idx, from);
        if (cur && g_strcmp0(date, cur->date) <= 0)
            continue;
        TrashCand *c = g_new0(TrashCand, 1);
        c->date = g_strdup(date);
        c->file = g_object_ref(child);
        g_hash_table_insert(idx, g_strdup(from), c);
    }
    g_object_unref(en);
    return idx;
}

/* Right after the work, replace "restore by original path" steps with the exact trash item,
 * so that later trashing of the same name cannot confuse undo. One pass over the trash. */
static void resolve_restores(GList *items, GCancellable *cancel)
{
    gboolean need = FALSE;
    for (GList *l = items; l; l = l->next)
        need |= ((UndoItem *)l->data)->kind == UK_RESTORE;
    if (!need)
        return;
    GHashTable *idx = trash_index(cancel, NULL);
    if (!idx)
        return;
    for (GList *l = items; l; l = l->next) {
        UndoItem *u = l->data;
        if (u->kind != UK_RESTORE)
            continue;
        char *path = g_file_get_path(u->a);
        TrashCand *c = path ? g_hash_table_lookup(idx, path) : NULL;
        if (c) {
            g_object_unref(u->a);
            u->a = g_object_ref(c->file);
            u->kind = UK_RESTORE_ITEM;
        }
        g_free(path);
    }
    g_hash_table_destroy(idx);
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

typedef struct { Op *op; goffset last; } Prog;

static void on_progress(goffset cur, goffset total, gpointer data)
{
    (void)total;
    Prog *p = data;
    g_mutex_lock(&p->op->lock);
    p->op->done_bytes += cur - p->last;
    g_mutex_unlock(&p->op->lock);
    p->last = cur;
}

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
        if (r == NF_C_SKIP) {
            op->skipped++;
            return TRUE;
        }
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
        if (sd) {
            merge = TRUE;
        } else {
            /* the old file goes to the trash first, so that undo can bring it back */
            if (g_file_trash(dst, op->cancel, NULL))
                rec(&op->undo, UK_RESTORE, dst, NULL);
            else
                overwrite = TRUE;
        }
    }

    if (st != G_FILE_TYPE_DIRECTORY) {
        GFileCopyFlags fl = G_FILE_COPY_NOFOLLOW_SYMLINKS | G_FILE_COPY_ALL_METADATA
                          | (overwrite ? G_FILE_COPY_OVERWRITE : 0);
        Prog prog = { op, 0 };
        gboolean ok = move ? g_file_move(src, dst, fl, op->cancel, on_progress, &prog, error)
                           : g_file_copy(src, dst, fl, op->cancel, on_progress, &prog, error);
        if (ok && !overwrite) {
            if (move)
                rec(&op->undo, UK_MOVE_BACK, dst, src);
            else if (!inside_new)
                rec(&op->undo, UK_TRASH, dst, NULL);
        }
        return ok;
    }

    if (!merge) {
        if (move) {
            /* a plain rename when both are on the same filesystem */
            if (g_file_move(src, dst, G_FILE_COPY_NOFOLLOW_SYMLINKS | G_FILE_COPY_NO_FALLBACK_FOR_MOVE
                                      | G_FILE_COPY_ALL_METADATA, op->cancel, NULL, NULL, error)) {
                rec(&op->undo, UK_MOVE_BACK, dst, src);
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
            rec(&op->undo, UK_TRASH, dst, NULL);
    }
    GList *mark = op->undo;                 /* what the children record goes in front of this */
    guint skipped_before = op->skipped;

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

    /* one child failing does not stop the others; the source folder is only removed when
     * every child made it, so nothing is lost */
    GError *first = NULL;
    for (GList *l = names; ok && l; l = l->next) {
        GFile *from = g_file_get_child(src, l->data);
        GFile *to = g_file_get_child(dst, l->data);
        GError *e = NULL;
        if (!transfer_item(op, from, to, move, inside_new || !merge, &e)) {
            if (g_error_matches(e, G_IO_ERROR, G_IO_ERROR_CANCELLED)) {
                ok = FALSE;
                if (!first)
                    first = e;
                else
                    g_error_free(e);
            } else if (!first) {
                first = e;
            } else {
                g_error_free(e);
            }
        }
        g_object_unref(from);
        g_object_unref(to);
    }
    g_list_free_full(names, g_free);
    if (first) {
        g_propagate_error(error, first);
        return FALSE;
    }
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
        } else if (!merge && op->skipped == skipped_before && !inside_new) {
            /* The whole folder crossed over (another disk): one step puts the whole folder back, with
             * its empty subfolders and their permissions, instead of one step per file. */
            gboolean replaced_any = FALSE;     /* a replaced file must stay restorable: keep the detail */
            for (GList *l = op->undo; l != mark; l = l->next)
                replaced_any |= ((UndoItem *)l->data)->kind != UK_MOVE_BACK;
            if (!replaced_any) {
                while (op->undo != mark) {
                    UndoItem *u = op->undo->data;
                    op->undo = g_list_delete_link(op->undo, op->undo);
                    undo_item_free(u);
                }
                rec(&op->undo, UK_MOVE_BACK, dst, src);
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

/* how many bytes will be copied, so that progress, speed and time left can be shown */
static void prescan(Op *op)
{
    gboolean copying = op->kind == NF_COPY;
    if (op->kind == NF_MOVE && op->files) {   /* a move on one disk is a rename: no bytes move */
        GFileInfo *a = g_file_query_info(op->files->data, "id::filesystem", G_FILE_QUERY_INFO_NONE, NULL, NULL);
        GFileInfo *b = g_file_query_info(op->dest, "id::filesystem", G_FILE_QUERY_INFO_NONE, NULL, NULL);
        const char *ia = a ? g_file_info_get_attribute_string(a, "id::filesystem") : NULL;
        const char *ib = b ? g_file_info_get_attribute_string(b, "id::filesystem") : NULL;
        copying = !ia || !ib || strcmp(ia, ib);
        g_clear_object(&a);
        g_clear_object(&b);
    }
    if (!copying)
        return;
    guint64 sum = 0;
    for (GList *l = op->files; l && !g_cancellable_is_cancelled(op->cancel); l = l->next) {
        guint64 bytes = 0;
        if (g_file_measure_disk_usage(l->data, G_FILE_MEASURE_APPARENT_SIZE | G_FILE_MEASURE_NO_XDEV,
                                      op->cancel, NULL, NULL, &bytes, NULL, NULL, NULL))
            sum += bytes;
    }
    g_mutex_lock(&op->lock);
    op->total_bytes = sum;
    g_mutex_unlock(&op->lock);
}

/* ------------------------------------------------------- restore, undo */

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

/* runs one step of an undo or redo; the opposite step is recorded in the op */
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
        /* the same code as a normal move: folders that must be copied across disks keep their
         * permissions, empty ones included, and a name that is taken is asked about, not overwritten */
        return transfer_item(op, u->a, u->b, TRUE, FALSE, error);
    }
    case UK_TRASH:
        if (!g_file_trash(u->a, op->cancel, error))
            return FALSE;
        rec(&op->undo, UK_RESTORE, u->a, NULL);
        return TRUE;
    case UK_RESTORE: {
        GHashTable *idx = trash_index(op->cancel, error);
        if (!idx)
            return FALSE;
        char *path = g_file_get_path(u->a);
        TrashCand *c = path ? g_hash_table_lookup(idx, path) : NULL;
        gboolean ok = FALSE;
        if (c) {
            GFile *back = NULL;
            ok = restore(op, c->file, &back, error);
            if (ok) {
                rec(&op->undo, UK_TRASH, back, NULL);
                g_object_unref(back);
            }
        } else {
            g_set_error(error, G_IO_ERROR, G_IO_ERROR_NOT_FOUND, _("The item is no longer in the trash"));
        }
        g_free(path);
        g_hash_table_destroy(idx);
        return ok;
    }
    case UK_RESTORE_ITEM: {
        GFile *back = NULL;
        if (!restore(op, u->a, &back, error))
            return FALSE;
        rec(&op->undo, UK_TRASH, back, NULL);
        g_object_unref(back);
        return TRUE;
    }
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

    if (op->kind == NF_COPY || op->kind == NF_MOVE)
        prescan(op);

    gboolean entry = is_entry_run(op);
    GList *items = entry ? op->undo_run : op->files;
    GList *l;
    for (l = items; l && !g_cancellable_is_cancelled(op->cancel); l = l->next) {
        GFile *f = entry ? ((UndoItem *)l->data)->a : l->data;
        GError *error = NULL;
        gboolean ok = FALSE;
        set_current(op, f);
        switch (op->kind) {
        case NF_COPY:
        case NF_MOVE:    ok = transfer(op, f, &error); break;
        case NF_TRASH:
            ok = g_file_trash(f, op->cancel, &error);
            if (ok)
                rec(&op->undo, UK_RESTORE, f, NULL);
            break;
        case NF_DELETE:  ok = delete_tree(op, f, &error); break;
        case NF_RESTORE: {
            GFile *back = NULL;
            ok = restore(op, f, &back, &error);
            if (ok) {
                rec(&op->undo, UK_TRASH, back, NULL);
                g_object_unref(back);
            }
            break;
        }
        case NF_UNDO:
        case NF_REDO:    ok = undo_one(op, l->data, &error); break;
        }
        if (!ok && entry) /* the step stays available */
            op->left = g_list_append(op->left, l->data);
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
    if (entry) {               /* cancelled: whatever was not reached is still to do */
        for (; l; l = l->next)
            op->left = g_list_append(op->left, l->data);
        /* the steps that are kept are no longer owned by undo_run */
        for (GList *k = op->left; k; k = k->next)
            op->undo_run = g_list_remove(op->undo_run, k->data);
    }
    resolve_restores(op->undo, op->cancel);
    if (failed > 8)
        g_string_append_printf(errors, _("… and %u more\n"), failed - 8);
    g_task_return_pointer(task, g_string_free(errors, FALSE), g_free);
}

static char *format_time(double seconds)
{
    int s = (int)(seconds + 0.5);
    if (s < 60)
        return g_strdup_printf(_("%d s"), s);
    if (s < 3600)
        return g_strdup_printf(_("%d min %d s"), s / 60, s % 60);
    return g_strdup_printf(_("%d h %d min"), s / 3600, (s % 3600) / 60);
}

static gboolean tick(gpointer data)
{
    Op *op = data;
    g_mutex_lock(&op->lock);
    gtk_label_set_text(GTK_LABEL(op->label), op->current ? op->current : "");
    guint64 total = op->total_bytes, done = op->done_bytes;
    char *count = g_strdup_printf("%u / %u", op->done, op->total);
    g_mutex_unlock(&op->lock);

    if (total > 0) {
        double inst = (double)(done - op->last_bytes) / 0.4;   /* bytes per second since the last tick */
        op->last_bytes = done;
        op->speed = op->speed == 0 ? inst : 0.7 * op->speed + 0.3 * inst;
        gtk_progress_bar_set_fraction(GTK_PROGRESS_BAR(op->bar), MIN((double)done / (double)total, 1.0));
        char *a = g_format_size(MIN(done, total)), *b = g_format_size(total), *s = g_format_size((guint64)op->speed);
        char *text;
        if (op->speed > 1024 && done < total) {
            char *left = format_time((double)(total - done) / op->speed);
            text = g_strdup_printf(_("%s of %s · %s/s · %s left"), a, b, s, left);
            g_free(left);
        } else {
            text = g_strdup_printf(_("%s of %s"), a, b);
        }
        gtk_progress_bar_set_text(GTK_PROGRESS_BAR(op->bar), text);
        g_free(text);
        g_free(a);
        g_free(b);
        g_free(s);
    } else {
        gtk_progress_bar_set_text(GTK_PROGRESS_BAR(op->bar), count);
        gtk_progress_bar_pulse(GTK_PROGRESS_BAR(op->bar));
    }
    g_free(count);
    if (!op->asking)
        gtk_widget_show_all(op->dialog); /* only appears for slow operations */
    return G_SOURCE_CONTINUE;
}

static void finished(GObject *source, GAsyncResult *res, gpointer data)
{
    static const char *names[] = { N_("Copy"), N_("Move"), N_("Move to trash"), NULL, N_("Restore"), NULL, NULL };
    (void)source;
    Op *op = data;
    char *errors = g_task_propagate_pointer(G_TASK(res), NULL);
    g_source_remove(op->timer);
    gtk_widget_destroy(op->dialog);
    g_object_unref(op->dialog);
    if (errors && *errors)
        nf_error(op->parent, _("Some items could not be processed"), errors);
    g_free(errors);

    if (is_entry_run(op)) {
        GQueue *from = op->kind == NF_UNDO ? &undo_stack : &redo_stack;
        GQueue *to = op->kind == NF_UNDO ? &redo_stack : &undo_stack;
        stack_push(from, op->entry_label, op->left);      /* steps that did not happen stay where they were */
        op->left = NULL;
        stack_push(to, op->entry_label, op->undo);        /* the opposite of what did happen */
        op->undo = NULL;
    } else if (op->undo && names[op->kind]) {
        undo_push(_(names[op->kind]), op->undo);
        op->undo = NULL;
    }
    g_list_free_full(op->undo, (GDestroyNotify)undo_item_free);
    g_list_free_full(op->files, g_object_unref);
    g_list_free_full(op->undo_run, (GDestroyNotify)undo_item_free);
    g_list_free_full(op->left, (GDestroyNotify)undo_item_free);
    g_free(op->entry_label);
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
                                    N_("Restoring"), N_("Undoing"), N_("Redoing") };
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
    gtk_widget_set_size_request(op->label, 420, -1);
    op->bar = gtk_progress_bar_new();
    gtk_progress_bar_set_show_text(GTK_PROGRESS_BAR(op->bar), TRUE);
    gtk_progress_bar_set_ellipsize(GTK_PROGRESS_BAR(op->bar), PANGO_ELLIPSIZE_END);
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
    if (!files || kind == NF_UNDO || kind == NF_REDO)
        return;
    Op *op = g_new0(Op, 1);
    op->kind = kind;
    op->files = g_list_copy_deep(files, ref_file, NULL);
    op->total = g_list_length(files);
    op->dest = dest ? g_object_ref(dest) : NULL;
    op->parent = parent ? g_object_ref(parent) : NULL;
    op_launch(op);
}

static void run_entry(GtkWindow *parent, NfOpKind kind)
{
    GQueue *q = kind == NF_UNDO ? &undo_stack : &redo_stack;
    UndoEntry *e = g_queue_pop_head(q);
    if (!e)
        return;
    Op *op = g_new0(Op, 1);
    op->kind = kind;
    op->undo_run = e->items;
    op->entry_label = e->label;
    e->items = NULL;
    e->label = NULL;
    g_free(e);
    op->total = g_list_length(op->undo_run);
    op->parent = parent ? g_object_ref(parent) : NULL;
    op_launch(op);
}

void nf_ops_undo(GtkWindow *parent) { run_entry(parent, NF_UNDO); }
void nf_ops_redo(GtkWindow *parent) { run_entry(parent, NF_REDO); }
