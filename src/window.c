#include "nema-files.h"

typedef struct {
    GtkWidget *window, *notebook, *places, *paned, *path, *status, *search_bar, *search, *subdirs;
    GtkWidget *back, *forward, *up, *icons_btn, *undo_item, *redo_item, *hidden_item, *icons_item, *preview_item;
    GtkWidget *preview, *ppaned;
    guint      preview_timer;
    GtkWidget *recent_item, *sbdesktop_item, *sbtrash_item;
    char      *last_uri;
    gboolean   hidden, icons, maximized, show_preview;
    gboolean   desktop;     /* this is the desktop, not a file manager window */
    int        width, height, sidebar;
} Win;

static Win *win_of(GtkWidget *w)
{
    return g_object_get_data(G_OBJECT(gtk_widget_get_toplevel(w)), "nf-win");
}

static NfView *view_at(Win *w, int page)
{
    GtkWidget *child = gtk_notebook_get_nth_page(GTK_NOTEBOOK(w->notebook), page);
    return child ? g_object_get_data(G_OBJECT(child), "nf-view") : NULL;
}

static NfView *current(Win *w)
{
    return view_at(w, gtk_notebook_get_current_page(GTK_NOTEBOOK(w->notebook)));
}

void nf_error(GtkWindow *parent, const char *title, const char *detail)
{
    GtkWidget *d = gtk_message_dialog_new(parent, GTK_DIALOG_MODAL, GTK_MESSAGE_ERROR, GTK_BUTTONS_CLOSE, "%s", title);
    gtk_message_dialog_format_secondary_text(GTK_MESSAGE_DIALOG(d), "%s", detail);
    g_signal_connect(d, "response", G_CALLBACK(gtk_widget_destroy), NULL);
    gtk_widget_show(d);
}

static char *title_for(GFile *dir)
{
    if (g_file_has_uri_scheme(dir, "trash"))
        return g_strdup(_("Trash"));
    char *base = g_file_get_basename(dir);
    char *nice = g_filename_display_name(base);
    g_free(base);
    return nice;
}

static gboolean preview_now(gpointer data)
{
    Win *w = data;
    w->preview_timer = 0;
    NfView *v = current(w);
    if (!w->show_preview || !v)
        return G_SOURCE_REMOVE;
    GList *sel = nf_view_selected(v);
    nf_preview_show(w->preview, sel && !sel->next ? sel->data : NULL);
    g_list_free_full(sel, g_object_unref);
    return G_SOURCE_REMOVE;
}

/* selection changes come in bursts (arrow keys held down): wait a moment */
static void preview_later(Win *w)
{
    if (!w->show_preview)
        return;
    if (w->preview_timer)
        g_source_remove(w->preview_timer);
    w->preview_timer = g_timeout_add(150, preview_now, w);
}

static void refresh(Win *w)
{
    NfView *v = current(w);
    if (!v)
        return;
    GFile *dir = nf_view_dir(v);
    char *path = g_file_get_parse_name(dir);
    if (!gtk_widget_has_focus(w->path))
        gtk_entry_set_text(GTK_ENTRY(w->path), path);
    g_free(path);
    char *title = title_for(dir);
    gtk_window_set_title(GTK_WINDOW(w->window), title);
    g_free(title);
    gtk_label_set_text(GTK_LABEL(w->status), nf_view_status(v));
    gtk_widget_set_sensitive(w->back, nf_view_can_back(v));
    gtk_widget_set_sensitive(w->forward, nf_view_can_forward(v));
    GFile *up = g_file_get_parent(dir);
    gtk_widget_set_sensitive(w->up, up != NULL);
    g_clear_object(&up);
    gtk_places_sidebar_set_location(GTK_PLACES_SIDEBAR(w->places), dir);
    preview_later(w);
    char *uri = g_file_get_uri(dir);
    if (!w->desktop && g_strcmp0(uri, w->last_uri) && !g_file_has_uri_scheme(dir, "trash")) {   /* a new place */
        nf_settings_add_recent(uri);
        g_free(w->last_uri);
        w->last_uri = uri;
    } else {
        g_free(uri);
    }
}

static void on_view_changed(NfView *v, gpointer data)
{
    Win *w = data;
    GtkWidget *label = g_object_get_data(G_OBJECT(nf_view_widget(v)), "nf-label");
    if (label) {
        char *title = title_for(nf_view_dir(v));
        gtk_label_set_text(GTK_LABEL(label), title);
        g_free(title);
    }
    if (v == current(w))
        refresh(w);
}

static void close_tab(Win *w, GtkWidget *page)
{
    g_object_ref(page);
    gtk_notebook_remove_page(GTK_NOTEBOOK(w->notebook), gtk_notebook_page_num(GTK_NOTEBOOK(w->notebook), page));
    gtk_widget_destroy(page);
    g_object_unref(page);
    if (gtk_notebook_get_n_pages(GTK_NOTEBOOK(w->notebook)) == 0)
        gtk_widget_destroy(w->window);
    else
        gtk_notebook_set_show_tabs(GTK_NOTEBOOK(w->notebook),
                                   gtk_notebook_get_n_pages(GTK_NOTEBOOK(w->notebook)) > 1);
}

static void on_tab_close(GtkButton *b, GtkWidget *page)
{
    close_tab(win_of(GTK_WIDGET(b)), page);
}

static void add_tab(Win *w, GFile *dir)
{
    NfView *v = nf_view_new(dir, on_view_changed, w);
    GtkWidget *page = nf_view_widget(v);
    g_object_set_data(G_OBJECT(page), "nf-view", v);
    nf_view_set_hidden(v, w->hidden);
    nf_view_set_icons(v, w->icons);
    if (w->desktop)
        nf_view_set_desktop(v);

    char *title = title_for(dir);
    GtkWidget *box = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 4);
    GtkWidget *label = gtk_label_new(title);
    GtkWidget *close = gtk_button_new_from_icon_name("window-close-symbolic", GTK_ICON_SIZE_MENU);
    gtk_button_set_relief(GTK_BUTTON(close), GTK_RELIEF_NONE);
    gtk_box_pack_start(GTK_BOX(box), label, TRUE, TRUE, 0);
    gtk_box_pack_start(GTK_BOX(box), close, FALSE, FALSE, 0);
    gtk_widget_show_all(box);
    g_free(title);
    g_object_set_data(G_OBJECT(page), "nf-label", label);
    g_signal_connect(close, "clicked", G_CALLBACK(on_tab_close), page);

    int n = gtk_notebook_append_page(GTK_NOTEBOOK(w->notebook), page, box);
    gtk_notebook_set_tab_reorderable(GTK_NOTEBOOK(w->notebook), page, TRUE);
    gtk_notebook_set_show_tabs(GTK_NOTEBOOK(w->notebook), n > 0 && !w->desktop);
    gtk_notebook_set_current_page(GTK_NOTEBOOK(w->notebook), n);
    nf_view_focus(v);
    refresh(w);
}

void nf_window_open_tab(GtkWidget *from, GFile *dir)
{
    add_tab(win_of(from), dir);
}

/* ---- name dialog ---- */
static char *ask_name(Win *w, const char *title, const char *initial)
{
    GtkWidget *d = gtk_dialog_new_with_buttons(title, GTK_WINDOW(w->window), GTK_DIALOG_MODAL,
                       _("_Cancel"), GTK_RESPONSE_CANCEL, _("_OK"), GTK_RESPONSE_OK, NULL);
    GtkWidget *entry = gtk_entry_new();
    gtk_entry_set_text(GTK_ENTRY(entry), initial);
    gtk_entry_set_activates_default(GTK_ENTRY(entry), TRUE);
    gtk_entry_set_width_chars(GTK_ENTRY(entry), 36);
    GtkWidget *box = gtk_dialog_get_content_area(GTK_DIALOG(d));
    gtk_container_set_border_width(GTK_CONTAINER(box), 10);
    gtk_box_pack_start(GTK_BOX(box), entry, FALSE, FALSE, 6);
    gtk_dialog_set_default_response(GTK_DIALOG(d), GTK_RESPONSE_OK);
    gtk_widget_show_all(d);
    char *name = NULL;
    if (gtk_dialog_run(GTK_DIALOG(d)) == GTK_RESPONSE_OK) {
        const char *t = gtk_entry_get_text(GTK_ENTRY(entry));
        if (*t && !strchr(t, '/') && strcmp(t, ".") && strcmp(t, ".."))
            name = g_strdup(t);
        else if (*t)
            nf_error(GTK_WINDOW(w->window), _("Invalid name"), _("A name cannot contain “/” or be “.” or “..”."));
    }
    gtk_widget_destroy(d);
    return name;
}

