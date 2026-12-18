/* Custom actions and scripts in the context menu (like Nemo actions / Nautilus scripts).
 *
 *   ~/.config/nema-files/actions/NAME.action   (and /usr/share/nema-files/actions, the user's file wins)
 *       [Action]
 *       Name=Mount ISO image
 *       Name[ar]=...
 *       Exec=sh -c 'echo "$1"' sh %f        %f = first file, %F = all files, %d = this folder
 *       Selection=one|many|any|none         (default any)
 *       Extensions=iso;img                  (optional: only for these file types)
 *       Folder=yes|no                       (optional: only for folders / only for files)
 *       TryExec=udisksctl                   (optional: hidden when this program is missing)
 *
 *   ~/.config/nema-files/scripts/<name>        every executable file is run with the selected files as arguments
 */
#include "nema-files.h"
#include <glib/gstdio.h>

typedef struct { char **argv; GFile *dir; GtkWindow *win; GList *files; gboolean script; } Run;

static void run_free(gpointer p)
{
    Run *r = p;
    g_strfreev(r->argv);
    g_clear_object(&r->dir);
    g_list_free_full(r->files, g_object_unref);
    g_free(r);
}

static char *path_of(GFile *f)
{
    char *p = g_file_get_path(f);
    return p ? p : g_file_get_uri(f);
}

static void on_run(GtkMenuItem *item, gpointer unused)
{
    (void)unused;
    Run *r = g_object_get_data(G_OBJECT(item), "run");
    GPtrArray *argv = g_ptr_array_new_with_free_func(g_free);
    for (int i = 0; r->argv[i]; i++) {
        const char *t = r->argv[i];
        if (!r->script && !strcmp(t, "%F")) {
            for (GList *l = r->files; l; l = l->next)
                g_ptr_array_add(argv, path_of(l->data));
        } else if (!r->script && !strcmp(t, "%f")) {
            if (r->files)
                g_ptr_array_add(argv, path_of(r->files->data));
        } else if (!r->script && !strcmp(t, "%d")) {
            g_ptr_array_add(argv, path_of(r->dir));
        } else {
            g_ptr_array_add(argv, g_strdup(t));
        }
    }
    if (r->script)
        for (GList *l = r->files; l; l = l->next)
            g_ptr_array_add(argv, path_of(l->data));
    g_ptr_array_add(argv, NULL);

    char *cwd = g_file_get_path(r->dir);
    char *dirvar = path_of(r->dir);
    char **env = g_environ_setenv(g_get_environ(), "NEMA_FILES_DIR", dirvar, TRUE);
    GError *err = NULL;
    if (!g_spawn_async(cwd, (char **)argv->pdata, env, G_SPAWN_SEARCH_PATH | G_SPAWN_STDOUT_TO_DEV_NULL | G_SPAWN_STDERR_TO_DEV_NULL,
                       NULL, NULL, NULL, &err)) {
        nf_error(r->win, _("Cannot run the action"), err->message);
        g_error_free(err);
    }
    g_strfreev(env);
    g_free(cwd);
    g_free(dirvar);
    g_ptr_array_free(argv, TRUE);
}

static void add_item(GtkWidget *menu, const char *label, char **argv, GFile *dir, GtkWindow *win, GList *sel, gboolean script)
{
    Run *r = g_new0(Run, 1);
    r->argv = argv;
    r->dir = g_object_ref(dir);
    r->win = win;
    r->script = script;
    for (GList *l = sel; l; l = l->next)
        r->files = g_list_append(r->files, g_object_ref(l->data));
    GtkWidget *it = gtk_menu_item_new_with_label(label);
    g_object_set_data_full(G_OBJECT(it), "run", r, run_free);
    g_signal_connect(it, "activate", G_CALLBACK(on_run), NULL);
    gtk_menu_shell_append(GTK_MENU_SHELL(menu), it);
}

