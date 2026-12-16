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

/* a line from the clipboard: a file:// URI, another URI scheme, or a plain absolute path */
static GFile *file_from_line(const char *line)
{
    if (strstr(line, "://"))
        return g_file_new_for_uri(line);
    if (g_path_is_absolute(line))
        return g_file_new_for_path(line);
    if (g_str_has_prefix(line, "~/")) {
        char *p = g_build_filename(g_get_home_dir(), line + 2, NULL);
        GFile *f = g_file_new_for_path(p);
        g_free(p);
        return f;
    }
    return NULL;
}

static GList *parse_lines(char **lines, int first)
{
    GList *files = NULL;
    for (int i = first; lines[i]; i++) {
        g_strstrip(lines[i]);
        if (!*lines[i] || lines[i][0] == '#')   /* text/uri-list allows comments */
            continue;
        GFile *f = file_from_line(lines[i]);
        if (f)
            files = g_list_append(files, f);
    }
    return files;
}

static char *clip_text(GtkClipboard *cb, const char *target)
{
    GtkSelectionData *sel = gtk_clipboard_wait_for_contents(cb, gdk_atom_intern(target, FALSE));
    if (!sel)
        return NULL;
    gint len = gtk_selection_data_get_length(sel);
    char *text = len > 0 ? g_strndup((const char *)gtk_selection_data_get_data(sel), len) : NULL;
    gtk_selection_data_free(sel);
    return text;
}

/* GNOME format first (it knows cut vs copy), then text/uri-list from other file managers,
 * then plain text holding paths or URIs, which always means copy. */
void nf_clipboard_paste(GtkWindow *parent, GFile *dest)
{
    GtkClipboard *cb = gtk_clipboard_get(GDK_SELECTION_CLIPBOARD);
    gboolean cut = FALSE;
    GList *files = NULL;

    static const char *kinds[] = { GNOME_TARGET, "text/uri-list", "x-special/KDE-copied-files", "UTF8_STRING", "text/plain" };
    for (guint k = 0; k < G_N_ELEMENTS(kinds) && !files; k++) {
        char *text = clip_text(cb, kinds[k]);
        if (!text)
            continue;
        char **lines = g_strsplit(text, "\n", -1);
        g_free(text);
        if (k == 0 && lines[0] && (g_str_equal(g_strstrip(lines[0]), "cut") || g_str_equal(lines[0], "copy"))) {
            cut = g_str_equal(lines[0], "cut");
            files = parse_lines(lines, 1);
        } else {
            files = parse_lines(lines, 0);
        }
        g_strfreev(lines);
    }
    if (!files)
        return;
    nf_ops_start(parent, cut ? NF_MOVE : NF_COPY, files, dest);
    if (cut)
        gtk_clipboard_clear(cb);
    g_list_free_full(files, g_object_unref);
}