static void create_item(Win *w, gboolean folder)
{
    char *name = ask_name(w, folder ? _("New folder") : _("New file"), folder ? _("New folder") : _("New file.txt"));
    if (!name)
        return;
    GFile *f = g_file_get_child(nf_view_dir(current(w)), name);
    GError *error = NULL;
    gboolean ok;
    if (folder) {
        ok = g_file_make_directory(f, NULL, &error);
    } else {
        GFileOutputStream *s = g_file_create(f, G_FILE_CREATE_NONE, NULL, &error);
        ok = s != NULL;
        g_clear_object(&s);
    }
    if (ok)
        nf_undo_push_created(f);
    else
        nf_error(GTK_WINDOW(w->window), _("Cannot create it"), error->message);
    g_clear_error(&error);
    g_object_unref(f);
    g_free(name);
}

static void rename_selected(Win *w)
{
    GList *sel = nf_view_selected(current(w));
    if (sel && sel->next && !g_file_has_uri_scheme(sel->data, "trash")) {
        nf_batch_rename(GTK_WINDOW(w->window), sel);
    } else if (sel && !sel->next && !g_file_has_uri_scheme(sel->data, "trash")) {
        char *base = g_file_get_basename(sel->data);
        char *shown = g_filename_display_name(base);
        char *name = ask_name(w, _("Rename"), shown);
        if (name && strcmp(name, shown)) {
            GError *error = NULL;
            GFile *renamed = g_file_set_display_name(sel->data, name, NULL, &error);
            if (renamed)
                nf_undo_push_rename(renamed, sel->data);
            else
                nf_error(GTK_WINDOW(w->window), _("Cannot rename"), error->message);
            g_clear_object(&renamed);
            g_clear_error(&error);
        }
        g_free(name);
        g_free(shown);
        g_free(base);
    }
    g_list_free_full(sel, g_object_unref);
}

static void remove_selected(Win *w, gboolean permanent)
{
    GList *sel = nf_view_selected(current(w));
    if (!sel)
        return;
    if (g_file_has_uri_scheme(sel->data, "trash"))
        permanent = TRUE;
    if (permanent) {
        guint n = g_list_length(sel);
        GtkWidget *d = gtk_message_dialog_new(GTK_WINDOW(w->window), GTK_DIALOG_MODAL, GTK_MESSAGE_WARNING,
                           GTK_BUTTONS_NONE, ngettext("Permanently delete %u item?", "Permanently delete %u items?", n), n);
        gtk_message_dialog_format_secondary_text(GTK_MESSAGE_DIALOG(d), "%s", _("This cannot be undone."));
        gtk_dialog_add_buttons(GTK_DIALOG(d), _("_Cancel"), GTK_RESPONSE_CANCEL, _("_Delete"), GTK_RESPONSE_OK, NULL);
        gtk_dialog_set_default_response(GTK_DIALOG(d), GTK_RESPONSE_CANCEL);
        int r = gtk_dialog_run(GTK_DIALOG(d));
        gtk_widget_destroy(d);
        if (r != GTK_RESPONSE_OK) {
            g_list_free_full(sel, g_object_unref);
            return;
        }
    }
    nf_ops_start(GTK_WINDOW(w->window), permanent ? NF_DELETE : NF_TRASH, sel, NULL);
    g_list_free_full(sel, g_object_unref);
}

static gboolean is_dir(GFile *f)
{
    return g_file_query_file_type(f, G_FILE_QUERY_INFO_NONE, NULL) == G_FILE_TYPE_DIRECTORY;
}

/* the single selected folder, or NULL. Free with g_object_unref. */
static GFile *selected_dir(Win *w)
{
    GList *sel = nf_view_selected(current(w));
    GFile *r = sel && !sel->next && is_dir(sel->data) ? g_object_ref(sel->data) : NULL;
    g_list_free_full(sel, g_object_unref);
    return r;
}

static void open_terminal(Win *w)
{
    GFile *target = selected_dir(w);       /* a folder is selected: open the terminal inside it */
    char *dir = g_file_get_path(target ? target : nf_view_dir(current(w)));
    g_clear_object(&target);
    if (!dir)
        return;
    static const char *terms[] = { "hel-terminal", "x-terminal-emulator", "xfce4-terminal",
                                   "gnome-terminal", "konsole", "alacritty", "xterm" };
    for (guint i = 0; i < G_N_ELEMENTS(terms); i++) {
        char *bin = g_find_program_in_path(terms[i]);
        if (!bin)
            continue;
        char *argv[] = { bin, NULL };
        GError *error = NULL;
        if (!g_spawn_async(dir, argv, NULL, G_SPAWN_DEFAULT, NULL, NULL, NULL, &error))
            nf_error(GTK_WINDOW(w->window), _("Cannot open a terminal"), error->message);
        g_clear_error(&error);
        g_free(bin);
        break;
    }
    g_free(dir);
}

/* ---- open with ---- */
static char *content_type_of(GFile *f)
{
    GFileInfo *i = g_file_query_info(f, G_FILE_ATTRIBUTE_STANDARD_CONTENT_TYPE, G_FILE_QUERY_INFO_NONE, NULL, NULL);
    char *ct = i && g_file_info_get_content_type(i) ? g_strdup(g_file_info_get_content_type(i)) : NULL;
    g_clear_object(&i);
    return ct ? ct : g_strdup("application/octet-stream");
}

static void launch_with(Win *w, GAppInfo *app, GList *files)
{
    GdkAppLaunchContext *ctx = gdk_display_get_app_launch_context(gtk_widget_get_display(w->window));
    GError *error = NULL;
    if (!g_app_info_launch(app, files, G_APP_LAUNCH_CONTEXT(ctx), &error))
        nf_error(GTK_WINDOW(w->window), _("Cannot open the file"), error->message);
    g_clear_error(&error);
    g_object_unref(ctx);
}

static void open_with_other(Win *w)
{
    GList *sel = nf_view_selected(current(w));
    if (!sel)
        return;
    char *ct = content_type_of(sel->data);
    GtkWidget *d = gtk_app_chooser_dialog_new_for_content_type(GTK_WINDOW(w->window), GTK_DIALOG_MODAL, ct);
    GtkWidget *always = gtk_check_button_new_with_label(_("Always use this application for this type of file"));
    gtk_box_pack_end(GTK_BOX(gtk_dialog_get_content_area(GTK_DIALOG(d))), always, FALSE, FALSE, 6);
    gtk_widget_show(always);
    if (gtk_dialog_run(GTK_DIALOG(d)) == GTK_RESPONSE_OK) {
        GAppInfo *app = gtk_app_chooser_get_app_info(GTK_APP_CHOOSER(d));
        if (app) {
            if (gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(always))) {
                GError *error = NULL;
                if (!g_app_info_set_as_default_for_type(app, ct, &error))
                    nf_error(GTK_WINDOW(w->window), _("Cannot set the default application"), error->message);
                g_clear_error(&error);
            }
            launch_with(w, app, sel);
            g_object_unref(app);
        }
    }
    gtk_widget_destroy(d);
    g_free(ct);
    g_list_free_full(sel, g_object_unref);
}

static void on_open_with(GtkWidget *item, gpointer data)
{
    (void)data;
    GtkWidget *menu = gtk_widget_get_parent(item);
    Win *w = win_of(g_object_get_data(G_OBJECT(menu), "nf-window"));
    GAppInfo *app = g_object_get_data(G_OBJECT(item), "nf-app");
    GList *sel = nf_view_selected(current(w));
    if (sel && app)
        launch_with(w, app, sel);
    g_list_free_full(sel, g_object_unref);
}

