/* Compress and extract. The work is done by the system tools (bsdtar when present, else tar/zip/unzip),
 * started without a shell: names are passed as separate arguments, so odd file names are safe. */
#include "nema-files.h"

typedef struct {
    GtkWindow    *parent;
    GtkWidget    *dialog, *bar;
    GSubprocess  *proc;
    guint         pulse;
    GFile        *output;       /* what was created: removed again if the job fails or is cancelled */
    gboolean      is_extract, cancelled;
} Job;

static gboolean has(const char *prog)
{
    char *p = g_find_program_in_path(prog);
    g_free(p);
    return p != NULL;
}

gboolean nf_archive_is_archive(const char *content_type, const char *name)
{
    static const char *types[] = { "application/zip", "application/x-tar", "application/x-compressed-tar",
        "application/x-xz-compressed-tar", "application/x-bzip-compressed-tar", "application/x-7z-compressed",
        "application/x-rar", "application/vnd.rar", "application/gzip", "application/x-gzip", "application/x-xz",
        "application/x-bzip2", "application/x-zstd-compressed-tar", "application/zstd", "application/x-cpio" };
    if (content_type)
        for (guint i = 0; i < G_N_ELEMENTS(types); i++)
            if (g_content_type_is_a(content_type, types[i]))
                return TRUE;
    static const char *ext[] = { ".zip", ".tar", ".tar.gz", ".tgz", ".tar.xz", ".txz", ".tar.bz2", ".tar.zst", ".7z", ".rar" };
    for (guint i = 0; i < G_N_ELEMENTS(ext); i++)
        if (g_str_has_suffix(name, ext[i]))
            return TRUE;
    return FALSE;
}

static void job_end(Job *j, const char *error)
{
    g_source_remove(j->pulse);
    gtk_widget_destroy(j->dialog);
    if (error && !j->cancelled) {
        nf_error(j->parent, j->is_extract ? _("Cannot extract") : _("Cannot compress"), error);
    }
    if (error && j->output) {   /* a half-written result is worse than none */
        char *path = g_file_get_path(j->output);
        if (path) {
            char *argv[] = { "rm", "-rf", "--", path, NULL };
            g_spawn_async(NULL, argv, NULL, G_SPAWN_SEARCH_PATH, NULL, NULL, NULL, NULL);
            g_free(path);
        }
    } else if (!error && j->output) {
        nf_undo_push_created(j->output);
    }
    g_clear_object(&j->output);
    g_clear_object(&j->proc);
    g_clear_object(&j->parent);
    g_free(j);
    g_application_release(g_application_get_default());
}

static void on_wait(GObject *src, GAsyncResult *res, gpointer data)
{
    Job *j = data;
    GError *e = NULL;
    g_subprocess_wait_finish(G_SUBPROCESS(src), res, &e);
    if (e) {
        job_end(j, e->message);
        g_error_free(e);
    } else if (j->cancelled) {
        job_end(j, "cancelled");
    } else if (!g_subprocess_get_successful(j->proc)) {
        char *msg = NULL;
        GInputStream *err = g_subprocess_get_stderr_pipe(j->proc);
        if (err) {
            char buf[1024] = { 0 };
            gssize n = g_input_stream_read(err, buf, sizeof buf - 1, NULL, NULL);
            if (n > 0)
                msg = g_strdup(buf);
        }
        job_end(j, msg && *msg ? msg : _("The tool reported an error"));
        g_free(msg);
    } else {
        job_end(j, NULL);
    }
}

static gboolean pulse(gpointer data)
{
    gtk_progress_bar_pulse(GTK_PROGRESS_BAR(((Job *)data)->bar));
    return G_SOURCE_CONTINUE;
}

static void on_cancel(GtkDialog *d, int r, Job *j)
{
    (void)d; (void)r;
    j->cancelled = TRUE;
    g_subprocess_force_exit(j->proc);
}

