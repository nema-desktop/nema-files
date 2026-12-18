/* Properties window: details, folder size (measured in the background), permissions. */
#include "nema-files.h"
#include <unistd.h>
#include <pwd.h>
#include <grp.h>
#include <sys/stat.h>

typedef struct {
    GFile     *file;
    guint32    mode;
    GtkWidget *bits[9];     /* owner, group, others x read, write, execute */
    gboolean   editable;
    gboolean   is_dir;
    guint32    uid, gid;
    GtkWidget *owner_entry, *group_entry, *recurse;
} Props;

/* name or number -> id; FALSE when it names nobody */
static gboolean parse_id(const char *text, gboolean group, guint32 *out)
{
    char *end;
    if (!text || !*text)
        return FALSE;
    unsigned long n = strtoul(text, &end, 10);
    if (!*end) {
        *out = (guint32)n;
        return TRUE;
    }
    if (group) {
        struct group *g = getgrnam(text);
        if (g) { *out = g->gr_gid; return TRUE; }
    } else {
        struct passwd *u = getpwnam(text);
        if (u) { *out = u->pw_uid; return TRUE; }
    }
    return FALSE;
}

/* ---- "apply to enclosed items", in a worker thread ---- */
typedef struct {
    GFile  *root;
    guint32 dir_bits, rw_mask;     /* permission bits chosen in the dialog */
    gboolean set_owner, set_group;
    guint32 uid, gid;
    guint   failed;
    char   *first_error;
} Apply;

static void apply_tree(Apply *a, GFile *dir)
{
    GFileEnumerator *en = g_file_enumerate_children(dir, "standard::name,standard::type,unix::mode",
                              G_FILE_QUERY_INFO_NOFOLLOW_SYMLINKS, NULL, NULL);
    if (!en)
        return;
    for (;;) {
        GFileInfo *info = NULL;
        GFile *child = NULL;
        if (!g_file_enumerator_iterate(en, &info, &child, NULL, NULL) || !info)
            break;
        GFileType t = g_file_info_get_file_type(info);
        if (t == G_FILE_TYPE_SYMBOLIC_LINK)       /* never follow or change links */
            continue;
        GError *e = NULL;
        guint32 old = g_file_info_get_attribute_uint32(info, G_FILE_ATTRIBUTE_UNIX_MODE);
        guint32 mode = t == G_FILE_TYPE_DIRECTORY
            ? (old & ~0777u) | a->dir_bits
            : (old & ~0666u) | (a->dir_bits & 0666u);   /* files: only read/write follow the dialog, execute stays as it was */
        if (mode != old && !g_file_set_attribute_uint32(child, G_FILE_ATTRIBUTE_UNIX_MODE, mode, G_FILE_QUERY_INFO_NOFOLLOW_SYMLINKS, NULL, &e)) {
            a->failed++;
            if (!a->first_error)
                a->first_error = g_strdup(e->message);
            g_clear_error(&e);
        }
        if (a->set_owner && !g_file_set_attribute_uint32(child, G_FILE_ATTRIBUTE_UNIX_UID, a->uid, G_FILE_QUERY_INFO_NOFOLLOW_SYMLINKS, NULL, &e)) {
            a->failed++;
            if (!a->first_error)
                a->first_error = g_strdup(e->message);
            g_clear_error(&e);
        }
        if (a->set_group && !g_file_set_attribute_uint32(child, G_FILE_ATTRIBUTE_UNIX_GID, a->gid, G_FILE_QUERY_INFO_NOFOLLOW_SYMLINKS, NULL, &e)) {
            a->failed++;
            if (!a->first_error)
                a->first_error = g_strdup(e->message);
            g_clear_error(&e);
        }
        if (t == G_FILE_TYPE_DIRECTORY)
            apply_tree(a, child);
    }
    g_object_unref(en);
}

static void apply_thread(GTask *task, gpointer src, gpointer data, GCancellable *c)
{
    (void)src; (void)c;
    apply_tree(data, ((Apply *)data)->root);
    g_task_return_boolean(task, TRUE);
}