/* ---- bookmarks: the same file GTK and other file managers use ---- */
static void add_bookmark(Win *w, GFile *dir)
{
    char *uri = g_file_get_uri(dir);
    char *path = g_build_filename(g_get_user_config_dir(), "gtk-3.0", "bookmarks", NULL);
    char *text = NULL;
    g_file_get_contents(path, &text, NULL, NULL);
    gboolean have = FALSE;
    char **lines = g_strsplit(text ? text : "", "\n", -1);
    for (int i = 0; lines[i]; i++) {
        size_t n = strlen(uri);
        if (!strncmp(lines[i], uri, n) && (lines[i][n] == 0 || lines[i][n] == ' '))
            have = TRUE;
    }
    g_strfreev(lines);
    if (!have) {
        char *dirpath = g_path_get_dirname(path);
        g_mkdir_with_parents(dirpath, 0700);
        g_free(dirpath);
        char *base = g_file_get_basename(dir);
        char *name = g_filename_display_name(base);
        char *fresh = g_strdup_printf("%s%s%s %s\n", text ? text : "", text && *text && !g_str_has_suffix(text, "\n") ? "\n" : "", uri, name);
        GError *error = NULL;
        if (!g_file_set_contents(path, fresh, -1, &error)) {
            nf_error(GTK_WINDOW(w->window), _("Cannot add the bookmark"), error->message);
            g_clear_error(&error);
        }
        g_free(fresh); g_free(name); g_free(base);
    }
    g_free(text); g_free(path); g_free(uri);
}

static void copy_paths(Win *w)
{
    GList *sel = nf_view_selected(current(w));
    GString *s = g_string_new(NULL);
    for (GList *l = sel; l; l = l->next) {
        char *p = g_file_is_native(l->data) ? g_file_get_path(l->data) : g_file_get_uri(l->data);
        g_string_append_printf(s, "%s%s", s->len ? "\n" : "", p);
        g_free(p);
    }
    if (s->len)
        gtk_clipboard_set_text(gtk_clipboard_get(GDK_SELECTION_CLIPBOARD), s->str, -1);
    g_string_free(s, TRUE);
    g_list_free_full(sel, g_object_unref);
}

static void make_links(Win *w)
{
    GList *sel = nf_view_selected(current(w));
    GFile *dir = nf_view_dir(current(w));
    for (GList *l = sel; l; l = l->next) {
        char *target = g_file_get_path(l->data);
        char *base = g_file_get_basename(l->data);
        char *name = g_strdup_printf(_("Link to %s"), base);
        GFile *link = g_file_get_child(dir, name);
        for (int i = 2; g_file_query_exists(link, NULL); i++) {
            char *n2 = g_strdup_printf(_("Link to %s (%d)"), base, i);
            g_object_unref(link);
            link = g_file_get_child(dir, n2);
            g_free(n2);
        }
        GError *error = NULL;
        if (target && g_file_make_symbolic_link(link, target, NULL, &error))
            nf_undo_push_created(link);
        else
            nf_error(GTK_WINDOW(w->window), _("Cannot make a link"), error ? error->message : _("Only files on this computer can be linked."));
        g_clear_error(&error);
        g_free(target); g_free(base); g_free(name);
        g_object_unref(link);
    }
    g_list_free_full(sel, g_object_unref);
}

static void empty_trash(Win *w)
{
    GFile *trash = g_file_new_for_uri("trash:///");
    GList *all = NULL;
    GFileEnumerator *en = g_file_enumerate_children(trash, "standard::name", G_FILE_QUERY_INFO_NOFOLLOW_SYMLINKS, NULL, NULL);
    while (en) {
        GFileInfo *info = NULL;
        GFile *child = NULL;
        if (!g_file_enumerator_iterate(en, &info, &child, NULL, NULL) || !info)
            break;
        all = g_list_prepend(all, g_object_ref(child));
    }
    g_clear_object(&en);
    if (all) {
        GtkWidget *d = gtk_message_dialog_new(GTK_WINDOW(w->window), GTK_DIALOG_MODAL, GTK_MESSAGE_WARNING, GTK_BUTTONS_NONE,
                                              "%s", _("Empty the trash?"));
        gtk_message_dialog_format_secondary_text(GTK_MESSAGE_DIALOG(d), "%s", _("All items in the trash will be deleted for good."));
        gtk_dialog_add_buttons(GTK_DIALOG(d), _("_Cancel"), GTK_RESPONSE_CANCEL, _("_Empty trash"), GTK_RESPONSE_OK, NULL);
        gtk_dialog_set_default_response(GTK_DIALOG(d), GTK_RESPONSE_CANCEL);
        int r = gtk_dialog_run(GTK_DIALOG(d));
        gtk_widget_destroy(d);
        if (r == GTK_RESPONSE_OK)
            nf_ops_start(GTK_WINDOW(w->window), NF_DELETE, all, NULL);
    }
    g_list_free_full(all, g_object_unref);
    g_object_unref(trash);
}

/* the folders a "open in new tab / window" applies to: the selected folders, or this one */
static GList *target_dirs(Win *w)
{
    GList *sel = nf_view_selected(current(w)), *out = NULL;
    for (GList *l = sel; l; l = l->next)
        if (is_dir(l->data))
            out = g_list_append(out, g_object_ref(l->data));
    g_list_free_full(sel, g_object_unref);
    if (!out)
        out = g_list_append(NULL, g_object_ref(nf_view_dir(current(w))));
    return out;
}

/* ---- shortcuts: defaults below, overridden by ~/.config/nema-files/shortcuts.ini ---- */
typedef struct { guint mods, key; char *cmd; gboolean files_only; } Shortcut;
static GArray *shortcuts;

static char *shortcuts_path(void)
{
    return g_build_filename(g_get_user_config_dir(), "nema-files", "shortcuts.ini", NULL);
}

static const struct { const char *cmd, *accel; gboolean files_only; } default_keys[] = {
    { "back", "<Alt>Left", FALSE }, { "forward", "<Alt>Right", FALSE }, { "up", "<Alt>Up", FALSE },
    { "home", "<Alt>Home", FALSE }, { "properties", "<Alt>Return", TRUE }, { "tab", "<Control>t", FALSE },
    { "window", "<Control>n", FALSE }, { "close", "<Control>w", FALSE }, { "hidden", "<Control>h", FALSE },
    { "location", "<Control>l", FALSE }, { "search", "<Control>f", FALSE }, { "copy", "<Control>c", TRUE },
    { "cut", "<Control>x", TRUE }, { "paste", "<Control>v", TRUE }, { "selectall", "<Control>a", TRUE },
    { "undo", "<Control>z", TRUE }, { "redo", "<Control>y", TRUE }, { "redo", "<Control><Shift>z", TRUE }, { "newfolder", "<Control><Shift>n", FALSE },
    { "reload", "F5", FALSE }, { "rename", "F2", TRUE }, { "terminal", "F4", FALSE }, { "preview", "F3", FALSE },
    { "trash", "Delete", TRUE }, { "delete", "<Shift>Delete", TRUE }, { "up", "BackSpace", TRUE },
    { "compress", "", FALSE }, { "bookmark", "<Control>d", FALSE }, { "copypath", "<Control><Shift>c", TRUE },
    { "connect", "<Control>k", FALSE }, { "network", "", FALSE },
};

static void add_shortcut(const char *cmd, const char *accel, gboolean files_only)
{
    guint key = 0;
    GdkModifierType mods = 0;
    gtk_accelerator_parse(accel, &key, &mods);
    if (!key)
        return;
    Shortcut sc = { mods & (GDK_CONTROL_MASK | GDK_SHIFT_MASK | GDK_MOD1_MASK), gdk_keyval_to_lower(key), g_strdup(cmd), files_only };
    g_array_append_val(shortcuts, sc);
}

static void load_shortcuts(void)
{
    if (shortcuts)
        return;
    shortcuts = g_array_new(FALSE, FALSE, sizeof(Shortcut));
    GKeyFile *kf = g_key_file_new();
    char *path = shortcuts_path();
    gboolean have = g_key_file_load_from_file(kf, path, G_KEY_FILE_NONE, NULL);
    for (guint i = 0; i < G_N_ELEMENTS(default_keys); i++) {
        /* a line in the file replaces every default key of that command; an empty value disables it */
        char *custom = have ? g_key_file_get_string(kf, "shortcuts", default_keys[i].cmd, NULL) : NULL;
        if (!custom)
            add_shortcut(default_keys[i].cmd, default_keys[i].accel, default_keys[i].files_only);
        g_free(custom);
    }
    if (have) {
        char **names = g_key_file_get_keys(kf, "shortcuts", NULL, NULL);
        for (int i = 0; names && names[i]; i++) {
            char *accel = g_key_file_get_string(kf, "shortcuts", names[i], NULL);
            gboolean files_only = FALSE;
            for (guint k = 0; k < G_N_ELEMENTS(default_keys); k++)
                if (!strcmp(default_keys[k].cmd, names[i]))
                    files_only = default_keys[k].files_only;
            if (accel && *accel)
                for (char **parts = g_strsplit(accel, ",", -1), **p = parts; *p; p++) {
                    add_shortcut(names[i], g_strstrip(*p), files_only);
                    if (!p[1]) { g_strfreev(parts); break; }
                }
            g_free(accel);
        }
        g_strfreev(names);
    }
    g_free(path);
    g_key_file_free(kf);
}

