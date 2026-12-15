/* Uses the x-special/gnome-copied-files format shared by GTK file managers. */
#include "nema-files.h"

#define GNOME_TARGET "x-special/gnome-copied-files"

typedef struct { char **uris; gboolean cut; } Clip;

static void clip_get(GtkClipboard *cb, GtkSelectionData *sel, guint info, gpointer data)
{
    (void)cb;
    Clip *c = data;
    if (info == 1) {
        gtk_selection_data_set_uris(sel, c->uris);
        return;
    }
    char *joined = g_strjoinv("\n", c->uris);
    if (info == 0) {
        char *text = g_strconcat(c->cut ? "cut" : "copy", "\n", joined, NULL);
        gtk_selection_data_set(sel, gtk_selection_data_get_target(sel), 8, (const guchar *)text, strlen(text));
        g_free(text);
    } else {
        gtk_selection_data_set_text(sel, joined, -1);
    }
    g_free(joined);
}

static void clip_clear(GtkClipboard *cb, gpointer data)
{
    (void)cb;
    Clip *c = data;
    g_strfreev(c->uris);
    g_free(c);
}

void nf_clipboard_set(GList *files, gboolean cut)
{
    if (!files)
        return;
    static const GtkTargetEntry targets[] = {
        { GNOME_TARGET, 0, 0 }, { "text/uri-list", 0, 1 }, { "UTF8_STRING", 0, 2 },
    };
    Clip *c = g_new0(Clip, 1);
    c->cut = cut;
    c->uris = g_new0(char *, g_list_length(files) + 1);
    int i = 0;
    for (GList *l = files; l; l = l->next)
        c->uris[i++] = g_file_get_uri(l->data);
    GtkClipboard *cb = gtk_clipboard_get(GDK_SELECTION_CLIPBOARD);
    if (!gtk_clipboard_set_with_data(cb, targets, G_N_ELEMENTS(targets), clip_get, clip_clear, c))
        clip_clear(cb, c);
}

void nf_clipboard_paste(GtkWindow *parent, GFile *dest)
{
    GtkClipboard *cb = gtk_clipboard_get(GDK_SELECTION_CLIPBOARD);
    GtkSelectionData *sel = gtk_clipboard_wait_for_contents(cb, gdk_atom_intern_static_string(GNOME_TARGET));
    if (!sel)
        return;
    char *text = g_strndup((const char *)gtk_selection_data_get_data(sel),
                           MAX(gtk_selection_data_get_length(sel), 0));
    gtk_selection_data_free(sel);

    char **lines = g_strsplit(text, "\n", -1);
    g_free(text);
    if (lines[0]) {
        gboolean cut = g_str_equal(lines[0], "cut");
        GList *files = NULL;
        for (int i = 1; lines[i]; i++)
            if (*g_strstrip(lines[i]))
                files = g_list_append(files, g_file_new_for_uri(lines[i]));
        nf_ops_start(parent, cut ? NF_MOVE : NF_COPY, files, dest);
        if (cut && files)
            gtk_clipboard_clear(cb);
        g_list_free_full(files, g_object_unref);
    }
    g_strfreev(lines);
}