static void apply_done(GObject *src, GAsyncResult *res, gpointer data)
{
    (void)src; (void)res;
    Apply *a = data;
    if (a->failed) {
        char *msg = g_strdup_printf(ngettext("%u item could not be changed.\n%s", "%u items could not be changed.\n%s", a->failed),
                                    a->failed, a->first_error ? a->first_error : "");
        nf_error(NULL, _("Cannot change the permissions"), msg);
        g_free(msg);
    }
    g_object_unref(a->root);
    g_free(a->first_error);
    g_free(a);
    g_application_release(g_application_get_default());
}

static void props_free(Props *p)
{
    g_object_unref(p->file);
    g_free(p);
}

static void on_measured(GObject *src, GAsyncResult *res, gpointer data)
{
    GtkWidget *label = data;               /* we hold a reference, so it is safe even if the window closed */
    guint64 bytes = 0, dirs = 0, files = 0;
    GError *error = NULL;
    if (g_file_measure_disk_usage_finish(G_FILE(src), res, &bytes, &dirs, &files, &error)) {
        char *size = g_format_size(bytes);
        gulong items = (gulong)(files + dirs > 0 ? files + dirs - 1 : 0);   /* the folder itself does not count */
        char *text = g_strdup_printf(ngettext("%s, %lu item", "%s, %lu items", items), size, items);
        gtk_label_set_text(GTK_LABEL(label), text);
        g_free(text);
        g_free(size);
    }
    g_clear_error(&error);
    g_object_unref(label);
}

static void cancel_and_unref(gpointer c)
{
    g_cancellable_cancel(c);
    g_object_unref(c);
}

static GtkWidget *row(GtkWidget *grid, int r, const char *name, const char *value, GtkWidget **value_label)
{
    GtkWidget *k = gtk_label_new(name);
    gtk_label_set_xalign(GTK_LABEL(k), 0);
    gtk_style_context_add_class(gtk_widget_get_style_context(k), "dim-label");
    GtkWidget *v = gtk_label_new(value);
    gtk_label_set_xalign(GTK_LABEL(v), 0);
    gtk_label_set_selectable(GTK_LABEL(v), TRUE);
    gtk_label_set_line_wrap(GTK_LABEL(v), TRUE);
    gtk_label_set_line_wrap_mode(GTK_LABEL(v), PANGO_WRAP_WORD_CHAR);
    gtk_label_set_max_width_chars(GTK_LABEL(v), 48);
    gtk_grid_attach(GTK_GRID(grid), k, 0, r, 1, 1);
    gtk_grid_attach(GTK_GRID(grid), v, 1, r, 1, 1);
    if (value_label)
        *value_label = v;
    return v;
}

static void on_response(GtkDialog *d, int response, Props *p)
{
    if (response == GTK_RESPONSE_OK && p->editable) {
        GtkWindow *parent = gtk_window_get_transient_for(GTK_WINDOW(d));
        guint32 bits = 0;
        for (int i = 0; i < 9; i++)
            if (gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(p->bits[i])))
                bits |= 0400 >> i;
        guint32 mode = (p->mode & ~0777u) | bits;
        GError *error = NULL;
        if (mode != p->mode &&
            !g_file_set_attribute_uint32(p->file, G_FILE_ATTRIBUTE_UNIX_MODE, mode, G_FILE_QUERY_INFO_NONE, NULL, &error)) {
            nf_error(parent, _("Cannot change the permissions"), error->message);
            g_clear_error(&error);
        }

        guint32 uid = p->uid, gid = p->gid;
        gboolean set_owner = FALSE, set_group = FALSE;
        if (gtk_widget_get_sensitive(p->owner_entry)) {
            const char *t = gtk_entry_get_text(GTK_ENTRY(p->owner_entry));
            if (!parse_id(t, FALSE, &uid))
                nf_error(parent, _("Cannot change the owner"), t);
            else
                set_owner = uid != p->uid;
        }
        const char *gt = gtk_entry_get_text(GTK_ENTRY(p->group_entry));
        if (!parse_id(gt, TRUE, &gid))
            nf_error(parent, _("Cannot change the group"), gt);
        else
            set_group = gid != p->gid;
        if (set_owner &&
            !g_file_set_attribute_uint32(p->file, G_FILE_ATTRIBUTE_UNIX_UID, uid, G_FILE_QUERY_INFO_NONE, NULL, &error)) {
            nf_error(parent, _("Cannot change the owner"), error->message);
            g_clear_error(&error);
            set_owner = FALSE;
        }
        if (set_group &&
            !g_file_set_attribute_uint32(p->file, G_FILE_ATTRIBUTE_UNIX_GID, gid, G_FILE_QUERY_INFO_NONE, NULL, &error)) {
            nf_error(parent, _("Cannot change the group"), error->message);
            g_clear_error(&error);
            set_group = FALSE;
        }

        if (p->is_dir && gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(p->recurse))) {
            Apply *a = g_new0(Apply, 1);
            a->root = g_object_ref(p->file);
            a->dir_bits = bits;
            a->set_owner = set_owner;
            a->set_group = set_group;
            a->uid = uid;
            a->gid = gid;
            g_application_hold(g_application_get_default());
            GTask *t = g_task_new(NULL, NULL, apply_done, a);
            g_task_set_task_data(t, a, NULL);
            g_task_run_in_thread(t, apply_thread);
            g_object_unref(t);
        }
    }
    gtk_widget_destroy(GTK_WIDGET(d));
    props_free(p);
}