static gboolean matches(GKeyFile *kf, GList *sel)
{
    guint n = g_list_length(sel);
    char *s = g_key_file_get_string(kf, "Action", "Selection", NULL);
    gboolean ok = TRUE;
    if (s) {
        if (!strcmp(s, "one")) ok = n == 1;
        else if (!strcmp(s, "many")) ok = n > 1;
        else if (!strcmp(s, "none")) ok = n == 0;
        else ok = n >= 1;
    } else {
        ok = n >= 1;
    }
    g_free(s);
    if (!ok)
        return FALSE;
    char *folder = g_key_file_get_string(kf, "Action", "Folder", NULL);
    char **exts = g_key_file_get_string_list(kf, "Action", "Extensions", NULL, NULL);
    for (GList *l = sel; ok && l; l = l->next) {
        gboolean dir = g_file_query_file_type(l->data, G_FILE_QUERY_INFO_NONE, NULL) == G_FILE_TYPE_DIRECTORY;
        if (folder && !strcmp(folder, "yes") && !dir) ok = FALSE;
        if (folder && !strcmp(folder, "no") && dir) ok = FALSE;
        if (ok && exts && *exts) {
            char *name = g_file_get_basename(l->data), *lower = g_ascii_strdown(name, -1);
            gboolean any = FALSE;
            for (int i = 0; exts[i]; i++) {
                char *suffix = g_strdup_printf(".%s", exts[i]);
                char *ls = g_ascii_strdown(suffix, -1);
                if (g_str_has_suffix(lower, ls)) any = TRUE;
                g_free(suffix); g_free(ls);
            }
            if (!any) ok = FALSE;
            g_free(name); g_free(lower);
        }
    }
    g_free(folder);
    g_strfreev(exts);
    return ok;
}

char *nf_actions_dir(void) { return g_build_filename(g_get_user_config_dir(), "nema-files", "actions", NULL); }
char *nf_scripts_dir(void) { return g_build_filename(g_get_user_config_dir(), "nema-files", "scripts", NULL); }

static gint cmp_names(gconstpointer a, gconstpointer b)
{
    return g_ascii_strcasecmp(*(char *const *)a, *(char *const *)b);
}

static void load_dir(GtkWidget *menu, const char *dirpath, GHashTable *seen, GFile *dir, GtkWindow *win, GList *sel, int *count)
{
    GDir *d = g_dir_open(dirpath, 0, NULL);
    if (!d)
        return;
    GPtrArray *names = g_ptr_array_new_with_free_func(g_free);
    for (const char *n; (n = g_dir_read_name(d));)
        if (g_str_has_suffix(n, ".action"))
            g_ptr_array_add(names, g_strdup(n));
    g_dir_close(d);
    g_ptr_array_sort(names, cmp_names);
    for (guint i = 0; i < names->len; i++) {
        const char *n = g_ptr_array_index(names, i);
        if (g_hash_table_contains(seen, n))
            continue;
        g_hash_table_add(seen, g_strdup(n));
        char *path = g_build_filename(dirpath, n, NULL);
        GKeyFile *kf = g_key_file_new();
        if (g_key_file_load_from_file(kf, path, G_KEY_FILE_NONE, NULL) && matches(kf, sel)) {
            char *try_exec = g_key_file_get_string(kf, "Action", "TryExec", NULL);
            char *found = try_exec ? g_find_program_in_path(try_exec) : NULL;
            char *exec = g_key_file_get_string(kf, "Action", "Exec", NULL);
            char *name = g_key_file_get_locale_string(kf, "Action", "Name", NULL, NULL);
            char **argv = NULL;
            if ((!try_exec || found) && exec && name && g_shell_parse_argv(exec, NULL, &argv, NULL)) {
                add_item(menu, name, argv, dir, win, sel, FALSE);
                (*count)++;
            }
            g_free(try_exec); g_free(found); g_free(exec); g_free(name);
        }
        g_key_file_free(kf);
        g_free(path);
    }
    g_ptr_array_free(names, TRUE);
}

/* appends the actions (and a Scripts submenu) that fit the selection; returns how many items were added */
int nf_actions_append(GtkWidget *menu, GtkWindow *win, GList *sel, GFile *dir)
{
    int count = 0;
    GHashTable *seen = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);
    char *user = nf_actions_dir();
    char *sys = g_build_filename(g_getenv("NEMA_FILES_DATADIR") ? g_getenv("NEMA_FILES_DATADIR") : NF_DATADIR, "actions", NULL);
    load_dir(menu, user, seen, dir, win, sel, &count);
    load_dir(menu, sys, seen, dir, win, sel, &count);
    g_free(user); g_free(sys);
    g_hash_table_destroy(seen);

    char *sdir = nf_scripts_dir();
    GDir *d = g_dir_open(sdir, 0, NULL);
    if (d) {
        GtkWidget *sub = gtk_menu_new();
        int n = 0;
        for (const char *name; (name = g_dir_read_name(d));) {
            char *path = g_build_filename(sdir, name, NULL);
            if (g_file_test(path, G_FILE_TEST_IS_EXECUTABLE) && !g_file_test(path, G_FILE_TEST_IS_DIR)) {
                char **argv = g_new0(char *, 2);
                argv[0] = path;
                path = NULL;
                add_item(sub, name, argv, dir, win, sel, TRUE);
                n++;
            }
            g_free(path);
        }
        g_dir_close(d);
        if (n) {
            GtkWidget *top = gtk_menu_item_new_with_label(_("Scripts"));
            gtk_menu_item_set_submenu(GTK_MENU_ITEM(top), sub);
            gtk_menu_shell_append(GTK_MENU_SHELL(menu), top);
            count++;
        } else {
            gtk_widget_destroy(sub);
        }
    }
    g_free(sdir);
    return count;
}

