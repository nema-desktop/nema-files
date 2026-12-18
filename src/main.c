#include "nema-files.h"
#include <locale.h>

#ifndef LOCALEDIR
#define LOCALEDIR "/usr/share/locale"
#endif

/* Arabic, Hebrew, Persian and Urdu read right to left. GTK normally knows this from its own
 * translations; this makes sure of it when they are missing. */
static gboolean language_is_rtl(void)
{
    const char *const *names = g_get_language_names();
    for (; *names; names++) {
        if (!strcmp(*names, "C") || !strcmp(*names, "POSIX"))
            continue;
        return g_str_has_prefix(*names, "ar") || g_str_has_prefix(*names, "he") ||
               g_str_has_prefix(*names, "fa") || g_str_has_prefix(*names, "ur");
    }
    return FALSE;
}

static gboolean desktop_mode;

static void on_activate(GtkApplication *app)
{
    if (desktop_mode) {
        static gboolean made;       /* one desktop is enough, whatever happens on a second start */
        if (!made)
            nf_desktop_new(app);
        made = TRUE;
        return;
    }
    GFile *home = g_file_new_for_path(g_get_home_dir());
    nf_window_new(app, home);
    g_object_unref(home);
}

static void on_open(GtkApplication *app, GFile **files, int n, const char *hint)
{
    (void)hint;
    for (int i = 0; i < n; i++)
        nf_window_new(app, files[i]);
}

int main(int argc, char **argv)
{
    setlocale(LC_ALL, "");
    const char *dir = g_getenv("NEMA_FILES_LOCALEDIR");   /* for trying a translation before installing it */
    bindtextdomain("nema-files", dir ? dir : LOCALEDIR);
    bind_textdomain_codeset("nema-files", "UTF-8");
    textdomain("nema-files");

    gtk_init(NULL, NULL);
    if (language_is_rtl())
        gtk_widget_set_default_direction(GTK_TEXT_DIR_RTL);
    nf_settings_load();

    /* nema-files --desktop: show the icons of ~/Desktop. A separate program instance, so that it can run
     * next to normal windows; start it from the session (see nema-files-desktop.desktop). */
    for (int i = 1; i < argc; i++)
        if (!strcmp(argv[i], "--desktop")) {
            desktop_mode = TRUE;
            memmove(&argv[i], &argv[i + 1], (argc - i) * sizeof(char *));
            argc--;
            break;
        }

    GtkApplication *app = gtk_application_new(desktop_mode ? "org.helwan.NemaFiles.Desktop" : "org.helwan.NemaFiles",
                                              G_APPLICATION_HANDLES_OPEN);
    g_signal_connect(app, "activate", G_CALLBACK(on_activate), NULL);
    g_signal_connect(app, "open", G_CALLBACK(on_open), NULL);
    if (!desktop_mode)
        nf_trash_autoclean();      /* Edit > Auto-Empty Trash: items older than N days go */
    int status = g_application_run(G_APPLICATION(app), argc, argv);
    g_object_unref(app);
    return status;
}
