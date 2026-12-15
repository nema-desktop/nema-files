#include "nema-files.h"

typedef struct {
    GtkWidget *window, *notebook, *places, *path, *status, *search_bar, *search;
    GtkWidget *back, *forward, *up, *icons_btn;
    gboolean   hidden, icons;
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
        return g_strdup("Trash");
    char *base = g_file_get_basename(dir);
    char *nice = g_filename_display_name(base);
    g_free(base);
    return nice;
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
    gtk_notebook_set_show_tabs(GTK_NOTEBOOK(w->notebook), n > 0);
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
                       "_Cancel", GTK_RESPONSE_CANCEL, "_OK", GTK_RESPONSE_OK, NULL);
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
            nf_error(GTK_WINDOW(w->window), "Invalid name", "A name cannot contain “/” or be “.” or “..”.");
    }
    gtk_widget_destroy(d);
    return name;
}

static void create_item(Win *w, gboolean folder)
{
    char *name = ask_name(w, folder ? "New folder" : "New file", folder ? "New folder" : "New file.txt");
    if (!name)
        return;
    GFile *f = g_file_get_child(nf_view_dir(current(w)), name);
    GError *error = NULL;
    if (folder) {
        g_file_make_directory(f, NULL, &error);
    } else {
        GFileOutputStream *s = g_file_create(f, G_FILE_CREATE_NONE, NULL, &error);
        g_clear_object(&s);
    }
    if (error)
        nf_error(GTK_WINDOW(w->window), "Cannot create it", error->message);
    g_clear_error(&error);
    g_object_unref(f);
    g_free(name);
}