/* argv is owned by the caller */
static void run_job(GtkWindow *parent, const char *title, const char *cwd, char **argv, GFile *output, gboolean extract)
{
    GSubprocessLauncher *l = g_subprocess_launcher_new(G_SUBPROCESS_FLAGS_STDERR_PIPE | G_SUBPROCESS_FLAGS_STDOUT_SILENCE);
    if (cwd)
        g_subprocess_launcher_set_cwd(l, cwd);
    GError *e = NULL;
    GSubprocess *p = g_subprocess_launcher_spawnv(l, (const char *const *)argv, &e);
    g_object_unref(l);
    if (!p) {
        nf_error(parent, title, e->message);
        g_clear_error(&e);
        return;
    }
    Job *j = g_new0(Job, 1);
    j->parent = parent ? g_object_ref(parent) : NULL;
    j->proc = p;
    j->output = output ? g_object_ref(output) : NULL;
    j->is_extract = extract;
    j->dialog = gtk_dialog_new_with_buttons(title, parent, GTK_DIALOG_DESTROY_WITH_PARENT, _("_Cancel"), GTK_RESPONSE_CANCEL, NULL);
    GtkWidget *box = gtk_dialog_get_content_area(GTK_DIALOG(j->dialog));
    gtk_container_set_border_width(GTK_CONTAINER(box), 14);
    j->bar = gtk_progress_bar_new();
    gtk_widget_set_size_request(j->bar, 340, -1);
    gtk_box_pack_start(GTK_BOX(box), j->bar, FALSE, FALSE, 4);
    g_signal_connect(j->dialog, "response", G_CALLBACK(on_cancel), j);
    gtk_widget_show_all(j->dialog);
    j->pulse = g_timeout_add(120, pulse, j);
    g_application_hold(g_application_get_default());
    g_subprocess_wait_async(p, NULL, on_wait, j);
}

static GFile *unique_child(GFile *dir, const char *name)
{
    GFile *t = g_file_get_child(dir, name);
    for (int i = 2; g_file_query_exists(t, NULL); i++) {
        char *n = g_strdup_printf("%s (%d)", name, i);
        g_object_unref(t);
        t = g_file_get_child(dir, n);
        g_free(n);
    }
    return t;
}

/* "a.tar.gz" -> "a" */
static char *stem_of(const char *name)
{
    static const char *ext[] = { ".tar.gz", ".tar.xz", ".tar.bz2", ".tar.zst", ".tgz", ".txz", ".zip", ".tar", ".7z", ".rar", ".gz", ".xz", ".bz2", ".zst" };
    for (guint i = 0; i < G_N_ELEMENTS(ext); i++)
        if (g_str_has_suffix(name, ext[i]) && strlen(name) > strlen(ext[i]))
            return g_strndup(name, strlen(name) - strlen(ext[i]));
    return g_strdup(name);
}

void nf_archive_extract(GtkWindow *parent, GFile *archive, GFile *dir)
{
    char *base = g_file_get_basename(archive);
    char *stem = stem_of(base);
    char *src = g_file_get_path(archive);
    GFile *target = unique_child(dir, stem);
    char *dst = g_file_get_path(target);
    if (!src || !dst) {
        nf_error(parent, _("Cannot extract"), _("Only files on this computer can be extracted."));
    } else if (g_mkdir_with_parents(dst, 0755) != 0) {
        nf_error(parent, _("Cannot extract"), g_strerror(errno));
    } else {
        char *argv[8] = { 0 };
        int n = 0;
        if (has("bsdtar")) {
            argv[n++] = "bsdtar"; argv[n++] = "-x"; argv[n++] = "-f"; argv[n++] = src; argv[n++] = "-C"; argv[n++] = dst;
        } else if (g_str_has_suffix(base, ".zip") && has("unzip")) {
            argv[n++] = "unzip"; argv[n++] = "-q"; argv[n++] = src; argv[n++] = "-d"; argv[n++] = dst;
        } else if (has("tar")) {
            argv[n++] = "tar"; argv[n++] = "-xf"; argv[n++] = src; argv[n++] = "-C"; argv[n++] = dst;
        }
        if (n)
            run_job(parent, _("Extracting"), NULL, argv, target, TRUE);
        else
            nf_error(parent, _("Cannot extract"), _("Install libarchive (bsdtar) to extract this file."));
    }
    g_free(base); g_free(stem); g_free(src); g_free(dst);
    g_object_unref(target);
}

typedef struct { const char *label, *ext; } Format;

static int list_formats(Format *formats)
{
    gboolean bsd = has("bsdtar");
    int nf = 0;
    if (bsd || has("zip"))                formats[nf++] = (Format){ "zip", ".zip" };
    if (bsd || has("tar"))                formats[nf++] = (Format){ "tar.gz", ".tar.gz" };
    if (bsd || has("tar"))                formats[nf++] = (Format){ "tar.xz", ".tar.xz" };
    if (bsd)                              formats[nf++] = (Format){ "7z", ".7z" };
    return nf;
}