static void edit_shortcuts(Win *w)
{
    char *path = shortcuts_path();
    if (!g_file_test(path, G_FILE_TEST_EXISTS)) {
        GString *t = g_string_new(_("# Nema Files shortcuts. Restart the program after changing this file.\n"
            "# One line per command: command=accelerator. Several keys: separate with commas.\n"
            "# An empty value turns a command's shortcut off. Examples of accelerators: <Control>d, <Alt>F4, F9\n"
            "# Commands that have no key by default can be given one here: compress, network, extract, copypath...\n\n[shortcuts]\n"));
        for (guint i = 0; i < G_N_ELEMENTS(default_keys); i++)
            if (*default_keys[i].accel)
                g_string_append_printf(t, "#%s=%s\n", default_keys[i].cmd, default_keys[i].accel);
        char *dir = g_path_get_dirname(path);
        g_mkdir_with_parents(dir, 0700);
        g_free(dir);
        g_file_set_contents(path, t->str, -1, NULL);
        g_string_free(t, TRUE);
    }
    GFile *f = g_file_new_for_path(path);
    char *uri = g_file_get_uri(f);
    GError *error = NULL;
    if (!g_app_info_launch_default_for_uri(uri, NULL, &error)) {
        nf_error(GTK_WINDOW(w->window), _("Cannot open the shortcuts file"), error->message);
        g_clear_error(&error);
    }
    g_free(uri);
    g_object_unref(f);
    g_free(path);
}

static void apply_sidebar(Win *w)
{
    GtkPlacesSidebar *ps = GTK_PLACES_SIDEBAR(w->places);
    gtk_places_sidebar_set_show_desktop(ps, !nf_settings()->sb_hide_desktop);
    gtk_places_sidebar_set_show_trash(ps, !nf_settings()->sb_hide_trash);
}

/* ---- every command goes through here (menus, buttons, keys) ---- */
static void run(Win *w, const char *cmd)
{
    NfView *v = current(w);
    if (!v)
        return;
    if (w->desktop) {          /* the desktop shows one folder: no navigating, tabs, search or preview */
        static const char *blocked[] = { "back", "forward", "up", "home", "location", "search", "tab", "preview",
                                         "network", "connect", "iconview" };
        for (guint i = 0; i < G_N_ELEMENTS(blocked); i++)
            if (!strcmp(cmd, blocked[i]))
                return;
    }
    GFile *dir = nf_view_dir(v);
    gboolean in_trash = g_file_has_uri_scheme(dir, "trash");

    if (!strcmp(cmd, "back"))           nf_view_back(v);
    else if (!strcmp(cmd, "forward"))   nf_view_forward(v);
    else if (!strcmp(cmd, "up"))        nf_view_up(v);
    else if (!strcmp(cmd, "reload"))    nf_view_reload(v);
    else if (!strcmp(cmd, "home")) {
        GFile *h = g_file_new_for_path(g_get_home_dir());
        nf_view_go(v, h);
        g_object_unref(h);
    }
    else if (!strcmp(cmd, "tab"))       add_tab(w, dir);
    else if (!strcmp(cmd, "window"))    nf_window_new(gtk_window_get_application(GTK_WINDOW(w->window)), dir);
    else if (!strcmp(cmd, "close") && w->desktop) { /* the desktop stays */ }
    else if (!strcmp(cmd, "close"))     close_tab(w, nf_view_widget(v));
    else if (!strcmp(cmd, "open"))      nf_view_open_selected(v);
    else if (!strcmp(cmd, "openwithother")) open_with_other(w);
    else if (!strcmp(cmd, "selectall")) nf_view_select_all(v);
    else if (!strcmp(cmd, "undo"))      nf_ops_undo(GTK_WINDOW(w->window));
    else if (!strcmp(cmd, "redo"))      nf_ops_redo(GTK_WINDOW(w->window));
    else if (!strcmp(cmd, "copy") || !strcmp(cmd, "cut")) {
        GList *sel = nf_view_selected(v);
        nf_clipboard_set(sel, cmd[1] == 'u');
        g_list_free_full(sel, g_object_unref);
    }
    else if (!strcmp(cmd, "paste"))     { if (!in_trash) nf_clipboard_paste(GTK_WINDOW(w->window), dir); }
    else if (!strcmp(cmd, "newfolder")) { if (!in_trash) create_item(w, TRUE); }
    else if (!strcmp(cmd, "newfile"))   { if (!in_trash) create_item(w, FALSE); }
    else if (!strcmp(cmd, "rename"))    rename_selected(w);
    else if (!strcmp(cmd, "trash"))     remove_selected(w, FALSE);
    else if (!strcmp(cmd, "delete"))    remove_selected(w, TRUE);
    else if (!strcmp(cmd, "restore")) {
        GList *sel = nf_view_selected(v);
        nf_ops_start(GTK_WINDOW(w->window), NF_RESTORE, sel, NULL);
        g_list_free_full(sel, g_object_unref);
    }
    else if (!strcmp(cmd, "terminal"))  open_terminal(w);
    else if (!strcmp(cmd, "properties")) {
        GList *sel = nf_view_selected(v);
        nf_properties(GTK_WINDOW(w->window), sel ? sel->data : dir);
        g_list_free_full(sel, g_object_unref);
    }
    else if (!strcmp(cmd, "hidden")) {
        w->hidden = !w->hidden;
        nf_settings()->hidden = w->hidden;
        nf_settings_save();
        for (int i = 0; view_at(w, i); i++)
            nf_view_set_hidden(view_at(w, i), w->hidden);
    }
    else if (!strcmp(cmd, "preview")) {
        w->show_preview = !w->show_preview;
        nf_settings()->preview = w->show_preview;
        nf_settings_save();
        gtk_widget_set_visible(w->preview, w->show_preview);
        if (w->show_preview) {
            nf_preview_show(w->preview, NULL);
            preview_now(w);
        }
    }
    else if (!strcmp(cmd, "opentab") || !strcmp(cmd, "openwindow")) {
        GList *dirs = target_dirs(w);
        for (GList *l = dirs; l; l = l->next) {
            if (cmd[4] == 't')
                add_tab(w, l->data);
            else
                nf_window_new(gtk_window_get_application(GTK_WINDOW(w->window)), l->data);
        }
        g_list_free_full(dirs, g_object_unref);
    }
    else if (!strcmp(cmd, "pasteinto")) {
        GFile *target = selected_dir(w);
        if (target && !in_trash)
            nf_clipboard_paste(GTK_WINDOW(w->window), target);
        g_clear_object(&target);
    }
    else if (!strcmp(cmd, "compress")) {
        GList *sel = nf_view_selected(v);
        if (!in_trash)
            nf_archive_compress(GTK_WINDOW(w->window), sel, dir);
        g_list_free_full(sel, g_object_unref);
    }
    else if (!strcmp(cmd, "extract")) {
        GList *sel = nf_view_selected(v);
        for (GList *l = sel; l; l = l->next)
            nf_archive_extract(GTK_WINDOW(w->window), l->data, dir);
        g_list_free_full(sel, g_object_unref);
    }
    else if (!strcmp(cmd, "copypath"))  copy_paths(w);
    else if (!strcmp(cmd, "link"))      { if (!in_trash) make_links(w); }
    else if (!strcmp(cmd, "emptytrash")) empty_trash(w);
    else if (!strcmp(cmd, "bookmark")) {
        GFile *target = selected_dir(w);
        add_bookmark(w, target ? target : dir);
        g_clear_object(&target);
    }
    else if (!strcmp(cmd, "connect")) {
        char *uri = ask_name(w, _("Connect to server"), "smb://");
        if (uri && *uri && strstr(uri, "://")) {
            GFile *f = g_file_new_for_uri(uri);
            nf_view_go(v, f);
            g_object_unref(f);
        } else if (uri && *uri) {
            nf_error(GTK_WINDOW(w->window), _("Cannot connect"), _("Enter an address such as smb://server/share, sftp://host or ftp://host."));
        }
        g_free(uri);
    }
    else if (!strcmp(cmd, "network")) {
        GFile *f = g_file_new_for_uri("network:///");
        nf_view_go(v, f);
        g_object_unref(f);
    }
    else if (!strcmp(cmd, "editshortcuts")) edit_shortcuts(w);
    else if (!strcmp(cmd, "sbdesktop") || !strcmp(cmd, "sbtrash")) {
        if (cmd[2] == 'd')
            nf_settings()->sb_hide_desktop = !nf_settings()->sb_hide_desktop;
        else
            nf_settings()->sb_hide_trash = !nf_settings()->sb_hide_trash;
        nf_settings_save();
        apply_sidebar(w);
    }
    else if (!strcmp(cmd, "iconview"))  gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(w->icons_btn), !w->icons);
    else if (!strcmp(cmd, "location"))  gtk_widget_grab_focus(w->path);
    else if (!strcmp(cmd, "search")) {
        gtk_search_bar_set_search_mode(GTK_SEARCH_BAR(w->search_bar), TRUE);
        gtk_widget_grab_focus(w->search);
    }
}

