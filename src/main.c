#include "nema-files.h"

static void on_activate(GtkApplication *app)
{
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
    GtkApplication *app = gtk_application_new("org.helwan.NemaFiles", G_APPLICATION_HANDLES_OPEN);
    g_signal_connect(app, "activate", G_CALLBACK(on_activate), NULL);
    g_signal_connect(app, "open", G_CALLBACK(on_open), NULL);
    int status = g_application_run(G_APPLICATION(app), argc, argv);
    g_object_unref(app);
    return status;
}