/* TRUE when everything under f (and f) is gone */
static gboolean trash_delete_tree(GFile *f)
{
    gboolean ok = TRUE;
    if (g_file_query_file_type(f, G_FILE_QUERY_INFO_NOFOLLOW_SYMLINKS, NULL) == G_FILE_TYPE_DIRECTORY) {
        GFileEnumerator *en = g_file_enumerate_children(f, "standard::name", G_FILE_QUERY_INFO_NOFOLLOW_SYMLINKS, NULL, NULL);
        while (en) {
            GFileInfo *info = NULL;
            GFile *child = NULL;
            if (!g_file_enumerator_iterate(en, &info, &child, NULL, NULL) || !info)
                break;
            if (!trash_delete_tree(child))
                ok = FALSE;
        }
        g_clear_object(&en);
    }
    if (!ok)
        return FALSE;
    GError *err = NULL;
    if (!g_file_delete(f, NULL, &err)) {
        gboolean gone = g_error_matches(err, G_IO_ERROR, G_IO_ERROR_NOT_FOUND);
        g_error_free(err);
        return gone;
    }
    return TRUE;
}

/* ---- empty the trash by itself: items that have been in it for more than N days (Settings: Edit > Auto-Empty Trash) ---- */
/* the home trash follows the freedesktop.org Trash spec: files/NAME plus info/NAME.trashinfo with DeletionDate (local time) */
static void autoclean_thread(GTask *task, gpointer src, gpointer data, GCancellable *c)
{
    (void)src; (void)c;
    gint64 limit = GPOINTER_TO_INT(data) * 86400LL;
    char *base = g_build_filename(g_get_user_data_dir(), "Trash", NULL);
    char *infos = g_build_filename(base, "info", NULL);
    GDir *d = g_dir_open(infos, 0, NULL);
    GTimeZone *tz = g_time_zone_new_local();
    GDateTime *nowdt = g_date_time_new_now_utc();
    gint64 now_s = g_date_time_to_unix(nowdt);
    g_date_time_unref(nowdt);
    for (const char *n; d && (n = g_dir_read_name(d));) {
        if (!g_str_has_suffix(n, ".trashinfo"))
            continue;
        char *info = g_build_filename(infos, n, NULL);
        GKeyFile *kf = g_key_file_new();
        char *ds = g_key_file_load_from_file(kf, info, G_KEY_FILE_NONE, NULL)
                 ? g_key_file_get_string(kf, "Trash Info", "DeletionDate", NULL) : NULL;
        GDateTime *when = ds ? g_date_time_new_from_iso8601(ds, tz) : NULL;
        if (when && now_s - g_date_time_to_unix(when) > limit) {
            char *name = g_strndup(n, strlen(n) - strlen(".trashinfo"));
            char *path = g_build_filename(base, "files", name, NULL);
            GFile *f = g_file_new_for_path(path);
            if (trash_delete_tree(f))        /* the .trashinfo goes only after the item itself: a failure is retried next time */
                g_unlink(info);
            g_object_unref(f);
            g_free(name); g_free(path);
        }
        if (when) g_date_time_unref(when);
        g_free(ds);
        g_key_file_free(kf);
        g_free(info);
    }
    if (d) g_dir_close(d);
    g_time_zone_unref(tz);
    g_free(infos); g_free(base);
    g_task_return_boolean(task, TRUE);
}

void nf_trash_autoclean(void)
{
    int days = nf_settings()->trash_days;
    if (days <= 0)
        return;
    GTask *t = g_task_new(NULL, NULL, NULL, NULL);
    g_task_set_task_data(t, GINT_TO_POINTER(days), NULL);
    g_task_run_in_thread(t, autoclean_thread);
    g_object_unref(t);
}