/* the same-folder rule, the tool choice and the job; the dialog is only a front end */
gboolean nf_archive_compress_named(GtkWindow *parent, GList *files, GFile *dir, const char *name, const char *format)
{
    for (GList *l = files; l; l = l->next) {      /* the names are given relative to one folder */
        GFile *p = g_file_get_parent(l->data);
        gboolean same = p && g_file_equal(p, dir);
        g_clear_object(&p);
        if (!same) {
            nf_error(parent, _("Cannot compress"), _("Select items from one folder."));
            return FALSE;
        }
    }
    Format formats[4];
    int nf = list_formats(formats), fi = -1;
    for (int i = 0; i < nf; i++)
        if (!strcmp(formats[i].label, format))
            fi = i;
    gboolean bsd = has("bsdtar");
    char *cwd = g_file_get_path(dir);
    if (fi < 0 || !*name || strchr(name, '/') || !cwd) {
        nf_error(parent, _("Cannot compress"), !cwd ? _("Only files on this computer can be compressed.") : _("Install libarchive (bsdtar) or zip."));
        g_free(cwd);
        return FALSE;
    }
    char *file = g_strconcat(name, formats[fi].ext, NULL);
    GFile *out = unique_child(dir, file);
    char *outname = g_file_get_basename(out);
    GPtrArray *a = g_ptr_array_new_with_free_func(g_free);
    if (!bsd && !strcmp(format, "zip")) {
        g_ptr_array_add(a, g_strdup("zip")); g_ptr_array_add(a, g_strdup("-r")); g_ptr_array_add(a, g_strdup("-q"));
        g_ptr_array_add(a, g_strdup(outname)); g_ptr_array_add(a, g_strdup("--"));
    } else if (bsd) {
        g_ptr_array_add(a, g_strdup("bsdtar")); g_ptr_array_add(a, g_strdup("-a")); g_ptr_array_add(a, g_strdup("-c"));
        g_ptr_array_add(a, g_strdup("-f")); g_ptr_array_add(a, g_strdup(outname));
    } else {
        g_ptr_array_add(a, g_strdup("tar"));
        g_ptr_array_add(a, g_strdup(!strcmp(format, "tar.gz") ? "-czf" : "-cJf"));
        g_ptr_array_add(a, g_strdup(outname));
    }
    for (GList *l = files; l; l = l->next) {
        char *b = g_file_get_basename(l->data);
        g_ptr_array_add(a, g_strconcat("./", b, NULL));   /* a name like "-x" can never look like an option */
        g_free(b);
    }
    g_ptr_array_add(a, NULL);
    run_job(parent, _("Compressing"), cwd, (char **)a->pdata, out, FALSE);
    g_ptr_array_free(a, TRUE);
    g_free(file); g_free(outname); g_free(cwd);
    g_object_unref(out);
    return TRUE;
}

void nf_archive_compress(GtkWindow *parent, GList *files, GFile *dir)
{
    if (!files)
        return;
    Format formats[4];
    int nf = list_formats(formats);
    if (!nf) {
        nf_error(parent, _("Cannot compress"), _("Install libarchive (bsdtar) or zip."));
        return;
    }
    GtkWidget *d = gtk_dialog_new_with_buttons(_("Compress"), parent, GTK_DIALOG_MODAL,
                       _("_Cancel"), GTK_RESPONSE_CANCEL, _("_Compress"), GTK_RESPONSE_OK, NULL);
    gtk_dialog_set_default_response(GTK_DIALOG(d), GTK_RESPONSE_OK);
    GtkWidget *box = gtk_dialog_get_content_area(GTK_DIALOG(d));
    gtk_container_set_border_width(GTK_CONTAINER(box), 12);
    gtk_box_set_spacing(GTK_BOX(box), 8);
    GtkWidget *entry = gtk_entry_new();
    gtk_entry_set_activates_default(GTK_ENTRY(entry), TRUE);
    char *first = g_file_get_basename(files->data);
    char *def = files->next ? g_strdup(_("Archive")) : stem_of(first);
    gtk_entry_set_text(GTK_ENTRY(entry), def);
    GtkWidget *combo = gtk_combo_box_text_new();
    for (int i = 0; i < nf; i++)
        gtk_combo_box_text_append_text(GTK_COMBO_BOX_TEXT(combo), formats[i].label);
    gtk_combo_box_set_active(GTK_COMBO_BOX(combo), 0);
    gtk_box_pack_start(GTK_BOX(box), gtk_label_new(_("Archive name:")), FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(box), entry, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(box), combo, FALSE, FALSE, 0);
    gtk_widget_show_all(d);

    if (gtk_dialog_run(GTK_DIALOG(d)) == GTK_RESPONSE_OK) {
        const char *name = gtk_entry_get_text(GTK_ENTRY(entry));
        int fi = gtk_combo_box_get_active(GTK_COMBO_BOX(combo));
        if (*name && fi >= 0)
            nf_archive_compress_named(parent, files, dir, name, formats[fi].label);
    }
    gtk_widget_destroy(d);
    g_free(first);
    g_free(def);
}