static void on_command(GtkWidget *source, gpointer cmd)
{
    GtkWidget *origin = GTK_IS_MENU_ITEM(source)
        ? g_object_get_data(G_OBJECT(gtk_widget_get_parent(source)), "nf-window") : source;
    run(win_of(origin), cmd);
}

static GtkWidget *menu_item(GtkWidget *menu, const char *label, const char *cmd, gboolean sensitive)
{
    GtkWidget *item = label ? gtk_menu_item_new_with_label(label) : gtk_separator_menu_item_new();
    if (label) {
        gtk_widget_set_sensitive(item, sensitive);
        g_signal_connect(item, "activate", G_CALLBACK(on_command), (gpointer)cmd);
    }
    gtk_menu_shell_append(GTK_MENU_SHELL(menu), item);
    return item;
}

static char *undo_text(void)
{
    const char *what = nf_undo_label();
    return what ? g_strdup_printf(_("Undo: %s"), what) : g_strdup(_("Undo"));
}

static char *redo_text(void)
{
    const char *what = nf_redo_label();
    return what ? g_strdup_printf(_("Redo: %s"), what) : g_strdup(_("Redo"));
}

/* "Open with" lists the applications that handle the type of the first selected item */
static void add_open_with(GtkWidget *menu, Win *w, GFile *first)
{
    char *ct = content_type_of(first);
    GList *apps = g_app_info_get_all_for_type(ct);
    GAppInfo *def = g_app_info_get_default_for_type(ct, FALSE);
    GtkWidget *sub = gtk_menu_new();
    g_object_set_data(G_OBJECT(sub), "nf-window", w->window);

    if (def && g_app_info_should_show(def)) /* the default first */
        apps = g_list_prepend(apps, g_object_ref(def));
    GList *seen = NULL;
    for (GList *l = apps; l; l = l->next) {
        GAppInfo *a = l->data;
        gboolean dup = FALSE;
        for (GList *s = seen; s && !dup; s = s->next)
            dup = g_app_info_equal(a, s->data);
        if (dup || !g_app_info_should_show(a))
            continue;
        seen = g_list_prepend(seen, a);
        GtkWidget *item = gtk_menu_item_new_with_label(g_app_info_get_name(a));
        g_object_set_data_full(G_OBJECT(item), "nf-app", g_object_ref(a), g_object_unref);
        g_signal_connect(item, "activate", G_CALLBACK(on_open_with), NULL);
        gtk_menu_shell_append(GTK_MENU_SHELL(sub), item);
    }
    if (seen)
        gtk_menu_shell_append(GTK_MENU_SHELL(sub), gtk_separator_menu_item_new());
    menu_item(sub, _("Other application…"), "openwithother", TRUE);

    GtkWidget *entry = gtk_menu_item_new_with_label(_("Open with"));
    gtk_menu_item_set_submenu(GTK_MENU_ITEM(entry), sub);
    gtk_menu_shell_append(GTK_MENU_SHELL(menu), entry);

    g_list_free(seen);
    g_list_free_full(apps, g_object_unref);
    g_clear_object(&def);
    g_free(ct);
}

/* the menu is destroyed after the chosen item had its turn */
static gboolean destroy_idle(gpointer menu)
{
    gtk_widget_destroy(menu);
    return G_SOURCE_REMOVE;
}

static void on_menu_done(GtkMenuShell *m, gpointer data)
{
    (void)data;
    g_idle_add(destroy_idle, m);
}

void nf_window_context_menu(GtkWidget *from, GdkEvent *event)
{
    Win *w = win_of(from);
    NfView *v = current(w);
    GList *sel = nf_view_selected(v);
    int n = g_list_length(sel);
    gboolean trash = g_file_has_uri_scheme(nf_view_dir(v), "trash");

    GtkWidget *m = gtk_menu_new();
    g_object_set_data(G_OBJECT(m), "nf-window", w->window);
    GFile *only_dir = n == 1 && !trash ? selected_dir(w) : NULL;
    if (trash) {
        menu_item(m, _("Restore"), "restore", n > 0);
        menu_item(m, _("Delete permanently"), "delete", n > 0);
        menu_item(m, _("Select all"), "selectall", TRUE);
        menu_item(m, NULL, NULL, FALSE);
        menu_item(m, _("Empty trash"), "emptytrash", TRUE);
    } else if (n) {
        menu_item(m, _("Open"), "open", TRUE);
        if (only_dir) {
            menu_item(m, _("Open in new tab"), "opentab", TRUE);
            menu_item(m, _("Open in new window"), "openwindow", TRUE);
        }
        add_open_with(m, w, sel->data);
        menu_item(m, _("Open terminal here"), "terminal", only_dir != NULL);
        menu_item(m, NULL, NULL, FALSE);
        menu_item(m, _("Cut"), "cut", TRUE);
        menu_item(m, _("Copy"), "copy", TRUE);
        if (only_dir)
            menu_item(m, _("Paste into folder"), "pasteinto", TRUE);
        menu_item(m, _("Rename…"), "rename", TRUE);
        menu_item(m, _("Make link"), "link", TRUE);
        menu_item(m, _("Copy path"), "copypath", TRUE);
        menu_item(m, NULL, NULL, FALSE);
        menu_item(m, _("Compress…"), "compress", TRUE);
        char *ct = n == 1 && !only_dir ? content_type_of(sel->data) : NULL;
        char *bn = n == 1 ? g_file_get_basename(sel->data) : NULL;
        if (bn && !only_dir && nf_archive_is_archive(ct, bn))
            menu_item(m, _("Extract here"), "extract", TRUE);
        g_free(ct);
        g_free(bn);
        if (only_dir)
            menu_item(m, _("Add to bookmarks"), "bookmark", TRUE);
        menu_item(m, NULL, NULL, FALSE);
        menu_item(m, _("Move to trash"), "trash", TRUE);
        menu_item(m, _("Delete permanently"), "delete", TRUE);
    } else {
        menu_item(m, _("New folder…"), "newfolder", TRUE);
        menu_item(m, _("New file…"), "newfile", TRUE);
        menu_item(m, NULL, NULL, FALSE);
        menu_item(m, _("Paste"), "paste", TRUE);
        char *undo = undo_text();
        menu_item(m, undo, "undo", nf_undo_label() != NULL);
        g_free(undo);
        char *redo = redo_text();
        menu_item(m, redo, "redo", nf_redo_label() != NULL);
        g_free(redo);
        menu_item(m, _("Select all"), "selectall", TRUE);
        menu_item(m, NULL, NULL, FALSE);
        menu_item(m, _("Open terminal here"), "terminal", TRUE);
        menu_item(m, _("Add to bookmarks"), "bookmark", TRUE);
    }
    g_clear_object(&only_dir);
    menu_item(m, NULL, NULL, FALSE);
    menu_item(m, _("Properties"), "properties", n <= 1);
    g_list_free_full(sel, g_object_unref);
    gtk_menu_attach_to_widget(GTK_MENU(m), w->window, NULL);
    g_signal_connect_after(m, "selection-done", G_CALLBACK(on_menu_done), NULL);
    gtk_widget_show_all(m);
    gtk_menu_popup_at_pointer(GTK_MENU(m), event);
}