/* ---- checksums: MD5, SHA-1 and SHA-256 in one pass over the file, in a worker thread; paste a known value to compare ---- */
typedef struct {
    GFile *file;
    char  *md5, *sha1, *sha256;
    GtkWidget *button, *out, *cmp, *verdict;
    GCancellable *cancel;
    gboolean      running;        /* the worker thread still owns the file/cancellable */
} Sums;

static void sums_thread(GTask *task, gpointer src, gpointer data, GCancellable *c)
{
    (void)src; (void)c;
    Sums *s = data;
    GFileInputStream *in = g_file_read(s->file, s->cancel, NULL);
    if (!in) { g_task_return_boolean(task, FALSE); return; }
    GChecksum *a = g_checksum_new(G_CHECKSUM_MD5), *b = g_checksum_new(G_CHECKSUM_SHA1), *d = g_checksum_new(G_CHECKSUM_SHA256);
    guchar buf[65536];
    gssize n;
    while ((n = g_input_stream_read(G_INPUT_STREAM(in), buf, sizeof buf, s->cancel, NULL)) > 0) {
        g_checksum_update(a, buf, n);
        g_checksum_update(b, buf, n);
        g_checksum_update(d, buf, n);
    }
    gboolean ok = n == 0;
    if (ok) {
        s->md5 = g_strdup(g_checksum_get_string(a));
        s->sha1 = g_strdup(g_checksum_get_string(b));
        s->sha256 = g_strdup(g_checksum_get_string(d));
    }
    g_checksum_free(a); g_checksum_free(b); g_checksum_free(d);
    g_object_unref(in);
    g_task_return_boolean(task, ok);
}

static void sums_compare(Sums *s)
{
    if (!s->sha256)
        return;
    const char *want = gtk_entry_get_text(GTK_ENTRY(s->cmp));
    char *w = g_ascii_strdown(g_strstrip(g_strdup(want)), -1);
    gboolean ok = !strcmp(w, s->md5) || !strcmp(w, s->sha1) || !strcmp(w, s->sha256);
    gtk_label_set_text(GTK_LABEL(s->verdict), !*w ? "" : ok ? _("✔ matches") : _("✘ does not match"));
    g_free(w);
}

static void on_sums_changed(GtkEditable *e, Sums *s) { (void)e; sums_compare(s); }

static void sums_free(Sums *s)
{
    g_object_unref(s->cancel);
    g_object_unref(s->file);
    g_free(s->md5); g_free(s->sha1); g_free(s->sha256);
    g_free(s);
}

