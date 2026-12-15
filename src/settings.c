/* View settings that survive a restart. Plain INI file, written atomically. */
#include "nema-files.h"

static NfSettings S = { 960, 600, 190, FALSE, FALSE, FALSE, FALSE, NULL };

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

void nf_settings_save(void)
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

    char *path = settings_path();
    char *dir = g_path_get_dirname(path);
    g_mkdir_with_parents(dir, 0700);
    gsize len;
    char *data = g_key_file_to_data(kf, &len, NULL);
    g_file_set_contents(path, data, len, NULL);
    g_free(data);
    g_free(dir);
    g_free(path);
    g_key_file_free(kf);
}