static gboolean on_key(GtkWidget *widget, GdkEventKey *e, Win *w)
{
    (void)widget;
    load_shortcuts();
    guint mods = e->state & (GDK_CONTROL_MASK | GDK_SHIFT_MASK | GDK_MOD1_MASK);
    gboolean typing = GTK_IS_ENTRY(gtk_window_get_focus(GTK_WINDOW(w->window)));
    gboolean rtl = gtk_widget_get_default_direction() == GTK_TEXT_DIR_RTL;
    guint key = gdk_keyval_to_lower(e->keyval);
    /* shortcuts keep working with the Arabic layout: match by physical key too */
    if (mods & GDK_CONTROL_MASK) {
        GdkKeymapKey hw = { e->hardware_keycode, 0, 0 };
        guint latin = gdk_keymap_lookup_key(gdk_keymap_get_for_display(gdk_display_get_default()), &hw);
        if (latin && latin < 128)
            key = latin;
    }
    for (guint i = 0; i < shortcuts->len; i++) {
        Shortcut *sc = &g_array_index(shortcuts, Shortcut, i);
        if (sc->mods == mods && sc->key == key && !(typing && sc->files_only)) {
            const char *cmd = sc->cmd;
            if (rtl && !strcmp(cmd, "back"))
                cmd = "forward";
            else if (rtl && !strcmp(cmd, "forward"))
                cmd = "back";
            run(w, cmd);
            return TRUE;
        }
    }
    return FALSE;
}

static void on_path_activate(GtkEntry *entry, Win *w)
{
    GFile *f = g_file_parse_name(gtk_entry_get_text(entry));
    if (g_file_query_file_type(f, G_FILE_QUERY_INFO_NONE, NULL) == G_FILE_TYPE_DIRECTORY) {
        nf_view_go(current(w), f);
        nf_view_focus(current(w));
        refresh(w);
    } else {
        nf_error(GTK_WINDOW(w->window), _("Folder not found"), gtk_entry_get_text(entry));
    }
    g_object_unref(f);
}

/* ---- sidebar ---- */
static void on_sidebar_error(GtkPlacesSidebar *s, const char *primary, const char *secondary, Win *w)
{
    (void)s;
    nf_error(GTK_WINDOW(w->window), primary, secondary ? secondary : "");
}

static void on_open_location(GtkPlacesSidebar *s, GFile *location, GtkPlacesOpenFlags flags, Win *w)
{
    (void)s;
    if (flags & GTK_PLACES_OPEN_NEW_TAB)
        add_tab(w, location);
    else if (flags & GTK_PLACES_OPEN_NEW_WINDOW)
        nf_window_new(gtk_window_get_application(GTK_WINDOW(w->window)), location);
    else
        nf_view_go(current(w), location);
}

/* files dropped on a place: move by default (Ctrl copies); dropped on Trash they are trashed */
static int on_sidebar_action(GtkPlacesSidebar *s, GdkDragContext *ctx, GObject *dest, gpointer files, Win *w)
{
    (void)s; (void)files;
    if (g_file_has_uri_scheme(G_FILE(dest), "trash"))
        return GDK_ACTION_MOVE;
    return (int)nf_drag_action(w->window, ctx);
}

static int on_sidebar_ask(GtkPlacesSidebar *s, int actions, Win *w)
{
    (void)s; (void)w;
    return actions & GDK_ACTION_COPY ? GDK_ACTION_COPY : actions & GDK_ACTION_MOVE ? GDK_ACTION_MOVE : 0;
}

static void on_sidebar_drop(GtkPlacesSidebar *s, GObject *dest, gpointer list, GdkDragAction action, Win *w)
{
    (void)s;
    GList *files = NULL;
    for (GSList *l = list; l; l = l->next)
        files = g_list_prepend(files, l->data);
    files = g_list_reverse(files);
    if (g_file_has_uri_scheme(G_FILE(dest), "trash"))
        nf_ops_start(GTK_WINDOW(w->window), NF_TRASH, files, NULL);
    else if (action & (GDK_ACTION_COPY | GDK_ACTION_MOVE))
        nf_ops_start(GTK_WINDOW(w->window), action & GDK_ACTION_MOVE ? NF_MOVE : NF_COPY, files, G_FILE(dest));
    g_list_free(files);
}

static void on_switch(GtkNotebook *nb, GtkWidget *page, guint n, Win *w)
{
    (void)nb; (void)page; (void)n;
    gtk_entry_set_text(GTK_ENTRY(w->search), "");
    gtk_widget_grab_focus(w->notebook);
    refresh(w);
}

static void on_switch_before(GtkNotebook *nb, GtkWidget *page, guint n, Win *w)
{
    (void)nb; (void)page; (void)n;
    NfView *old = current(w);
    if (old)
        nf_view_set_filter(old, NULL, FALSE);
}

static void do_search(Win *w)
{
    if (current(w))
        nf_view_set_filter(current(w), gtk_entry_get_text(GTK_ENTRY(w->search)),
                           gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(w->subdirs)));
}

static void on_search(GtkSearchEntry *e, Win *w)
{
    (void)e;
    do_search(w);
}

static void on_subdirs(GtkToggleButton *b, Win *w)
{
    nf_settings()->search_sub = gtk_toggle_button_get_active(b);
    nf_settings_save();
    do_search(w);
}

static void on_icons_toggled(GtkToggleButton *b, Win *w)
{
    w->icons = gtk_toggle_button_get_active(b);
    nf_settings()->icons = w->icons;
    nf_settings_save();
    for (int i = 0; view_at(w, i); i++)
        nf_view_set_icons(view_at(w, i), w->icons);
}

static GtkWidget *tool_button(GtkWidget *bar, const char *icon, const char *tip, const char *cmd)
{
    GtkWidget *b = gtk_button_new_from_icon_name(icon, GTK_ICON_SIZE_BUTTON);
    gtk_widget_set_tooltip_text(b, tip);
    g_signal_connect(b, "clicked", G_CALLBACK(on_command), (gpointer)cmd);
    gtk_header_bar_pack_start(GTK_HEADER_BAR(bar), b);
    return b;
}

/* ---- the menu button ---- */
static void on_recent(GtkMenuItem *item, Win *w)
{
    GFile *f = g_file_new_for_uri(g_object_get_data(G_OBJECT(item), "uri"));
    if (current(w))
        nf_view_go(current(w), f);
    g_object_unref(f);
}

static void on_gear_show(GtkWidget *menu, Win *w)
{
    (void)menu;
    char *undo = undo_text();
    gtk_menu_item_set_label(GTK_MENU_ITEM(w->undo_item), undo);
    gtk_widget_set_sensitive(w->undo_item, nf_undo_label() != NULL);
    g_free(undo);
    char *redo = redo_text();
    gtk_menu_item_set_label(GTK_MENU_ITEM(w->redo_item), redo);
    gtk_widget_set_sensitive(w->redo_item, nf_redo_label() != NULL);
    g_free(redo);
    gtk_check_menu_item_set_active(GTK_CHECK_MENU_ITEM(w->hidden_item), w->hidden);
    gtk_check_menu_item_set_active(GTK_CHECK_MENU_ITEM(w->icons_item), w->icons);
    gtk_check_menu_item_set_active(GTK_CHECK_MENU_ITEM(w->preview_item), w->show_preview);
    gtk_check_menu_item_set_active(GTK_CHECK_MENU_ITEM(w->sbdesktop_item), !nf_settings()->sb_hide_desktop);
    gtk_check_menu_item_set_active(GTK_CHECK_MENU_ITEM(w->sbtrash_item), !nf_settings()->sb_hide_trash);

    GtkWidget *sub = gtk_menu_new();
    char **recent = nf_settings()->recent;
    for (int i = 0; recent && recent[i]; i++) {
        GFile *f = g_file_new_for_uri(recent[i]);
        char *name = g_file_get_parse_name(f);
        GtkWidget *it = gtk_menu_item_new_with_label(name);
        g_object_set_data_full(G_OBJECT(it), "uri", g_strdup(recent[i]), g_free);
        g_signal_connect(it, "activate", G_CALLBACK(on_recent), w);
        gtk_menu_shell_append(GTK_MENU_SHELL(sub), it);
        g_free(name);
        g_object_unref(f);
    }
    if (!recent || !recent[0]) {
        GtkWidget *it = gtk_menu_item_new_with_label(_("(none)"));
        gtk_widget_set_sensitive(it, FALSE);
        gtk_menu_shell_append(GTK_MENU_SHELL(sub), it);
    }
    gtk_widget_show_all(sub);
    gtk_menu_item_set_submenu(GTK_MENU_ITEM(w->recent_item), sub);
}