static void on_sums_done(GObject *src, GAsyncResult *res, gpointer data)
{
    (void)src;
    Sums *s = data;
    s->running = FALSE;
    gboolean ok = g_task_propagate_boolean(G_TASK(res), NULL);
    if (g_cancellable_is_cancelled(s->cancel)) {       /* the dialog was closed meanwhile: nobody else frees it */
        sums_free(s);
        return;
    }
    if (ok) {
        char *t = g_strdup_printf("MD5      %s\nSHA-1    %s\nSHA-256  %s", s->md5, s->sha1, s->sha256);
        gtk_label_set_text(GTK_LABEL(s->out), t);
        g_free(t);
        gtk_widget_show(s->cmp);
        gtk_widget_show(s->verdict);
        gtk_widget_hide(s->button);
    } else {
        gtk_label_set_text(GTK_LABEL(s->out), _("Cannot read the file."));
        gtk_widget_set_sensitive(s->button, TRUE);     /* try again */
    }
}

static void on_sums_clicked(GtkButton *b, Sums *s)
{
    gtk_widget_set_sensitive(GTK_WIDGET(b), FALSE);
    gtk_label_set_text(GTK_LABEL(s->out), _("Calculating…"));
    s->running = TRUE;
    GTask *t = g_task_new(NULL, NULL, on_sums_done, s);
    g_task_set_task_data(t, s, NULL);
    g_task_run_in_thread(t, sums_thread);
    g_object_unref(t);
}

static void sums_destroy(GtkWidget *w, Sums *s)
{
    (void)w;
    g_cancellable_cancel(s->cancel);
    if (!s->running)            /* idle or finished: free now; a running job frees itself in on_sums_done */
        sums_free(s);
}

static void add_checksums(GtkWidget *grid, int r, GFile *file)
{
    Sums *s = g_new0(Sums, 1);
    s->file = g_object_ref(file);
    s->cancel = g_cancellable_new();
    GtkWidget *k = gtk_label_new(_("Checksums"));
    gtk_label_set_xalign(GTK_LABEL(k), 0);
    gtk_widget_set_valign(k, GTK_ALIGN_START);
    gtk_style_context_add_class(gtk_widget_get_style_context(k), "dim-label");
    GtkWidget *box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 4);
    s->button = gtk_button_new_with_label(_("Calculate MD5 / SHA-1 / SHA-256"));
    gtk_widget_set_halign(s->button, GTK_ALIGN_START);
    s->out = gtk_label_new("");
    gtk_label_set_xalign(GTK_LABEL(s->out), 0);
    gtk_label_set_selectable(GTK_LABEL(s->out), TRUE);
    PangoAttrList *at = pango_attr_list_new();
    pango_attr_list_insert(at, pango_attr_family_new("monospace"));
    pango_attr_list_insert(at, pango_attr_scale_new(0.85));
    gtk_label_set_attributes(GTK_LABEL(s->out), at);
    pango_attr_list_unref(at);
    s->cmp = gtk_entry_new();
    gtk_entry_set_placeholder_text(GTK_ENTRY(s->cmp), _("Paste a checksum to compare"));
    s->verdict = gtk_label_new("");
    gtk_label_set_xalign(GTK_LABEL(s->verdict), 0);
    gtk_box_pack_start(GTK_BOX(box), s->button, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(box), s->out, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(box), s->cmp, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(box), s->verdict, FALSE, FALSE, 0);
    gtk_grid_attach(GTK_GRID(grid), k, 0, r, 1, 1);
    gtk_grid_attach(GTK_GRID(grid), box, 1, r, 1, 1);
    gtk_widget_show_all(box);
    gtk_widget_set_no_show_all(s->cmp, TRUE);
    gtk_widget_set_no_show_all(s->verdict, TRUE);
    gtk_widget_hide(s->cmp);
    gtk_widget_hide(s->verdict);
    g_signal_connect(s->button, "clicked", G_CALLBACK(on_sums_clicked), s);
    g_signal_connect(s->cmp, "changed", G_CALLBACK(on_sums_changed), s);
    g_signal_connect(box, "destroy", G_CALLBACK(sums_destroy), s);
}

