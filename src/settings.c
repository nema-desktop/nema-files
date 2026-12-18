/* View settings that survive a restart. Plain INI file, written atomically. */
#include "nema-files.h"

static NfSettings S = { .width = 960, .height = 600, .sidebar = 190, .search_sub = TRUE };

NfSettings *nf_settings(void)
{
    if (!S.sort)
        S.sort = g_strdup("name");
    return &S;
}

static char *settings_path(void)
{
    return g_build_filename(g_get_user_config_dir(), "nema-files", "settings.ini", NULL);
}

static int get_int(GKeyFile *kf, const char *group, const char *key, int def, int lo, int hi)
{
    GError *e = NULL;
    int v = g_key_file_get_integer(kf, group, key, &e);
    if (e) {
        g_error_free(e);
        return def;
    }
    return CLAMP(v, lo, hi);
}

static gboolean get_bool(GKeyFile *kf, const char *group, const char *key, gboolean def)
{
    GError *e = NULL;
    gboolean v = g_key_file_get_boolean(kf, group, key, &e);
    if (e) {
        g_error_free(e);
        return def;
    }
    return v;
}

void nf_settings_load(void)
{
    NfSettings *s = nf_settings();
    GKeyFile *kf = g_key_file_new();
    char *path = settings_path();
    if (g_key_file_load_from_file(kf, path, G_KEY_FILE_NONE, NULL)) {
        s->width     = get_int(kf, "window", "width", s->width, 400, 10000);
        s->height    = get_int(kf, "window", "height", s->height, 300, 10000);
        s->sidebar   = get_int(kf, "window", "sidebar", s->sidebar, 80, 600);
        s->maximized = get_bool(kf, "window", "maximized", FALSE);
        s->hidden    = get_bool(kf, "view", "show-hidden", FALSE);
        s->icons     = get_bool(kf, "view", "icon-view", FALSE);
        s->sort_desc = get_bool(kf, "view", "sort-descending", FALSE);
        s->search_sub = get_bool(kf, "view", "search-subfolders", TRUE);
        s->preview   = get_bool(kf, "view", "preview", FALSE);
        s->hide_menubar   = get_bool(kf, "view", "hide-menubar", FALSE);
        s->hide_statusbar = get_bool(kf, "view", "hide-statusbar", FALSE);
        s->hide_sidebar   = get_bool(kf, "view", "hide-sidebar", FALSE);
        s->hide_toolbar   = get_bool(kf, "view", "hide-toolbar", FALSE);
        s->sb_hide_desktop = get_bool(kf, "sidebar", "hide-desktop", FALSE);
        s->sb_hide_trash   = get_bool(kf, "sidebar", "hide-trash", FALSE);
        g_free(s->wallpaper);
        s->wallpaper = g_key_file_get_string(kf, "desktop", "wallpaper", NULL);
        g_strfreev(s->recent);
        s->recent = g_key_file_get_string_list(kf, "history", "recent", NULL, NULL);
        s->trash_days = get_int(kf, "trash", "auto-empty-days", 0, 0, 3650);
        g_free(s->columns);
        s->columns = g_key_file_get_string(kf, "view", "columns", NULL);
        char *sort = g_key_file_get_string(kf, "view", "sort", NULL);
        if (sort && (!strcmp(sort, "name") || !strcmp(sort, "size") ||
                     !strcmp(sort, "type") || !strcmp(sort, "modified"))) {
            g_free(s->sort);
            s->sort = sort;
        } else {
            g_free(sort);
        }
    }
    g_free(path);
    g_key_file_free(kf);
}

gboolean nf_settings_save(void)
{
    NfSettings *s = nf_settings();
    GKeyFile *kf = g_key_file_new();
    g_key_file_set_integer(kf, "window", "width", s->width);
    g_key_file_set_integer(kf, "window", "height", s->height);
    g_key_file_set_integer(kf, "window", "sidebar", s->sidebar);
    g_key_file_set_boolean(kf, "window", "maximized", s->maximized);
    g_key_file_set_boolean(kf, "view", "show-hidden", s->hidden);
    g_key_file_set_boolean(kf, "view", "icon-view", s->icons);
    g_key_file_set_string(kf, "view", "sort", s->sort);
    g_key_file_set_boolean(kf, "view", "sort-descending", s->sort_desc);
    g_key_file_set_boolean(kf, "view", "search-subfolders", s->search_sub);
    g_key_file_set_boolean(kf, "view", "preview", s->preview);
    g_key_file_set_boolean(kf, "view", "hide-menubar", s->hide_menubar);
    g_key_file_set_boolean(kf, "view", "hide-statusbar", s->hide_statusbar);
    g_key_file_set_boolean(kf, "view", "hide-sidebar", s->hide_sidebar);
    g_key_file_set_boolean(kf, "view", "hide-toolbar", s->hide_toolbar);
    g_key_file_set_integer(kf, "trash", "auto-empty-days", s->trash_days);
    g_key_file_set_string(kf, "view", "columns", s->columns ? s->columns : "size,type,modified");
    g_key_file_set_boolean(kf, "sidebar", "hide-desktop", s->sb_hide_desktop);
    g_key_file_set_boolean(kf, "sidebar", "hide-trash", s->sb_hide_trash);
    if (s->wallpaper && *s->wallpaper)
        g_key_file_set_string(kf, "desktop", "wallpaper", s->wallpaper);
    if (s->recent)
        g_key_file_set_string_list(kf, "history", "recent", (const char *const *)s->recent, g_strv_length(s->recent));

    char *path = settings_path();
    char *dir = g_path_get_dirname(path);
    g_mkdir_with_parents(dir, 0700);
    gsize len;
    char *data = g_key_file_to_data(kf, &len, NULL);
    GError *err = NULL;
    gboolean ok = g_file_set_contents(path, data, len, &err);
    if (!ok) {  /* say it once: otherwise every window close would repeat the same complaint */
        static gboolean told;
        g_warning("settings not saved: %s", err->message);
        if (!told) {
            told = TRUE;
            char *detail = g_strdup_printf("%s\n%s", path, err->message);
            GApplication *app = g_application_get_default();
            nf_error(app && GTK_IS_APPLICATION(app) ? gtk_application_get_active_window(GTK_APPLICATION(app)) : NULL,
                     _("Settings could not be saved"), detail);
            g_free(detail);
        }
        g_error_free(err);
    }
    g_free(data);
    g_free(dir);
    g_free(path);
    g_key_file_free(kf);
    return ok;
}

/* newest first, no duplicates, at most NF_RECENT_MAX */
void nf_settings_add_recent(const char *uri)
{
    NfSettings *s = nf_settings();
    GPtrArray *a = g_ptr_array_new();
    g_ptr_array_add(a, g_strdup(uri));
    for (guint i = 0; s->recent && s->recent[i] && a->len < NF_RECENT_MAX; i++)
        if (strcmp(s->recent[i], uri))
            g_ptr_array_add(a, g_strdup(s->recent[i]));
    g_ptr_array_add(a, NULL);
    g_strfreev(s->recent);
    s->recent = (char **)g_ptr_array_free(a, FALSE);
}