static GtkWidget *check_item(GtkWidget *menu, const char *label, const char *cmd)
{
    GtkWidget *item = gtk_check_menu_item_new_with_label(label);
    g_signal_connect(item, "activate", G_CALLBACK(on_command), (gpointer)cmd);
    gtk_menu_shell_append(GTK_MENU_SHELL(menu), item);
    return item;
}

static GtkWidget *gear_button(Win *w)
{
    GtkWidget *menu = gtk_menu_new();
    g_object_set_data(G_OBJECT(menu), "nf-window", w->window);
    w->undo_item = menu_item(menu, _("Undo"), "undo", FALSE);
    w->redo_item = menu_item(menu, _("Redo"), "redo", FALSE);
    menu_item(menu, NULL, NULL, FALSE);
    menu_item(menu, _("New tab"), "tab", TRUE);
    menu_item(menu, _("New window"), "window", TRUE);
    menu_item(menu, NULL, NULL, FALSE);
    w->hidden_item = check_item(menu, _("Show hidden files"), "hidden");
    w->icons_item = check_item(menu, _("Icon view"), "iconview");
    w->preview_item = check_item(menu, _("Preview pane"), "preview");
    menu_item(menu, NULL, NULL, FALSE);
    w->recent_item = gtk_menu_item_new_with_label(_("Recent places"));
    gtk_menu_shell_append(GTK_MENU_SHELL(menu), w->recent_item);
    menu_item(menu, _("Network"), "network", TRUE);
    menu_item(menu, _("Connect to server…"), "connect", TRUE);
    menu_item(menu, _("Add to bookmarks"), "bookmark", TRUE);
    menu_item(menu, NULL, NULL, FALSE);
    GtkWidget *sb = gtk_menu_item_new_with_label(_("Sidebar"));
    GtkWidget *sbm = gtk_menu_new();
    g_object_set_data(G_OBJECT(sbm), "nf-window", w->window);
    w->sbdesktop_item = check_item(sbm, _("Show Desktop"), "sbdesktop");
    w->sbtrash_item = check_item(sbm, _("Show Trash"), "sbtrash");
    gtk_menu_item_set_submenu(GTK_MENU_ITEM(sb), sbm);
    gtk_menu_shell_append(GTK_MENU_SHELL(menu), sb);
    menu_item(menu, _("Keyboard shortcuts…"), "editshortcuts", TRUE);
    menu_item(menu, NULL, NULL, FALSE);
    menu_item(menu, _("Reload"), "reload", TRUE);
    gtk_widget_show_all(menu);
    g_signal_connect(menu, "show", G_CALLBACK(on_gear_show), w);

    GtkWidget *b = gtk_menu_button_new();
    gtk_button_set_image(GTK_BUTTON(b), gtk_image_new_from_icon_name("open-menu-symbolic", GTK_ICON_SIZE_BUTTON));
    gtk_menu_button_set_popup(GTK_MENU_BUTTON(b), menu);
    gtk_widget_set_tooltip_text(b, _("Menu"));
    return b;
}

/* ---- remembering the window ---- */
static gboolean on_configure(GtkWidget *widget, GdkEventConfigure *e, Win *w)
{
    if (w->desktop)
        return FALSE;
    GdkWindowState st = gdk_window_get_state(gtk_widget_get_window(widget));
    if (!(st & (GDK_WINDOW_STATE_MAXIMIZED | GDK_WINDOW_STATE_FULLSCREEN | GDK_WINDOW_STATE_TILED))) {
        w->width = e->width;
        w->height = e->height;
    }
    return FALSE;
}

static gboolean on_state(GtkWidget *widget, GdkEventWindowState *e, Win *w)
{
    (void)widget;
    if (e->changed_mask & GDK_WINDOW_STATE_MAXIMIZED)
        w->maximized = (e->new_window_state & GDK_WINDOW_STATE_MAXIMIZED) != 0;
    return FALSE;
}

static void on_paned_position(GObject *paned, GParamSpec *pspec, Win *w)
{
    (void)pspec;
    w->sidebar = gtk_paned_get_position(GTK_PANED(paned));
}

static void on_window_destroy(GtkWidget *widget, Win *w)
{
    (void)widget;
    if (w->desktop)
        return;                 /* the desktop must not overwrite the size of the normal windows */
    NfSettings *s = nf_settings();
    s->width = w->width;
    s->height = w->height;
    s->maximized = w->maximized;
    s->sidebar = w->sidebar;
    nf_settings_save();
    g_signal_handlers_disconnect_by_data(w->notebook, w);
    if (w->preview_timer) {
        g_source_remove(w->preview_timer);
        w->preview_timer = 0;
    }
}

void nf_window_open_folder(GtkWidget *from, GFile *dir)
{
    nf_window_new(gtk_window_get_application(GTK_WINDOW(gtk_widget_get_toplevel(from))), dir);
}

static void desktop_style(Win *w)
{
    GdkScreen *screen = gtk_widget_get_screen(w->window);
    GtkStyleContext *ctx = gtk_widget_get_style_context(w->window);
    gtk_style_context_add_class(ctx, "nf-desktop");
    GString *css = g_string_new(
        ".nf-desktop iconview { background: transparent; color: white; text-shadow: 0 1px 3px black; }\n"
        ".nf-desktop iconview:selected { background-color: alpha(#3584e4, 0.75); }\n"
        ".nf-desktop scrolledwindow, .nf-desktop viewport { background: transparent; }\n");
    GdkVisual *rgba = gdk_screen_get_rgba_visual(screen);
    if (rgba && gdk_screen_is_composited(screen)) {
        gtk_widget_set_visual(w->window, rgba);     /* the wallpaper of the window manager shows through */
        gtk_widget_set_app_paintable(w->window, TRUE);
        g_string_append(css, ".nf-desktop { background: transparent; }\n");
    } else {
        /* no compositor: the window must paint the background itself */
        const char *pic = nf_settings()->wallpaper;
        if (pic && *pic && g_file_test(pic, G_FILE_TEST_EXISTS)) {
            char *uri = g_filename_to_uri(pic, NULL, NULL);
            if (uri) {
                g_string_append_printf(css, ".nf-desktop { background-image: url(\"%s\"); background-size: cover; background-position: center; }\n", uri);
                g_free(uri);
            }
        } else {
            g_string_append(css, ".nf-desktop { background-color: #2f4b6e; }\n");
        }
    }
    GtkCssProvider *p = gtk_css_provider_new();
    gtk_css_provider_load_from_data(p, css->str, -1, NULL);
    gtk_style_context_add_provider_for_screen(screen, GTK_STYLE_PROVIDER(p), GTK_STYLE_PROVIDER_PRIORITY_APPLICATION);
    g_object_unref(p);
    g_string_free(css, TRUE);
}