void nf_properties(GtkWindow *parent, GFile *file)
{
    GFileInfo *i = g_file_query_info(file,
        "standard::*,time::modified,time::access,unix::mode,unix::uid,unix::gid,owner::user,owner::group,filesystem::free",
        G_FILE_QUERY_INFO_NOFOLLOW_SYMLINKS, NULL, NULL);
    if (!i)
        return;
    gboolean is_dir = g_file_info_get_file_type(i) == G_FILE_TYPE_DIRECTORY;
    gboolean is_link = g_file_info_get_is_symlink(i);

    Props *p = g_new0(Props, 1);
    p->file = g_object_ref(file);
    p->mode = g_file_info_get_attribute_uint32(i, G_FILE_ATTRIBUTE_UNIX_MODE);
    p->uid = g_file_info_get_attribute_uint32(i, G_FILE_ATTRIBUTE_UNIX_UID);
    p->gid = g_file_info_get_attribute_uint32(i, G_FILE_ATTRIBUTE_UNIX_GID);
    p->is_dir = is_dir;
    p->editable = g_file_info_has_attribute(i, G_FILE_ATTRIBUTE_UNIX_MODE) && !is_link
               && g_file_is_native(file)
               && (geteuid() == 0 || geteuid() == g_file_info_get_attribute_uint32(i, G_FILE_ATTRIBUTE_UNIX_UID));

    GtkWidget *d = gtk_dialog_new_with_buttons(_("Properties"), parent, GTK_DIALOG_DESTROY_WITH_PARENT,
                       p->editable ? _("_Cancel") : _("_Close"), GTK_RESPONSE_CANCEL, NULL);
    if (p->editable)
        gtk_dialog_add_button(GTK_DIALOG(d), _("_OK"), GTK_RESPONSE_OK);
    GtkWidget *box = gtk_dialog_get_content_area(GTK_DIALOG(d));
    gtk_container_set_border_width(GTK_CONTAINER(box), 14);
    gtk_box_set_spacing(GTK_BOX(box), 12);

    GtkWidget *grid = gtk_grid_new();
    gtk_grid_set_row_spacing(GTK_GRID(grid), 6);
    gtk_grid_set_column_spacing(GTK_GRID(grid), 14);
    gtk_box_pack_start(GTK_BOX(box), grid, FALSE, FALSE, 0);

    const char *ct = g_file_info_get_content_type(i);
    char *type = ct ? g_content_type_get_description(ct) : g_strdup("?");
    char *where = g_file_get_parse_name(file);
    char *size = g_format_size(g_file_info_get_size(i));
    const char *user = g_file_info_get_attribute_string(i, G_FILE_ATTRIBUTE_OWNER_USER);
    const char *group = g_file_info_get_attribute_string(i, G_FILE_ATTRIBUTE_OWNER_GROUP);
    char *owner = g_strdup_printf("%s : %s", user ? user : "?", group ? group : "?");
    char *times[2];
    const char *time_attrs[2] = { G_FILE_ATTRIBUTE_TIME_MODIFIED, G_FILE_ATTRIBUTE_TIME_ACCESS };
    for (int k = 0; k < 2; k++) {
        GDateTime *dt = g_date_time_new_from_unix_local(g_file_info_get_attribute_uint64(i, time_attrs[k]));
        times[k] = dt ? g_date_time_format(dt, "%Y-%m-%d %H:%M") : g_strdup("?");
        if (dt)
            g_date_time_unref(dt);
    }

    int r = 0;
    row(grid, r++, _("Name"), g_file_info_get_display_name(i), NULL);
    row(grid, r++, _("Type"), type, NULL);
    GtkWidget *size_label;
    row(grid, r++, _("Size"), is_dir ? _("Calculating…") : size, &size_label);
    row(grid, r++, _("Location"), where, NULL);
    row(grid, r++, _("Modified"), times[0], NULL);
    row(grid, r++, _("Accessed"), times[1], NULL);
    if (!is_dir && g_file_info_get_file_type(i) == G_FILE_TYPE_REGULAR)
        add_checksums(grid, r++, file);
    if (p->editable) {
        const char *uname = user ? user : "";
        const char *gname = group ? group : "";
        GtkWidget *k1 = gtk_label_new(_("Owner")), *k2 = gtk_label_new(_("Group"));
        gtk_label_set_xalign(GTK_LABEL(k1), 0);
        gtk_label_set_xalign(GTK_LABEL(k2), 0);
        p->owner_entry = gtk_entry_new();
        p->group_entry = gtk_entry_new();
        gtk_entry_set_text(GTK_ENTRY(p->owner_entry), uname);
        gtk_entry_set_text(GTK_ENTRY(p->group_entry), gname);
        gtk_widget_set_sensitive(p->owner_entry, geteuid() == 0);   /* only root may give a file away */
        gtk_grid_attach(GTK_GRID(grid), k1, 0, r, 1, 1);
        gtk_grid_attach(GTK_GRID(grid), p->owner_entry, 1, r++, 1, 1);
        gtk_grid_attach(GTK_GRID(grid), k2, 0, r, 1, 1);
        gtk_grid_attach(GTK_GRID(grid), p->group_entry, 1, r++, 1, 1);
    } else {
        row(grid, r++, _("Owner"), owner, NULL);
    }
    if (g_file_info_has_attribute(i, G_FILE_ATTRIBUTE_FILESYSTEM_FREE)) {
        char *fr = g_format_size(g_file_info_get_attribute_uint64(i, G_FILE_ATTRIBUTE_FILESYSTEM_FREE));
        row(grid, r++, _("Free space on this disk"), fr, NULL);
        g_free(fr);
    }

    if (is_dir) {
        GCancellable *cancel = g_cancellable_new();
        g_object_set_data_full(G_OBJECT(d), "nf-cancel", cancel, cancel_and_unref);
        g_file_measure_disk_usage_async(file, G_FILE_MEASURE_NONE, G_PRIORITY_LOW, cancel, NULL, NULL,
                                        on_measured, g_object_ref(size_label));
    }

    if (g_file_info_has_attribute(i, G_FILE_ATTRIBUTE_UNIX_MODE)) {
        GtkWidget *frame = gtk_frame_new(_("Permissions"));
        GtkWidget *pg = gtk_grid_new();
        gtk_grid_set_row_spacing(GTK_GRID(pg), 6);
        gtk_grid_set_column_spacing(GTK_GRID(pg), 18);
        gtk_container_set_border_width(GTK_CONTAINER(pg), 10);
        gtk_container_add(GTK_CONTAINER(frame), pg);
        const char *cols[3] = { _("Read"), _("Write"), _("Execute") };
        const char *rows[3] = { _("Owner"), _("Group"), _("Others") };
        for (int c = 0; c < 3; c++)
            gtk_grid_attach(GTK_GRID(pg), gtk_label_new(cols[c]), c + 1, 0, 1, 1);
        for (int ro = 0; ro < 3; ro++) {
            GtkWidget *name = gtk_label_new(rows[ro]);
            gtk_label_set_xalign(GTK_LABEL(name), 0);
            gtk_widget_set_hexpand(name, TRUE);
            gtk_grid_attach(GTK_GRID(pg), name, 0, ro + 1, 1, 1);
            for (int c = 0; c < 3; c++) {
                int bit = ro * 3 + c;
                GtkWidget *cb = gtk_check_button_new();
                gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(cb), (p->mode & (0400 >> bit)) != 0);
                gtk_widget_set_sensitive(cb, p->editable);
                gtk_widget_set_halign(cb, GTK_ALIGN_CENTER);
                gtk_grid_attach(GTK_GRID(pg), cb, c + 1, ro + 1, 1, 1);
                p->bits[bit] = cb;
            }
        }
        gtk_box_pack_start(GTK_BOX(box), frame, FALSE, FALSE, 0);
        if (is_dir && p->editable) {
            p->recurse = gtk_check_button_new_with_label(_("Apply to enclosed items"));
            gtk_box_pack_start(GTK_BOX(box), p->recurse, FALSE, FALSE, 0);
        }
    } else {
        p->editable = FALSE;
    }

    g_signal_connect(d, "response", G_CALLBACK(on_response), p);
    gtk_widget_show_all(d);

    g_free(type);
    g_free(where);
    g_free(size);
    g_free(owner);
    g_free(times[0]);
    g_free(times[1]);
    g_object_unref(i);
}