static void rename_selected(Win *w)
{
    GList *sel = nf_view_selected(current(w));
    if (sel && !sel->next && !g_file_has_uri_scheme(sel->data, "trash")) {
        char *base = g_file_get_basename(sel->data);
        char *shown = g_filename_display_name(base);
        char *name = ask_name(w, "Rename", shown);
        if (name && strcmp(name, shown)) {
            GError *error = NULL;
            GFile *renamed = g_file_set_display_name(sel->data, name, NULL, &error);
            if (!renamed)
                nf_error(GTK_WINDOW(w->window), "Cannot rename", error->message);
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
        GtkWidget *d = gtk_message_dialog_new(GTK_WINDOW(w->window), GTK_DIALOG_MODAL, GTK_MESSAGE_WARNING,
                           GTK_BUTTONS_NONE, "Permanently delete %u item(s)?", g_list_length(sel));
        gtk_message_dialog_format_secondary_text(GTK_MESSAGE_DIALOG(d), "This cannot be undone.");
        gtk_dialog_add_buttons(GTK_DIALOG(d), "_Cancel", GTK_RESPONSE_CANCEL, "_Delete", GTK_RESPONSE_OK, NULL);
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

static void open_terminal(Win *w)
{
    char *dir = g_file_get_path(nf_view_dir(current(w)));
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
            nf_error(GTK_WINDOW(w->window), "Cannot open a terminal", error->message);
        g_clear_error(&error);
        g_free(bin);
        break;
    }
    g_free(dir);
}

static void properties(Win *w)
{
    GList *sel = nf_view_selected(current(w));
    GFile *f = sel ? sel->data : nf_view_dir(current(w));
    GFileInfo *i = g_file_query_info(f, "standard::*,time::modified,unix::mode,owner::user,owner::group",
                                     G_FILE_QUERY_INFO_NOFOLLOW_SYMLINKS, NULL, NULL);
    if (i) {
        const char *ct = g_file_info_get_attribute_string(i, G_FILE_ATTRIBUTE_STANDARD_CONTENT_TYPE);
        char *type = ct ? g_content_type_get_description(ct) : g_strdup("?");
        char *size = g_format_size(g_file_info_get_attribute_uint64(i, G_FILE_ATTRIBUTE_STANDARD_SIZE));
        char *where = g_file_get_parse_name(f);
        GDateTime *dt = g_date_time_new_from_unix_local(
            g_file_info_get_attribute_uint64(i, G_FILE_ATTRIBUTE_TIME_MODIFIED));
        char *when = dt ? g_date_time_format(dt, "%Y-%m-%d %H:%M") : g_strdup("?");
        const char *user = g_file_info_get_attribute_string(i, G_FILE_ATTRIBUTE_OWNER_USER);
        const char *group = g_file_info_get_attribute_string(i, G_FILE_ATTRIBUTE_OWNER_GROUP);
        GtkWidget *d = gtk_message_dialog_new(GTK_WINDOW(w->window), GTK_DIALOG_MODAL, GTK_MESSAGE_INFO,
                           GTK_BUTTONS_CLOSE, "%s", g_file_info_get_display_name(i));
        gtk_message_dialog_format_secondary_text(GTK_MESSAGE_DIALOG(d),
            "Type: %s\nSize: %s\nLocation: %s\nModified: %s\nOwner: %s:%s\nPermissions: %o",
            type, size, where, when, user ? user : "?", group ? group : "?",
            g_file_info_get_attribute_uint32(i, G_FILE_ATTRIBUTE_UNIX_MODE) & 07777);
        g_signal_connect(d, "response", G_CALLBACK(gtk_widget_destroy), NULL);
        gtk_widget_show(d);
        if (dt)
            g_date_time_unref(dt);
        g_free(type);
        g_free(size);
        g_free(where);
        g_free(when);
        g_object_unref(i);
    }
    g_list_free_full(sel, g_object_unref);
}

/* ---- every command goes through here (menus, buttons, keys) ---- */
static void run(Win *w, const char *cmd)
{
    NfView *v = current(w);
    if (!v)
        return;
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
    else if (!strcmp(cmd, "close"))     close_tab(w, nf_view_widget(v));
    else if (!strcmp(cmd, "open"))      nf_view_open_selected(v);
    else if (!strcmp(cmd, "selectall")) nf_view_select_all(v);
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
    else if (!strcmp(cmd, "properties")) properties(w);
    else if (!strcmp(cmd, "hidden")) {
        w->hidden = !w->hidden;
        for (int i = 0; view_at(w, i); i++)
            nf_view_set_hidden(view_at(w, i), w->hidden);
    }
    else if (!strcmp(cmd, "location"))  gtk_widget_grab_focus(w->path);
    else if (!strcmp(cmd, "search"))    gtk_search_bar_set_search_mode(GTK_SEARCH_BAR(w->search_bar), TRUE),
                                        gtk_widget_grab_focus(w->search);
}

static void on_command(GtkWidget *source, gpointer cmd)
{
    GtkWidget *origin = GTK_IS_MENU_ITEM(source)
        ? g_object_get_data(G_OBJECT(gtk_widget_get_parent(source)), "nf-window") : source;
    run(win_of(origin), cmd);
}

static void menu_item(GtkWidget *menu, const char *label, const char *cmd, gboolean sensitive)
{
    GtkWidget *item = label ? gtk_menu_item_new_with_label(label) : gtk_separator_menu_item_new();
    if (label) {
        gtk_widget_set_sensitive(item, sensitive);
        g_signal_connect(item, "activate", G_CALLBACK(on_command), (gpointer)cmd);
    }
    gtk_menu_shell_append(GTK_MENU_SHELL(menu), item);
}

void nf_window_context_menu(GtkWidget *from, GdkEvent *event)
{
    Win *w = win_of(from);
    NfView *v = current(w);
    GList *sel = nf_view_selected(v);
    int n = g_list_length(sel);
    g_list_free_full(sel, g_object_unref);
    gboolean trash = g_file_has_uri_scheme(nf_view_dir(v), "trash");

    GtkWidget *m = gtk_menu_new();
    g_object_set_data(G_OBJECT(m), "nf-window", w->window);
    if (trash) {
        menu_item(m, "Restore", "restore", n > 0);
        menu_item(m, "Delete permanently", "delete", n > 0);
        menu_item(m, "Select all", "selectall", TRUE);
    } else if (n) {
        menu_item(m, "Open", "open", TRUE);
        menu_item(m, NULL, NULL, FALSE);
        menu_item(m, "Cut", "cut", TRUE);
        menu_item(m, "Copy", "copy", TRUE);
        menu_item(m, "Rename…", "rename", n == 1);
        menu_item(m, NULL, NULL, FALSE);
        menu_item(m, "Move to trash", "trash", TRUE);
        menu_item(m, "Delete permanently", "delete", TRUE);
    } else {
        menu_item(m, "New folder…", "newfolder", TRUE);
        menu_item(m, "New file…", "newfile", TRUE);
        menu_item(m, NULL, NULL, FALSE);
        menu_item(m, "Paste", "paste", TRUE);
        menu_item(m, "Select all", "selectall", TRUE);
        menu_item(m, "Open terminal here", "terminal", TRUE);
    }
    menu_item(m, NULL, NULL, FALSE);
    menu_item(m, "Properties", "properties", n <= 1);
    gtk_menu_attach_to_widget(GTK_MENU(m), w->window, NULL);
    g_signal_connect_after(m, "selection-done", G_CALLBACK(gtk_widget_destroy), NULL);
    gtk_widget_show_all(m);
    gtk_menu_popup_at_pointer(GTK_MENU(m), event);
}

static gboolean on_key(GtkWidget *widget, GdkEventKey *e, Win *w)
{
    (void)widget;
    static const struct { guint mods, key; const char *cmd; gboolean files_only; } keys[] = {
        { GDK_MOD1_MASK, GDK_KEY_Left, "back", FALSE },     { GDK_MOD1_MASK, GDK_KEY_Right, "forward", FALSE },
        { GDK_MOD1_MASK, GDK_KEY_Up, "up", FALSE },         { GDK_MOD1_MASK, GDK_KEY_Home, "home", FALSE },
        { GDK_MOD1_MASK, GDK_KEY_Return, "properties", TRUE },
        { GDK_CONTROL_MASK, GDK_KEY_t, "tab", FALSE },      { GDK_CONTROL_MASK, GDK_KEY_n, "window", FALSE },
        { GDK_CONTROL_MASK, GDK_KEY_w, "close", FALSE },    { GDK_CONTROL_MASK, GDK_KEY_h, "hidden", FALSE },
        { GDK_CONTROL_MASK, GDK_KEY_l, "location", FALSE }, { GDK_CONTROL_MASK, GDK_KEY_f, "search", FALSE },
        { GDK_CONTROL_MASK, GDK_KEY_c, "copy", TRUE },      { GDK_CONTROL_MASK, GDK_KEY_x, "cut", TRUE },
        { GDK_CONTROL_MASK, GDK_KEY_v, "paste", TRUE },     { GDK_CONTROL_MASK, GDK_KEY_a, "selectall", TRUE },
        { GDK_CONTROL_MASK | GDK_SHIFT_MASK, GDK_KEY_N, "newfolder", FALSE },
        { 0, GDK_KEY_F5, "reload", FALSE },                 { 0, GDK_KEY_F2, "rename", TRUE },
        { 0, GDK_KEY_F4, "terminal", FALSE },               { 0, GDK_KEY_Delete, "trash", TRUE },
        { GDK_SHIFT_MASK, GDK_KEY_Delete, "delete", TRUE }, { 0, GDK_KEY_BackSpace, "up", TRUE },
    };
    guint mods = e->state & (GDK_CONTROL_MASK | GDK_SHIFT_MASK | GDK_MOD1_MASK);
    gboolean typing = GTK_IS_ENTRY(gtk_window_get_focus(GTK_WINDOW(w->window)));
    guint key = gdk_keyval_to_lower(e->keyval);
    /* shortcuts keep working with the Arabic layout: match by physical key too */
    if (mods & GDK_CONTROL_MASK) {
        GdkKeymapKey hw = { e->hardware_keycode, 0, 0 };
        guint latin = gdk_keymap_lookup_key(gdk_keymap_get_for_display(gdk_display_get_default()), &hw);
        if (latin && latin < 128)
            key = latin;
    }
    for (guint i = 0; i < G_N_ELEMENTS(keys); i++) {
        guint want = gdk_keyval_to_lower(keys[i].key);
        if (keys[i].mods == mods && want == key && !(typing && keys[i].files_only)) {
            run(w, keys[i].cmd);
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
        nf_error(GTK_WINDOW(w->window), "Folder not found", gtk_entry_get_text(entry));
    }
    g_object_unref(f);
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
        nf_view_set_filter(old, NULL);
}

static void on_search(GtkSearchEntry *e, Win *w)
{
    if (current(w))
        nf_view_set_filter(current(w), gtk_entry_get_text(GTK_ENTRY(e)));
}

static void on_icons_toggled(GtkToggleButton *b, Win *w)
{
    w->icons = gtk_toggle_button_get_active(b);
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

static void on_window_destroy(GtkWidget *widget, Win *w)
{
    (void)widget;
    g_signal_handlers_disconnect_by_data(w->notebook, w);
}

void nf_window_new(GtkApplication *app, GFile *dir)
{
    Win *w = g_new0(Win, 1);
    w->window = gtk_application_window_new(app);
    g_object_set_data_full(G_OBJECT(w->window), "nf-win", w, g_free);
    gtk_window_set_default_size(GTK_WINDOW(w->window), 960, 600);
    gtk_window_set_icon_name(GTK_WINDOW(w->window), "system-file-manager");

    GtkWidget *vbox = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
    gtk_container_add(GTK_CONTAINER(w->window), vbox);

    /* a normal toolbar, so IceWM and other window managers keep their title bar */
    GtkWidget *bar = gtk_header_bar_new();
    gtk_box_pack_start(GTK_BOX(vbox), bar, FALSE, FALSE, 0);
    w->back = tool_button(bar, "go-previous-symbolic", "Back (Alt+Left)", "back");
    w->forward = tool_button(bar, "go-next-symbolic", "Forward (Alt+Right)", "forward");
    w->up = tool_button(bar, "go-up-symbolic", "Parent folder (Alt+Up)", "up");
    tool_button(bar, "go-home-symbolic", "Home (Alt+Home)", "home");
    w->path = gtk_entry_new();
    gtk_widget_set_hexpand(w->path, TRUE);
    gtk_entry_set_width_chars(GTK_ENTRY(w->path), 45);
    gtk_header_bar_set_custom_title(GTK_HEADER_BAR(bar), w->path);
    g_signal_connect(w->path, "activate", G_CALLBACK(on_path_activate), w);

    w->icons_btn = gtk_toggle_button_new();
    gtk_button_set_image(GTK_BUTTON(w->icons_btn),
                         gtk_image_new_from_icon_name("view-grid-symbolic", GTK_ICON_SIZE_BUTTON));
    gtk_widget_set_tooltip_text(w->icons_btn, "Icon view");
    g_signal_connect(w->icons_btn, "toggled", G_CALLBACK(on_icons_toggled), w);
    gtk_header_bar_pack_end(GTK_HEADER_BAR(bar), w->icons_btn);
    GtkWidget *find = gtk_button_new_from_icon_name("edit-find-symbolic", GTK_ICON_SIZE_BUTTON);
    gtk_widget_set_tooltip_text(find, "Filter this folder (Ctrl+F)");
    g_signal_connect(find, "clicked", G_CALLBACK(on_command), "search");
    gtk_header_bar_pack_end(GTK_HEADER_BAR(bar), find);

    w->search_bar = gtk_search_bar_new();
    w->search = gtk_search_entry_new();
    gtk_entry_set_width_chars(GTK_ENTRY(w->search), 40);
    gtk_container_add(GTK_CONTAINER(w->search_bar), w->search);
    gtk_search_bar_connect_entry(GTK_SEARCH_BAR(w->search_bar), GTK_ENTRY(w->search));
    gtk_search_bar_set_show_close_button(GTK_SEARCH_BAR(w->search_bar), TRUE);
    gtk_box_pack_start(GTK_BOX(vbox), w->search_bar, FALSE, FALSE, 0);
    g_signal_connect(w->search, "search-changed", G_CALLBACK(on_search), w);

    GtkWidget *paned = gtk_paned_new(GTK_ORIENTATION_HORIZONTAL);
    gtk_box_pack_start(GTK_BOX(vbox), paned, TRUE, TRUE, 0);
    w->places = gtk_places_sidebar_new();
    GtkPlacesSidebar *ps = GTK_PLACES_SIDEBAR(w->places);
    gtk_places_sidebar_set_show_trash(ps, TRUE);
    gtk_places_sidebar_set_show_recent(ps, FALSE);
    gtk_places_sidebar_set_open_flags(ps, GTK_PLACES_OPEN_NORMAL | GTK_PLACES_OPEN_NEW_TAB
                                          | GTK_PLACES_OPEN_NEW_WINDOW);
    g_signal_connect(ps, "open-location", G_CALLBACK(on_open_location), w);
    gtk_paned_pack1(GTK_PANED(paned), w->places, FALSE, FALSE);
    gtk_paned_set_position(GTK_PANED(paned), 190);

    w->notebook = gtk_notebook_new();
    gtk_notebook_set_scrollable(GTK_NOTEBOOK(w->notebook), TRUE);
    gtk_notebook_set_show_border(GTK_NOTEBOOK(w->notebook), FALSE);
    gtk_paned_pack2(GTK_PANED(paned), w->notebook, TRUE, FALSE);
    g_signal_connect(w->notebook, "switch-page", G_CALLBACK(on_switch_before), w);
    g_signal_connect_after(w->notebook, "switch-page", G_CALLBACK(on_switch), w);

    w->status = gtk_label_new("");
    gtk_label_set_xalign(GTK_LABEL(w->status), 0);
    gtk_label_set_ellipsize(GTK_LABEL(w->status), PANGO_ELLIPSIZE_END);
    g_object_set(w->status, "margin", 4, NULL);
    gtk_box_pack_start(GTK_BOX(vbox), w->status, FALSE, FALSE, 0);

    g_signal_connect(w->window, "key-press-event", G_CALLBACK(on_key), w);
    g_signal_connect(w->window, "destroy", G_CALLBACK(on_window_destroy), w);
    gtk_widget_show_all(w->window);
    add_tab(w, dir);
}