static Win *build_window(GtkApplication *app, GFile *dir, gboolean desktop)
{
    NfSettings *cfg = nf_settings();
    Win *w = g_new0(Win, 1);
    w->desktop = desktop;
    w->width = cfg->width;
    w->height = cfg->height;
    w->sidebar = cfg->sidebar;
    w->hidden = cfg->hidden;
    w->window = gtk_application_window_new(app);
    g_object_set_data_full(G_OBJECT(w->window), "nf-win", w, g_free);
    gtk_window_set_default_size(GTK_WINDOW(w->window), cfg->width, cfg->height);
    if (cfg->maximized)
        gtk_window_maximize(GTK_WINDOW(w->window));
    gtk_window_set_icon_name(GTK_WINDOW(w->window), "system-file-manager");
    if (desktop) {
        GdkRectangle area;
        GdkDisplay *d = gdk_display_get_default();
        GdkMonitor *m = gdk_display_get_primary_monitor(d) ? gdk_display_get_primary_monitor(d) : gdk_display_get_monitor(d, 0);
        gdk_monitor_get_geometry(m, &area);
        gtk_window_set_decorated(GTK_WINDOW(w->window), FALSE);
        gtk_window_set_type_hint(GTK_WINDOW(w->window), GDK_WINDOW_TYPE_HINT_DESKTOP);
        gtk_window_set_skip_taskbar_hint(GTK_WINDOW(w->window), TRUE);
        gtk_window_set_skip_pager_hint(GTK_WINDOW(w->window), TRUE);
        gtk_window_set_title(GTK_WINDOW(w->window), "Nema Desktop");
        gtk_window_set_default_size(GTK_WINDOW(w->window), area.width, area.height);
        gtk_window_move(GTK_WINDOW(w->window), area.x, area.y);
        gtk_window_stick(GTK_WINDOW(w->window));
        desktop_style(w);
    }

    GtkWidget *vbox = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
    gtk_container_add(GTK_CONTAINER(w->window), vbox);

    /* a normal toolbar, so IceWM and other window managers keep their title bar */
    gboolean rtl = gtk_widget_get_default_direction() == GTK_TEXT_DIR_RTL;
    char *back_tip = g_strdup_printf("%s (Alt+%s)", _("Back"), rtl ? "→" : "←");
    char *fwd_tip = g_strdup_printf("%s (Alt+%s)", _("Forward"), rtl ? "←" : "→");
    char *up_tip = g_strdup_printf("%s (Alt+↑)", _("Parent folder"));
    GtkWidget *bar = gtk_header_bar_new();
    gtk_box_pack_start(GTK_BOX(vbox), bar, FALSE, FALSE, 0);
    w->back = tool_button(bar, "go-previous-symbolic", back_tip, "back");
    w->forward = tool_button(bar, "go-next-symbolic", fwd_tip, "forward");
    w->up = tool_button(bar, "go-up-symbolic", up_tip, "up");
    tool_button(bar, "go-home-symbolic", _("Home"), "home");
    g_free(back_tip);
    g_free(fwd_tip);
    g_free(up_tip);
    w->path = gtk_entry_new();
    gtk_widget_set_hexpand(w->path, TRUE);
    gtk_entry_set_width_chars(GTK_ENTRY(w->path), 45);
    gtk_header_bar_set_custom_title(GTK_HEADER_BAR(bar), w->path);
    g_signal_connect(w->path, "activate", G_CALLBACK(on_path_activate), w);

    gtk_header_bar_pack_end(GTK_HEADER_BAR(bar), gear_button(w));
    w->icons_btn = gtk_toggle_button_new();
    gtk_button_set_image(GTK_BUTTON(w->icons_btn),
                         gtk_image_new_from_icon_name("view-grid-symbolic", GTK_ICON_SIZE_BUTTON));
    gtk_widget_set_tooltip_text(w->icons_btn, _("Icon view"));
    g_signal_connect(w->icons_btn, "toggled", G_CALLBACK(on_icons_toggled), w);
    gtk_header_bar_pack_end(GTK_HEADER_BAR(bar), w->icons_btn);
    GtkWidget *find = gtk_button_new_from_icon_name("edit-find-symbolic", GTK_ICON_SIZE_BUTTON);
    gtk_widget_set_tooltip_text(find, _("Filter this folder (Ctrl+F)"));
    g_signal_connect(find, "clicked", G_CALLBACK(on_command), "search");
    gtk_header_bar_pack_end(GTK_HEADER_BAR(bar), find);

    w->search_bar = gtk_search_bar_new();
    w->search = gtk_search_entry_new();
    gtk_entry_set_width_chars(GTK_ENTRY(w->search), 40);
    GtkWidget *sbox = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 10);
    w->subdirs = gtk_check_button_new_with_label(_("Include subfolders"));
    gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(w->subdirs), nf_settings()->search_sub);
    g_signal_connect(w->subdirs, "toggled", G_CALLBACK(on_subdirs), w);
    gtk_box_pack_start(GTK_BOX(sbox), w->search, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(sbox), w->subdirs, FALSE, FALSE, 0);
    gtk_container_add(GTK_CONTAINER(w->search_bar), sbox);
    gtk_search_bar_connect_entry(GTK_SEARCH_BAR(w->search_bar), GTK_ENTRY(w->search));
    gtk_search_bar_set_show_close_button(GTK_SEARCH_BAR(w->search_bar), TRUE);
    gtk_box_pack_start(GTK_BOX(vbox), w->search_bar, FALSE, FALSE, 0);
    g_signal_connect(w->search, "search-changed", G_CALLBACK(on_search), w);

    w->paned = gtk_paned_new(GTK_ORIENTATION_HORIZONTAL);
    gtk_box_pack_start(GTK_BOX(vbox), w->paned, TRUE, TRUE, 0);
    w->places = gtk_places_sidebar_new();
    GtkPlacesSidebar *ps = GTK_PLACES_SIDEBAR(w->places);
    apply_sidebar(w);
    gtk_places_sidebar_set_show_recent(ps, FALSE);
    gtk_places_sidebar_set_open_flags(ps, GTK_PLACES_OPEN_NORMAL | GTK_PLACES_OPEN_NEW_TAB
                                          | GTK_PLACES_OPEN_NEW_WINDOW);
    g_signal_connect(ps, "open-location", G_CALLBACK(on_open_location), w);
    g_signal_connect(ps, "show-error-message", G_CALLBACK(on_sidebar_error), w);
    g_signal_connect(ps, "drag-action-requested", G_CALLBACK(on_sidebar_action), w);
    g_signal_connect(ps, "drag-action-ask", G_CALLBACK(on_sidebar_ask), w);
    g_signal_connect(ps, "drag-perform-drop", G_CALLBACK(on_sidebar_drop), w);
    gtk_paned_pack1(GTK_PANED(w->paned), w->places, FALSE, FALSE);
    gtk_paned_set_position(GTK_PANED(w->paned), cfg->sidebar);
    g_signal_connect(w->paned, "notify::position", G_CALLBACK(on_paned_position), w);

    w->notebook = gtk_notebook_new();
    gtk_notebook_set_scrollable(GTK_NOTEBOOK(w->notebook), TRUE);
    gtk_notebook_set_show_border(GTK_NOTEBOOK(w->notebook), FALSE);
    w->ppaned = gtk_paned_new(GTK_ORIENTATION_HORIZONTAL);
    gtk_paned_pack1(GTK_PANED(w->ppaned), w->notebook, TRUE, FALSE);
    w->preview = nf_preview_new();
    gtk_paned_pack2(GTK_PANED(w->ppaned), w->preview, FALSE, FALSE);
    gtk_paned_pack2(GTK_PANED(w->paned), w->ppaned, TRUE, FALSE);
    g_signal_connect(w->notebook, "switch-page", G_CALLBACK(on_switch_before), w);
    g_signal_connect_after(w->notebook, "switch-page", G_CALLBACK(on_switch), w);

    w->status = gtk_label_new("");
    gtk_label_set_xalign(GTK_LABEL(w->status), 0);
    gtk_label_set_ellipsize(GTK_LABEL(w->status), PANGO_ELLIPSIZE_END);
    g_object_set(w->status, "margin", 4, NULL);
    gtk_box_pack_start(GTK_BOX(vbox), w->status, FALSE, FALSE, 0);

    g_signal_connect(w->window, "key-press-event", G_CALLBACK(on_key), w);
    g_signal_connect(w->window, "configure-event", G_CALLBACK(on_configure), w);
    g_signal_connect(w->window, "window-state-event", G_CALLBACK(on_state), w);
    g_signal_connect(w->window, "destroy", G_CALLBACK(on_window_destroy), w);
    w->maximized = cfg->maximized;
    w->show_preview = cfg->preview;
    if (desktop) {
        w->show_preview = FALSE;
        w->icons = TRUE;
        w->hidden = FALSE;
    }
    gtk_widget_show_all(w->window);
    gtk_widget_set_visible(w->preview, w->show_preview);
    if (desktop) {          /* only the icons: no tool bar, side bar, tabs or status line */
        gtk_widget_hide(bar);
        gtk_widget_hide(w->search_bar);
        gtk_widget_hide(w->places);
        gtk_widget_hide(w->status);
        gtk_widget_hide(w->preview);
        gtk_notebook_set_show_tabs(GTK_NOTEBOOK(w->notebook), FALSE);
    } else if (cfg->icons) {
        gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(w->icons_btn), TRUE);
    }
    add_tab(w, dir);
    if (desktop) {
        gtk_notebook_set_show_tabs(GTK_NOTEBOOK(w->notebook), FALSE);
        gtk_window_set_keep_below(GTK_WINDOW(w->window), TRUE);
    }
    return w;
}

void nf_window_new(GtkApplication *app, GFile *dir)
{
    build_window(app, dir, FALSE);
}

/* ~/Desktop (made if it is missing) shown as the desktop */
void nf_desktop_new(GtkApplication *app)
{
    const char *special = g_get_user_special_dir(G_USER_DIRECTORY_DESKTOP);
    char *path = special ? g_strdup(special) : g_build_filename(g_get_home_dir(), "Desktop", NULL);
    g_mkdir_with_parents(path, 0755);
    GFile *dir = g_file_new_for_path(path);
    build_window(app, dir, TRUE);
    g_object_unref(dir);
    g_free(path);
}
