/* The desktop: the files of ~/Desktop as icons that can be put anywhere. Where each icon sits is
 * remembered in ~/.config/nema-files/desktop-icons.ini, so it is the same after a restart.
 * Everything is drawn in one widget; the file work (copy, move, trash, undo...) is the same code the
 * file manager windows use. */
#include "nema-files.h"

#define ICON_W    92
#define ICON_H    98
#define PIX       48
#define CELL_W    100
#define CELL_H    106
#define MARGIN    12
#define POS_GROUP "positions"

/* the fixed icons; their names hold a '/', so no real file can collide with them */
enum { SPECIAL_NONE, SPECIAL_PC, SPECIAL_HOME, SPECIAL_TRASH };

typedef struct {
    GFile     *file;
    char      *name;         /* file name: the key of the saved position */
    char      *label;        /* what is shown: the name, or a launcher's own name */
    GdkPixbuf *pix;
    gboolean   selected, is_dir;
    int        x, y;
    int        special;      /* SPECIAL_*: not a file of the Desktop folder */
} Icon;

typedef struct {
    GtkApplication *app;
    GtkWidget      *win, *area;
    GFile          *dir;
    GFileMonitor   *monitor, *trash_monitor;
    guint           rescan_id, save_id;
    GList          *icons;          /* Icon*, the last one is drawn on top */
    GKeyFile       *pos;
    GHashTable     *pending;        /* name -> "x;y": where a file dropped from outside should appear */
    Icon           *pressed;
    gboolean        press_was_selected, rubber, dragging_self;
    int             press_x, press_y, rx, ry;       /* rx, ry: current corner of the rubber band */
    Icon           *drop_target;    /* the folder under the pointer while dragging */
    GdkPixbuf      *drag_pix;
} Desk;

static const GtkTargetEntry targets[] = { { (char *)"text/uri-list", 0, 0 } };

/* ---------------------------------------------------------- positions */

static char *positions_path(void)
{
    return g_build_filename(g_get_user_config_dir(), "nema-files", "desktop-icons.ini", NULL);
}

static char *pos_key(const char *name)
{
    return g_uri_escape_string(name, NULL, TRUE);    /* any file name is a valid key this way */
}

static gboolean pos_get(Desk *d, const char *name, int *x, int *y)
{
    char *k = pos_key(name);
    char *v = g_key_file_get_string(d->pos, POS_GROUP, k, NULL);
    g_free(k);
    gboolean ok = v && sscanf(v, "%d;%d", x, y) == 2;
    g_free(v);
    return ok;
}

static gboolean save_now(gpointer data)
{
    Desk *d = data;
    d->save_id = 0;
    char *path = positions_path();
    char *dirname = g_path_get_dirname(path);
    g_mkdir_with_parents(dirname, 0700);
    GError *error = NULL;
    if (!g_key_file_save_to_file(d->pos, path, &error)) {
        g_warning("desktop icon positions not saved: %s", error->message);
        g_error_free(error);
    }
    g_free(dirname);
    g_free(path);
    return G_SOURCE_REMOVE;
}

static void save_later(Desk *d)
{
    if (!d->save_id)
        d->save_id = g_timeout_add(400, save_now, d);
}

static void pos_set(Desk *d, const char *name, int x, int y)
{
    char *k = pos_key(name);
    char *v = g_strdup_printf("%d;%d", x, y);
    g_key_file_set_string(d->pos, POS_GROUP, k, v);
    g_free(k);
    g_free(v);
    save_later(d);
}

/* ------------------------------------------------------------- icons */

static void icon_free(Icon *i)
{
    g_object_unref(i->file);
    g_free(i->name);
    g_free(i->label);
    g_clear_object(&i->pix);
    g_free(i);
}

static GdkPixbuf *load_pixbuf(GtkWidget *w, GIcon *icon, const char *thumb, const char *image_path)
{
    GdkPixbuf *pb = NULL;
    if (thumb)
        pb = gdk_pixbuf_new_from_file_at_size(thumb, PIX, PIX, NULL);
    if (!pb && image_path)
        pb = gdk_pixbuf_new_from_file_at_size(image_path, PIX, PIX, NULL);
    if (!pb && icon) {
        GtkIconInfo *ii = gtk_icon_theme_lookup_by_gicon(gtk_icon_theme_get_for_screen(gtk_widget_get_screen(w)), icon, PIX,
                                                         GTK_ICON_LOOKUP_FORCE_SIZE);
        if (ii) {
            pb = gtk_icon_info_load_icon(ii, NULL);
            g_object_unref(ii);
        }
    }
    if (!pb)
        pb = gtk_icon_theme_load_icon(gtk_icon_theme_get_for_screen(gtk_widget_get_screen(w)), "text-x-generic", PIX,
                                      GTK_ICON_LOOKUP_FORCE_SIZE, NULL);
    return pb;
}

static gboolean overlaps(Icon *a, int x, int y)
{
    return a->x < x + ICON_W && x < a->x + ICON_W && a->y < y + ICON_H && y < a->y + ICON_H;
}

static void area_size(Desk *d, int *w, int *h)
{
    *w = gtk_widget_get_allocated_width(d->area);
    *h = gtk_widget_get_allocated_height(d->area);
    if (*w < 200) *w = 1024;
    if (*h < 200) *h = 768;
}

/* columns from the top left, like the usual desktop: the first free cell */
static void auto_place(Desk *d, Icon *icon)
{
    int w, h;
    area_size(d, &w, &h);
    int rows = MAX(1, (h - MARGIN) / CELL_H);
    for (int n = 0; n < 4000; n++) {
        int x = MARGIN + (n / rows) * CELL_W, y = MARGIN + (n % rows) * CELL_H;
        gboolean free_cell = TRUE;
        for (GList *l = d->icons; l && free_cell; l = l->next)
            if (l->data != icon && ((Icon *)l->data)->x != G_MININT && overlaps(l->data, x, y))
                free_cell = FALSE;
        if (free_cell) {
            icon->x = x;
            icon->y = y;
            return;
        }
    }
    icon->x = MARGIN;
    icon->y = MARGIN;
}

static void clamp(Desk *d, Icon *i)
{
    int w, h;
    area_size(d, &w, &h);
    i->x = CLAMP(i->x, 0, MAX(0, w - ICON_W));
    i->y = CLAMP(i->y, 0, MAX(0, h - ICON_H));
}

static int icon_order(gconstpointer a, gconstpointer b)
{
    const Icon *x = a, *y = b;
    if (x->special || y->special)          /* This PC, Home, Trash come first */
        return (x->special ? x->special : 100) - (y->special ? y->special : 100);
    if (x->is_dir != y->is_dir)
        return x->is_dir ? -1 : 1;
    return g_utf8_collate(x->label, y->label);
}

static Icon *find_name(Desk *d, const char *name)
{
    for (GList *l = d->icons; l; l = l->next)
        if (!strcmp(((Icon *)l->data)->name, name))
            return l->data;
    return NULL;
}

/* NEMA_DESKTOP_SHOW="pc home trash" (environment or nema.conf); an empty value hides all three */
static char *special_wanted(void)
{
    const char *env = g_getenv("NEMA_DESKTOP_SHOW");
    if (env)
        return g_strdup(env);
    char *path = g_build_filename(g_get_user_config_dir(), "nema", "nema.conf", NULL);
    char *text = NULL, *value = NULL;
    if (g_file_get_contents(path, &text, NULL, NULL)) {
        char **lines = g_strsplit(text, "\n", -1);
        for (int k = 0; lines[k]; k++) {
            char *line = g_strstrip(lines[k]);
            if (g_str_has_prefix(line, "NEMA_DESKTOP_SHOW=")) {
                g_free(value);
                value = g_strdup(line + strlen("NEMA_DESKTOP_SHOW="));
            }
        }
        g_strfreev(lines);
    }
    g_free(text);
    g_free(path);
    return value ? value : g_strdup("pc home trash");
}

static gboolean trash_has_items(void)
{
    GFile *trash = g_file_new_for_uri("trash:///");
    GFileEnumerator *en = g_file_enumerate_children(trash, "standard::name", G_FILE_QUERY_INFO_NOFOLLOW_SYMLINKS, NULL, NULL);
    GFileInfo *first = en ? g_file_enumerator_next_file(en, NULL, NULL) : NULL;
    gboolean full = first != NULL;
    g_clear_object(&first);
    g_clear_object(&en);
    g_object_unref(trash);
    return full;
}

static void add_specials(Desk *d, GList **fresh, GList **fresh_icons, GHashTable *present)
{
    static const struct { int id; const char *word, *name, *svg, *fallback; } defs[] = {
        { SPECIAL_PC,    "pc",    "/pc",    "computer",    "computer" },
        { SPECIAL_HOME,  "home",  "/home",  "home",        "user-home" },
        { SPECIAL_TRASH, "trash", "/trash", "trash-empty", "user-trash" },
    };
    char *wanted = special_wanted();
    for (guint k = 0; k < G_N_ELEMENTS(defs); k++) {
        if (!strstr(wanted, defs[k].word))
            continue;
        Icon *i = find_name(d, defs[k].name);
        if (!i) {
            i = g_new0(Icon, 1);
            i->name = g_strdup(defs[k].name);
            i->special = defs[k].id;
            i->x = G_MININT;
            if (i->special == SPECIAL_HOME)
                i->file = g_file_new_for_path(g_get_home_dir());
            else
                i->file = g_file_new_for_uri(i->special == SPECIAL_PC ? "file:///" : "trash:///");
            *fresh_icons = g_list_append(*fresh_icons, i);
        }
        *fresh = g_list_append(*fresh, i);
        const char *svg = defs[k].svg, *fallback = defs[k].fallback;
        if (i->special == SPECIAL_TRASH && trash_has_items()) {
            svg = "trash-full";
            fallback = "user-trash-full";
        }
        g_free(i->label);
        i->label = g_strdup(i->special == SPECIAL_PC ? _("This PC") : i->special == SPECIAL_HOME ? _("Home") : _("Trash"));
        i->is_dir = TRUE;
        char *path = g_strdup_printf("%s/icons/%s.svg", NF_DATADIR, svg);
        GIcon *icon = g_themed_icon_new(fallback);
        g_clear_object(&i->pix);
        i->pix = load_pixbuf(d->area, icon, NULL, path);
        g_object_unref(icon);
        g_free(path);
        g_hash_table_add(present, i->name);
    }
    g_free(wanted);
}

/* reads the folder again: new files get a place, gone ones disappear, the rest stay where they are */
static void rescan(Desk *d)
{
    GFileEnumerator *en = g_file_enumerate_children(d->dir,
        "standard::name,standard::display-name,standard::icon,standard::content-type,standard::type,"
        "standard::is-hidden,standard::is-backup,standard::size,thumbnail::path,thumbnail::is-valid",
        G_FILE_QUERY_INFO_NONE, NULL, NULL);
    GList *fresh = NULL, *fresh_icons = NULL;
    GHashTable *present = g_hash_table_new(g_str_hash, g_str_equal);
    add_specials(d, &fresh, &fresh_icons, present);
    while (en) {
        GFileInfo *info = NULL;
        GFile *child = NULL;
        if (!g_file_enumerator_iterate(en, &info, &child, NULL, NULL) || !info)
            break;
        if (g_file_info_get_is_hidden(info) || g_file_info_get_is_backup(info))
            continue;
        const char *name = g_file_info_get_name(info);
        const char *ctype = g_file_info_get_content_type(info);
        gboolean is_dir = g_file_info_get_file_type(info) == G_FILE_TYPE_DIRECTORY;
        char *path = g_file_get_path(child);
        char *label = g_strdup(g_file_info_get_display_name(info));
        GIcon *icon = g_file_info_get_icon(info) ? g_object_ref(g_file_info_get_icon(info)) : NULL;
        if (!is_dir && path && g_str_has_suffix(path, ".desktop")) {          /* a launcher: the program's icon and name */
            GDesktopAppInfo *app = g_desktop_app_info_new_from_filename(path);
            if (app) {
                if (g_app_info_get_icon(G_APP_INFO(app))) {
                    g_clear_object(&icon);
                    icon = g_object_ref(g_app_info_get_icon(G_APP_INFO(app)));
                }
                g_free(label);
                label = g_strdup(g_app_info_get_name(G_APP_INFO(app)));
                g_object_unref(app);
            }
        }
        const char *thumb = g_file_info_get_attribute_byte_string(info, G_FILE_ATTRIBUTE_THUMBNAIL_PATH);
        gboolean small_image = !is_dir && ctype && g_str_has_prefix(ctype, "image/") && g_file_info_get_size(info) < 4 * 1024 * 1024;

        Icon *i = find_name(d, name);
        if (i) {
            fresh = g_list_append(fresh, i);       /* keeps place and selection */
        } else {
            i = g_new0(Icon, 1);
            i->name = g_strdup(name);
            i->x = G_MININT;
            i->file = g_file_dup(child);
            fresh = g_list_append(fresh, i);
            fresh_icons = g_list_append(fresh_icons, i);
        }
        g_free(i->label);
        i->label = label;
        i->is_dir = is_dir;
        g_clear_object(&i->pix);
        i->pix = load_pixbuf(d->area, icon, thumb, small_image ? path : NULL);
        g_hash_table_add(present, i->name);
        g_clear_object(&icon);
        g_free(path);
    }
    g_clear_object(&en);

    for (GList *l = d->icons; l; l = l->next)          /* gone from the folder */
        if (!g_hash_table_contains(present, ((Icon *)l->data)->name)) {
            if (l->data == d->pressed)
                d->pressed = NULL;
            if (l->data == d->drop_target)
                d->drop_target = NULL;
            icon_free(l->data);
        }
    g_list_free(d->icons);
    d->icons = fresh;
    g_hash_table_destroy(present);

    /* places for the new ones: the saved spot, the spot of a drop, or the next free cell, in name order */
    fresh_icons = g_list_sort(fresh_icons, icon_order);
    for (GList *l = fresh_icons; l; l = l->next) {
        Icon *i = l->data;
        int x, y;
        char *drop = g_hash_table_lookup(d->pending, i->name) ? g_strdup(g_hash_table_lookup(d->pending, i->name)) : NULL;
        if (drop && sscanf(drop, "%d;%d", &x, &y) == 2) {
            i->x = x;
            i->y = y;
            clamp(d, i);
            pos_set(d, i->name, i->x, i->y);
            g_hash_table_remove(d->pending, i->name);
        } else if (pos_get(d, i->name, &x, &y)) {
            i->x = x;
            i->y = y;
        }
        g_free(drop);
    }
    for (GList *l = fresh_icons; l; l = l->next) {
        Icon *i = l->data;
        if (i->x == G_MININT) {
            auto_place(d, i);
            pos_set(d, i->name, i->x, i->y);     /* saved at once, so a later move of another icon cannot change it */
        }
    }
    g_list_free(fresh_icons);
    for (GList *l = d->icons; l; l = l->next)
        clamp(d, l->data);
    gtk_widget_queue_draw(d->area);
}

static gboolean rescan_idle(gpointer data)
{
    Desk *d = data;
    d->rescan_id = 0;
    rescan(d);
    return G_SOURCE_REMOVE;
}

static void rescan_later(Desk *d)
{
    if (!d->rescan_id)
        d->rescan_id = g_timeout_add(120, rescan_idle, d);
}

static void on_monitor(GFileMonitor *m, GFile *f, GFile *o, GFileMonitorEvent e, Desk *d)
{
    (void)m; (void)f; (void)o; (void)e;
    rescan_later(d);
}

/* ------------------------------------------------------------- drawing */

static void round_rect(cairo_t *cr, double x, double y, double w, double h, double r)
{
    cairo_new_sub_path(cr);
    cairo_arc(cr, x + w - r, y + r, r, -G_PI / 2, 0);
    cairo_arc(cr, x + w - r, y + h - r, r, 0, G_PI / 2);
    cairo_arc(cr, x + r, y + h - r, r, G_PI / 2, G_PI);
    cairo_arc(cr, x + r, y + r, r, G_PI, 3 * G_PI / 2);
    cairo_close_path(cr);
}

static gboolean on_draw(GtkWidget *w, cairo_t *cr, Desk *d)
{
    for (GList *l = d->icons; l; l = l->next) {
        Icon *i = l->data;
        if (i->selected || i == d->drop_target) {
            round_rect(cr, i->x + 1, i->y + 1, ICON_W - 2, ICON_H - 2, 6);
            if (i->selected)
                cairo_set_source_rgba(cr, 0.21, 0.52, 0.89, 0.55);
            else
                cairo_set_source_rgba(cr, 1, 1, 1, 0.25);
            cairo_fill_preserve(cr);
            cairo_set_source_rgba(cr, 0.21, 0.52, 0.89, 0.9);
            cairo_set_line_width(cr, i == d->drop_target ? 2 : 1);
            cairo_stroke(cr);
        }
        if (i->pix) {
            gdk_cairo_set_source_pixbuf(cr, i->pix, i->x + (ICON_W - gdk_pixbuf_get_width(i->pix)) / 2.0,
                                        i->y + 6 + (PIX - gdk_pixbuf_get_height(i->pix)) / 2.0);
            cairo_paint(cr);
        }
        PangoLayout *lay = gtk_widget_create_pango_layout(w, i->label);
        pango_layout_set_width(lay, (ICON_W - 6) * PANGO_SCALE);
        pango_layout_set_height(lay, -2);                    /* two lines at most */
        pango_layout_set_wrap(lay, PANGO_WRAP_WORD_CHAR);
        pango_layout_set_ellipsize(lay, PANGO_ELLIPSIZE_END);
        pango_layout_set_alignment(lay, PANGO_ALIGN_CENTER);
        cairo_move_to(cr, i->x + 4, i->y + 6 + PIX + 5);
        cairo_set_source_rgba(cr, 0, 0, 0, 0.85);            /* shadow, so the name reads on any picture */
        pango_cairo_show_layout(cr, lay);
        cairo_move_to(cr, i->x + 3, i->y + 6 + PIX + 4);
        cairo_set_source_rgb(cr, 1, 1, 1);
        pango_cairo_show_layout(cr, lay);
        g_object_unref(lay);
    }
    if (d->rubber) {
        int x = MIN(d->press_x, d->rx), y = MIN(d->press_y, d->ry), rw = abs(d->rx - d->press_x), rh = abs(d->ry - d->press_y);
        cairo_rectangle(cr, x + 0.5, y + 0.5, rw, rh);
        cairo_set_source_rgba(cr, 0.21, 0.52, 0.89, 0.25);
        cairo_fill_preserve(cr);
        cairo_set_source_rgba(cr, 0.21, 0.52, 0.89, 0.9);
        cairo_set_line_width(cr, 1);
        cairo_stroke(cr);
    }
    return FALSE;
}

/* -------------------------------------------------------- selection */

static Icon *icon_at(Desk *d, int x, int y)
{
    Icon *hit = NULL;
    for (GList *l = d->icons; l; l = l->next) {            /* the last one is on top */
        Icon *i = l->data;
        if (x >= i->x && x < i->x + ICON_W && y >= i->y && y < i->y + ICON_H)
            hit = i;
    }
    return hit;
}

static void select_only(Desk *d, Icon *keep)
{
    for (GList *l = d->icons; l; l = l->next)
        ((Icon *)l->data)->selected = l->data == keep;
    gtk_widget_queue_draw(d->area);
}

static GList *sel_files(Desk *d)
{
    GList *out = NULL;
    for (GList *l = d->icons; l; l = l->next)
        if (((Icon *)l->data)->selected && !((Icon *)l->data)->special)
            out = g_list_append(out, g_object_ref(((Icon *)l->data)->file));
    return out;
}

static guint sel_count(Desk *d)
{
    guint n = 0;
    for (GList *l = d->icons; l; l = l->next)
        n += ((Icon *)l->data)->selected;
    return n;
}

static Icon *sel_single_dir(Desk *d)
{
    Icon *only = NULL;
    for (GList *l = d->icons; l; l = l->next)
        if (((Icon *)l->data)->selected) {
            if (only)
                return NULL;
            only = l->data;
        }
    return only && only->is_dir && !only->special ? only : NULL;
}

/* the selection is exactly one fixed icon, or only fixed icons: the first of them */
static Icon *sel_only_special(Desk *d)
{
    Icon *first = NULL;
    for (GList *l = d->icons; l; l = l->next) {
        Icon *i = l->data;
        if (!i->selected)
            continue;
        if (!i->special)
            return NULL;
        if (!first)
            first = i;
    }
    return first;
}

static gboolean accepts_drop(Icon *i)
{
    return i->is_dir && i->special != SPECIAL_PC;
}

static void raise_icon(Desk *d, Icon *i)
{
    d->icons = g_list_remove(d->icons, i);
    d->icons = g_list_append(d->icons, i);
}

/* ------------------------------------------------------------ actions */

static void open_icon(Desk *d, Icon *i)
{
    char *path = g_file_get_path(i->file);
    if (i->special || i->is_dir) {
        nf_window_new(d->app, i->file);
    } else {
        GDesktopAppInfo *app = path && g_str_has_suffix(path, ".desktop") ? g_desktop_app_info_new_from_filename(path) : NULL;
        GError *error = NULL;
        if (app) {
            if (!g_app_info_launch(G_APP_INFO(app), NULL, NULL, &error))
                nf_error(GTK_WINDOW(d->win), _("Cannot start the program"), error->message);
            g_object_unref(app);
        } else {
            char *uri = g_file_get_uri(i->file);
            if (!gtk_show_uri_on_window(GTK_WINDOW(d->win), uri, GDK_CURRENT_TIME, &error))
                nf_error(GTK_WINDOW(d->win), _("Cannot open the file"), error->message);
            g_free(uri);
        }
        g_clear_error(&error);
    }
    g_free(path);
}

static void open_with(Desk *d, Icon *i)
{
    GFileInfo *info = g_file_query_info(i->file, G_FILE_ATTRIBUTE_STANDARD_CONTENT_TYPE, G_FILE_QUERY_INFO_NONE, NULL, NULL);
    const char *ct = info ? g_file_info_get_content_type(info) : "application/octet-stream";
    GtkWidget *dlg = gtk_app_chooser_dialog_new_for_content_type(GTK_WINDOW(d->win), GTK_DIALOG_MODAL, ct);
    if (gtk_dialog_run(GTK_DIALOG(dlg)) == GTK_RESPONSE_OK) {
        GAppInfo *ai = gtk_app_chooser_get_app_info(GTK_APP_CHOOSER(dlg));
        if (ai) {
            GList *one = g_list_append(NULL, i->file);
            GError *error = NULL;
            if (!g_app_info_launch(ai, one, NULL, &error))
                nf_error(GTK_WINDOW(d->win), _("Cannot open the file"), error->message);
            g_clear_error(&error);
            g_list_free(one);
            g_object_unref(ai);
        }
    }
    gtk_widget_destroy(dlg);
    g_clear_object(&info);
}

static void create_item(Desk *d, gboolean folder)
{
    char *name = nf_ask_name(GTK_WINDOW(d->win), folder ? _("New folder") : _("New file"), folder ? _("New folder") : _("New file"));
    if (!name)
        return;
    GFile *f = g_file_get_child(d->dir, name);
    GError *error = NULL;
    gboolean ok;
    if (folder) {
        ok = g_file_make_directory(f, NULL, &error);
    } else {
        GFileOutputStream *o = g_file_create(f, G_FILE_CREATE_NONE, NULL, &error);
        ok = o != NULL;
        if (o)
            g_object_unref(o);
    }
    if (ok)
        nf_undo_push_created(f);
    else
        nf_error(GTK_WINDOW(d->win), folder ? _("Cannot create the folder") : _("Cannot create the file"), error->message);
    g_clear_error(&error);
    g_object_unref(f);
    g_free(name);
}

static void rename_selected(Desk *d)
{
    GList *sel = sel_files(d);
    if (sel && sel->next) {
        nf_batch_rename(GTK_WINDOW(d->win), sel);
    } else if (sel) {
        char *old = g_file_get_basename(sel->data);
        char *name = nf_ask_name(GTK_WINDOW(d->win), _("Rename"), old);
        if (name && strcmp(name, old)) {
            GError *error = NULL;
            GFile *renamed = g_file_set_display_name(sel->data, name, NULL, &error);
            if (renamed) {
                int x, y;
                char *nn = g_file_get_basename(renamed);
                if (pos_get(d, old, &x, &y))        /* the icon stays where it is */
                    pos_set(d, nn, x, y);
                g_free(nn);
                nf_undo_push_rename(renamed, sel->data);
                g_object_unref(renamed);
            } else {
                nf_error(GTK_WINDOW(d->win), _("Cannot rename"), error->message);
                g_clear_error(&error);
            }
        }
        g_free(name);
        g_free(old);
    }
    g_list_free_full(sel, g_object_unref);
}

static void arrange(Desk *d)
{
    GList *sorted = g_list_sort(g_list_copy(d->icons), icon_order);
    for (GList *l = d->icons; l; l = l->next)
        ((Icon *)l->data)->x = G_MININT;
    for (GList *l = sorted; l; l = l->next) {
        Icon *i = l->data;
        auto_place(d, i);
        pos_set(d, i->name, i->x, i->y);
    }
    g_list_free(sorted);
    gtk_widget_queue_draw(d->area);
}

static void run_cmd(Desk *d, const char *cmd)
{
    GtkWindow *win = GTK_WINDOW(d->win);
    GList *sel = sel_files(d);
    Icon *dir_icon = sel_single_dir(d);
    if (!strcmp(cmd, "open")) {
        for (GList *l = d->icons; l; l = l->next)
            if (((Icon *)l->data)->selected)
                open_icon(d, l->data);
    } else if (!strcmp(cmd, "openwith")) {
        for (GList *l = d->icons; l; l = l->next)
            if (((Icon *)l->data)->selected && !((Icon *)l->data)->special) {
                open_with(d, l->data);
                break;
            }
    } else if (!strcmp(cmd, "copy") || !strcmp(cmd, "cut")) {
        if (sel)
            nf_clipboard_set(sel, !strcmp(cmd, "cut"));
    } else if (!strcmp(cmd, "paste")) {
        nf_clipboard_paste(win, d->dir);
    } else if (!strcmp(cmd, "pasteinto")) {
        if (dir_icon)
            nf_clipboard_paste(win, dir_icon->file);
    } else if (!strcmp(cmd, "rename")) {
        rename_selected(d);
    } else if (!strcmp(cmd, "trash")) {
        if (sel)
            nf_ops_start(win, NF_TRASH, sel, NULL);
    } else if (!strcmp(cmd, "delete")) {
        if (sel) {
            GtkWidget *q = gtk_message_dialog_new(win, GTK_DIALOG_MODAL, GTK_MESSAGE_WARNING, GTK_BUTTONS_NONE, "%s",
                                                  _("Delete the selected items permanently?"));
            gtk_message_dialog_format_secondary_text(GTK_MESSAGE_DIALOG(q), "%s", _("This cannot be undone."));
            gtk_dialog_add_buttons(GTK_DIALOG(q), _("_Cancel"), GTK_RESPONSE_CANCEL, _("_Delete"), GTK_RESPONSE_OK, NULL);
            gtk_dialog_set_default_response(GTK_DIALOG(q), GTK_RESPONSE_CANCEL);
            if (gtk_dialog_run(GTK_DIALOG(q)) == GTK_RESPONSE_OK)
                nf_ops_start(win, NF_DELETE, sel, NULL);
            gtk_widget_destroy(q);
        }
    } else if (!strcmp(cmd, "properties")) {
        Icon *fixed = sel_only_special(d);
        nf_properties(win, fixed ? fixed->file : sel ? sel->data : d->dir);
    } else if (!strcmp(cmd, "emptytrash")) {
        nf_empty_trash(win);
    } else if (!strcmp(cmd, "newfolder")) {
        create_item(d, TRUE);
    } else if (!strcmp(cmd, "newfile")) {
        create_item(d, FALSE);
    } else if (!strcmp(cmd, "selectall")) {
        for (GList *l = d->icons; l; l = l->next)
            ((Icon *)l->data)->selected = TRUE;
        gtk_widget_queue_draw(d->area);
    } else if (!strcmp(cmd, "undo")) {
        nf_ops_undo(win);
    } else if (!strcmp(cmd, "redo")) {
        nf_ops_redo(win);
    } else if (!strcmp(cmd, "terminal")) {
        GFile *t = dir_icon ? dir_icon->file : d->dir;
        char *p = g_file_get_path(t);
        if (p)
            nf_spawn_terminal(win, p);
        g_free(p);
    } else if (!strcmp(cmd, "settings")) {
        GError *err = NULL;
        if (!g_spawn_command_line_async("nema-settings", &err)) {
            nf_error(win, _("Cannot open Settings"), err->message);
            g_error_free(err);
        }
    } else if (!strcmp(cmd, "compress")) {
        if (sel)
            nf_archive_compress(win, sel, d->dir);
    } else if (!strcmp(cmd, "extract")) {
        for (GList *l = sel; l; l = l->next)
            nf_archive_extract(win, l->data, d->dir);
    } else if (!strcmp(cmd, "copypath")) {
        GString *s = g_string_new(NULL);
        for (GList *l = sel; l; l = l->next) {
            char *p = g_file_get_path(l->data);
            g_string_append_printf(s, "%s%s", s->len ? "\n" : "", p ? p : "");
            g_free(p);
        }
        if (s->len)
            gtk_clipboard_set_text(gtk_clipboard_get(GDK_SELECTION_CLIPBOARD), s->str, -1);
        g_string_free(s, TRUE);
    } else if (!strcmp(cmd, "arrange")) {
        arrange(d);
    } else if (!strcmp(cmd, "reload")) {
        rescan(d);
    }
    g_list_free_full(sel, g_object_unref);
}

/* ---------------------------------------------------------------- menu */

typedef struct { Desk *d; char *cmd; } MenuCmd;

static void on_menu_item(GtkMenuItem *item, MenuCmd *m)
{
    (void)item;
    run_cmd(m->d, m->cmd);
}

static void menu_cmd_free(gpointer data, GClosure *c)
{
    (void)c;
    MenuCmd *m = data;
    g_free(m->cmd);
    g_free(m);
}

static GtkWidget *add_item(Desk *d, GtkWidget *menu, const char *label, const char *cmd, gboolean sensitive)
{
    GtkWidget *it = label ? gtk_menu_item_new_with_label(label) : gtk_separator_menu_item_new();
    if (label) {
        MenuCmd *m = g_new0(MenuCmd, 1);
        m->d = d;
        m->cmd = g_strdup(cmd);
        g_signal_connect_data(it, "activate", G_CALLBACK(on_menu_item), m, menu_cmd_free, 0);
        gtk_widget_set_sensitive(it, sensitive);
    }
    gtk_menu_shell_append(GTK_MENU_SHELL(menu), it);
    return it;
}

static gboolean destroy_idle(gpointer menu)
{
    gtk_widget_destroy(GTK_WIDGET(menu));
    return G_SOURCE_REMOVE;
}

static void on_menu_done(GtkMenuShell *m, gpointer data)
{
    (void)data;
    g_idle_add(destroy_idle, m);
}

static void show_menu(Desk *d, GdkEvent *e)
{
    GtkWidget *m = gtk_menu_new();
    guint n = sel_count(d);
    Icon *dir_icon = sel_single_dir(d);
    Icon *fixed = sel_only_special(d);
    if (fixed) {
        add_item(d, m, _("Open"), "open", TRUE);
        if (fixed->special == SPECIAL_TRASH)
            add_item(d, m, _("Empty Trash"), "emptytrash", trash_has_items());
        if (fixed->special != SPECIAL_TRASH) {
            add_item(d, m, NULL, NULL, FALSE);
            add_item(d, m, _("Properties"), "properties", TRUE);
        }
        g_signal_connect(m, "selection-done", G_CALLBACK(on_menu_done), NULL);
        gtk_widget_show_all(m);
        gtk_menu_popup_at_pointer(GTK_MENU(m), e);
        return;
    }
    if (n) {
        gboolean one_archive = FALSE;
        if (n == 1) {
            GList *sel = sel_files(d);
            GFileInfo *info = g_file_query_info(sel->data, G_FILE_ATTRIBUTE_STANDARD_CONTENT_TYPE, G_FILE_QUERY_INFO_NONE, NULL, NULL);
            char *bn = g_file_get_basename(sel->data);
            one_archive = !dir_icon && nf_archive_is_archive(info ? g_file_info_get_content_type(info) : NULL, bn);
            g_free(bn);
            g_clear_object(&info);
            g_list_free_full(sel, g_object_unref);
        }
        add_item(d, m, _("Open"), "open", TRUE);
        add_item(d, m, _("Open with…"), "openwith", n == 1 && !dir_icon);
        add_item(d, m, _("Open terminal here"), "terminal", dir_icon != NULL);
        add_item(d, m, NULL, NULL, FALSE);
        add_item(d, m, _("Cut"), "cut", TRUE);
        add_item(d, m, _("Copy"), "copy", TRUE);
        if (dir_icon)
            add_item(d, m, _("Paste into folder"), "pasteinto", TRUE);
        add_item(d, m, _("Rename…"), "rename", TRUE);
        add_item(d, m, _("Copy path"), "copypath", TRUE);
        add_item(d, m, NULL, NULL, FALSE);
        add_item(d, m, _("Compress…"), "compress", TRUE);
        if (one_archive)
            add_item(d, m, _("Extract here"), "extract", TRUE);
        add_item(d, m, NULL, NULL, FALSE);
        add_item(d, m, _("Move to trash"), "trash", TRUE);
        add_item(d, m, _("Delete permanently"), "delete", TRUE);
    } else {
        add_item(d, m, _("New folder…"), "newfolder", TRUE);
        add_item(d, m, _("New file…"), "newfile", TRUE);
        add_item(d, m, NULL, NULL, FALSE);
        add_item(d, m, _("Paste"), "paste", TRUE);
        const char *u = nf_undo_label(), *r = nf_redo_label();
        char *ut = u ? g_strdup_printf(_("Undo: %s"), u) : g_strdup(_("Undo"));
        char *rt = r ? g_strdup_printf(_("Redo: %s"), r) : g_strdup(_("Redo"));
        add_item(d, m, ut, "undo", u != NULL);
        add_item(d, m, rt, "redo", r != NULL);
        g_free(ut);
        g_free(rt);
        add_item(d, m, _("Select all"), "selectall", TRUE);
        add_item(d, m, NULL, NULL, FALSE);
        add_item(d, m, _("Arrange icons by name"), "arrange", TRUE);
        add_item(d, m, _("Open terminal here"), "terminal", TRUE);
    }
    add_item(d, m, NULL, NULL, FALSE);
    {   /* the .action files (Open as Administrator, ...), the same ones the file windows show */
        GList *asel = sel_files(d);
        if (nf_actions_append(m, GTK_WINDOW(d->win), asel, d->dir))
            add_item(d, m, NULL, NULL, FALSE);
        g_list_free_full(asel, g_object_unref);
    }
    if (!n) {   /* Settings: only when the Nema settings application is installed */
        char *ns = g_find_program_in_path("nema-settings");
        if (ns) {
            add_item(d, m, _("Settings"), "settings", TRUE);
            add_item(d, m, NULL, NULL, FALSE);
            g_free(ns);
        }
    }
    add_item(d, m, _("Properties"), "properties", TRUE);
    g_signal_connect(m, "selection-done", G_CALLBACK(on_menu_done), NULL);
    gtk_widget_show_all(m);
    gtk_menu_popup_at_pointer(GTK_MENU(m), e);
}

/* ------------------------------------------------------------- mouse */

static gboolean on_press(GtkWidget *w, GdkEventButton *e, Desk *d)
{
    gtk_widget_grab_focus(w);
    gboolean ctrl = e->state & (GDK_CONTROL_MASK | GDK_SHIFT_MASK);
    Icon *i = icon_at(d, (int)e->x, (int)e->y);
    if (e->button == 3) {
        if (i && !i->selected)
            select_only(d, i);
        else if (!i)
            select_only(d, NULL);
        show_menu(d, (GdkEvent *)e);
        return TRUE;
    }
    if (e->button != 1)
        return FALSE;
    if (e->type == GDK_2BUTTON_PRESS) {
        if (i) {
            select_only(d, i);
            open_icon(d, i);
        }
        return TRUE;
    }
    if (e->type != GDK_BUTTON_PRESS)
        return TRUE;
    d->press_x = (int)e->x;
    d->press_y = (int)e->y;
    d->pressed = i;
    d->press_was_selected = i && i->selected;
    if (i) {
        if (ctrl) {
            i->selected = !i->selected;
            d->pressed = NULL;          /* a click with Ctrl only toggles */
        } else if (!i->selected) {
            select_only(d, i);
        }
    } else {
        if (!ctrl)
            select_only(d, NULL);
        d->rubber = TRUE;
        d->rx = d->press_x;
        d->ry = d->press_y;
    }
    gtk_widget_queue_draw(w);
    return TRUE;
}

static void begin_drag(Desk *d, GdkEvent *e, int x, int y)
{
    Icon *i = d->pressed;
    d->pressed = NULL;
    d->dragging_self = TRUE;
    g_clear_object(&d->drag_pix);
    if (i->pix)
        d->drag_pix = g_object_ref(i->pix);
    GtkTargetList *tl = gtk_target_list_new(targets, 1);
    gtk_drag_begin_with_coordinates(d->area, tl, GDK_ACTION_COPY | GDK_ACTION_MOVE, 1, e, x, y);
    gtk_target_list_unref(tl);
}

static gboolean on_motion(GtkWidget *w, GdkEventMotion *e, Desk *d)
{
    (void)w;
    if (d->rubber) {
        d->rx = (int)e->x;
        d->ry = (int)e->y;
        int x0 = MIN(d->press_x, d->rx), y0 = MIN(d->press_y, d->ry), x1 = MAX(d->press_x, d->rx), y1 = MAX(d->press_y, d->ry);
        gboolean ctrl = e->state & (GDK_CONTROL_MASK | GDK_SHIFT_MASK);
        for (GList *l = d->icons; l; l = l->next) {
            Icon *i = l->data;
            gboolean hit = i->x < x1 && x0 < i->x + ICON_W && i->y < y1 && y0 < i->y + ICON_H;
            if (hit)
                i->selected = TRUE;
            else if (!ctrl)
                i->selected = FALSE;
        }
        gtk_widget_queue_draw(d->area);
    } else if (d->pressed && (e->state & GDK_BUTTON1_MASK) &&
               gtk_drag_check_threshold(d->area, d->press_x, d->press_y, (int)e->x, (int)e->y)) {
        begin_drag(d, (GdkEvent *)e, (int)e->x, (int)e->y);
    }
    return TRUE;
}

static gboolean on_release(GtkWidget *w, GdkEventButton *e, Desk *d)
{
    (void)e;
    if (d->pressed && d->press_was_selected)     /* a plain click on one of several selected: only that one */
        select_only(d, d->pressed);
    d->pressed = NULL;
    d->rubber = FALSE;
    gtk_widget_queue_draw(w);
    return TRUE;
}

/* ------------------------------------------------------ drag and drop */

static gboolean on_drag_motion(GtkWidget *w, GdkDragContext *ctx, int x, int y, guint time, Desk *d)
{
    Icon *over = icon_at(d, x, y);
    if (over && (!accepts_drop(over) || (d->dragging_self && over->selected)))
        over = NULL;
    if (over != d->drop_target) {
        d->drop_target = over;
        gtk_widget_queue_draw(w);
    }
    GdkDragAction act = nf_drag_action(w, ctx);
    if (d->dragging_self && !over)
        act = GDK_ACTION_MOVE;                 /* only repositioning */
    if (over && over->special == SPECIAL_TRASH)
        act = GDK_ACTION_MOVE;
    gdk_drag_status(ctx, act, time);
    return TRUE;
}

static void on_drag_leave(GtkWidget *w, GdkDragContext *ctx, guint time, Desk *d)
{
    (void)ctx; (void)time;
    d->drop_target = NULL;
    gtk_widget_queue_draw(w);
}

static void on_drag_begin(GtkWidget *w, GdkDragContext *ctx, Desk *d)
{
    (void)w;
    if (d->drag_pix)
        gtk_drag_set_icon_pixbuf(ctx, d->drag_pix, gdk_pixbuf_get_width(d->drag_pix) / 2, gdk_pixbuf_get_height(d->drag_pix) / 2);
}

static void on_drag_end(GtkWidget *w, GdkDragContext *ctx, Desk *d)
{
    (void)ctx;
    d->dragging_self = FALSE;
    d->drop_target = NULL;
    gtk_widget_queue_draw(w);
}

static void on_drag_data_get(GtkWidget *w, GdkDragContext *ctx, GtkSelectionData *sel, guint info, guint time, Desk *d)
{
    (void)w; (void)ctx; (void)info; (void)time;
    GList *files = sel_files(d);
    char **uris = g_new0(char *, g_list_length(files) + 1);
    int n = 0;
    for (GList *l = files; l; l = l->next)
        uris[n++] = g_file_get_uri(l->data);
    gtk_selection_data_set_uris(sel, uris);
    g_strfreev(uris);
    g_list_free_full(files, g_object_unref);
}

/* put the selected icons where the pointer let go of them */
static void reposition(Desk *d, int x, int y)
{
    int dx = x - d->press_x, dy = y - d->press_y;
    for (GList *l = g_list_copy(d->icons); l; l = g_list_delete_link(l, l)) {
        Icon *i = l->data;
        if (!i->selected)
            continue;
        i->x += dx;
        i->y += dy;
        clamp(d, i);
        raise_icon(d, i);
        pos_set(d, i->name, i->x, i->y);
    }
    gtk_widget_queue_draw(d->area);
}

static gboolean on_drag_drop(GtkWidget *w, GdkDragContext *ctx, int x, int y, guint time, Desk *d)
{
    Icon *over = icon_at(d, x, y);
    if (over && (!accepts_drop(over) || (d->dragging_self && over->selected)))
        over = NULL;
    if (d->dragging_self) {
        GdkDragAction act = nf_drag_action(w, ctx);
        GList *files = over ? sel_files(d) : NULL;    /* never holds This PC, Home or Trash */
        if (!files)
            reposition(d, x, y);
        else if (over->special == SPECIAL_TRASH)
            nf_ops_start(GTK_WINDOW(d->win), NF_TRASH, files, NULL);
        else
            nf_ops_start(GTK_WINDOW(d->win), act == GDK_ACTION_COPY ? NF_COPY : NF_MOVE, files, over->file);
        g_list_free_full(files, g_object_unref);
        d->drop_target = NULL;
        gtk_drag_finish(ctx, TRUE, FALSE, time);
        return TRUE;
    }
    GdkAtom target = gdk_atom_intern("text/uri-list", FALSE);
    gtk_drag_get_data(w, ctx, target, time);
    return TRUE;
}

static void on_drag_received(GtkWidget *w, GdkDragContext *ctx, int x, int y, GtkSelectionData *sel, guint info, guint time, Desk *d)
{
    (void)info;
    char **uris = gtk_selection_data_get_uris(sel);
    gboolean ok = FALSE;
    if (uris && *uris) {
        GList *files = NULL;
        for (int k = 0; uris[k]; k++)
            files = g_list_append(files, g_file_new_for_uri(uris[k]));
        Icon *over = icon_at(d, x, y);
        if (over && !accepts_drop(over))
            over = NULL;
        GFile *dest = over ? over->file : d->dir;
        if (!over) {      /* the icons appear where they were dropped */
            int k = 0;
            for (GList *l = files; l; l = l->next, k++) {
                char *name = g_file_get_basename(l->data);
                char *where = g_strdup_printf("%d;%d", x - ICON_W / 2 + (k % 4) * CELL_W, y - 20 + (k / 4) * CELL_H);
                g_hash_table_replace(d->pending, name, where);
            }
        }
        GdkDragAction act = nf_drag_action(w, ctx);
        if (over && over->special == SPECIAL_TRASH)
            nf_ops_start(GTK_WINDOW(d->win), NF_TRASH, files, NULL);
        else
            nf_ops_start(GTK_WINDOW(d->win), act == GDK_ACTION_COPY ? NF_COPY : NF_MOVE, files, dest);
        g_list_free_full(files, g_object_unref);
        ok = TRUE;
    }
    g_strfreev(uris);
    d->drop_target = NULL;
    gtk_drag_finish(ctx, ok, FALSE, time);
}

/* ------------------------------------------------------------ keyboard */

static gboolean on_key(GtkWidget *w, GdkEventKey *e, Desk *d)
{
    (void)w;
    guint key = gdk_keyval_to_lower(e->keyval);
    guint mods = e->state & (GDK_CONTROL_MASK | GDK_SHIFT_MASK | GDK_MOD1_MASK);
    const char *cmd = NULL;
    if (mods == GDK_CONTROL_MASK) {
        switch (key) {
        case GDK_KEY_c: cmd = "copy"; break;
        case GDK_KEY_x: cmd = "cut"; break;
        case GDK_KEY_v: cmd = "paste"; break;
        case GDK_KEY_a: cmd = "selectall"; break;
        case GDK_KEY_z: cmd = "undo"; break;
        case GDK_KEY_y: cmd = "redo"; break;
        }
    } else if (mods == (GDK_CONTROL_MASK | GDK_SHIFT_MASK)) {
        if (key == GDK_KEY_z) cmd = "redo";
        if (key == GDK_KEY_n) cmd = "newfolder";
    } else if (mods == 0) {
        switch (key) {
        case GDK_KEY_Delete: cmd = "trash"; break;
        case GDK_KEY_F2: cmd = "rename"; break;
        case GDK_KEY_F5: cmd = "reload"; break;
        case GDK_KEY_Return: case GDK_KEY_KP_Enter: cmd = "open"; break;
        case GDK_KEY_Escape: select_only(d, NULL); return TRUE;
        }
    } else if (mods == GDK_SHIFT_MASK && key == GDK_KEY_Delete) {
        cmd = "delete";
    } else if (mods == GDK_MOD1_MASK && (key == GDK_KEY_Return || key == GDK_KEY_KP_Enter)) {
        cmd = "properties";
    }
    if (!cmd)
        return FALSE;
    run_cmd(d, cmd);
    return TRUE;
}

/* ------------------------------------------------------------- window */

static void on_size(GtkWidget *w, GdkRectangle *a, Desk *d)
{
    (void)w; (void)a;
    for (GList *l = d->icons; l; l = l->next)
        clamp(d, l->data);
}

static void style_window(Desk *d)
{
    GdkScreen *screen = gtk_widget_get_screen(d->win);
    gtk_style_context_add_class(gtk_widget_get_style_context(d->win), "nf-desktop");
    GString *css = g_string_new(NULL);
    GdkVisual *rgba = gdk_screen_get_rgba_visual(screen);
    if (rgba && gdk_screen_is_composited(screen)) {
        gtk_widget_set_visual(d->win, rgba);       /* the window manager's wallpaper shows through */
        gtk_widget_set_app_paintable(d->win, TRUE);
        g_string_append(css, ".nf-desktop { background: transparent; }\n");
    } else {
        /* without a compositor a window cannot be transparent: paint a picture, or plain blue */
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

/* ~/Desktop (made if it is missing) shown as the desktop */
void nf_desktop_new(GtkApplication *app)
{
    Desk *d = g_new0(Desk, 1);
    d->app = app;
    d->pending = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, g_free);
    d->pos = g_key_file_new();
    char *pp = positions_path();
    g_key_file_load_from_file(d->pos, pp, G_KEY_FILE_NONE, NULL);
    g_free(pp);

    const char *special = g_get_user_special_dir(G_USER_DIRECTORY_DESKTOP);
    char *path = special ? g_strdup(special) : g_build_filename(g_get_home_dir(), "Desktop", NULL);
    g_mkdir_with_parents(path, 0755);
    d->dir = g_file_new_for_path(path);
    g_free(path);

    d->win = gtk_application_window_new(app);
    GdkDisplay *disp = gdk_display_get_default();
    GdkMonitor *mon = gdk_display_get_primary_monitor(disp) ? gdk_display_get_primary_monitor(disp) : gdk_display_get_monitor(disp, 0);
    GdkRectangle geo;
    gdk_monitor_get_geometry(mon, &geo);
    gtk_window_set_decorated(GTK_WINDOW(d->win), FALSE);
    gtk_window_set_type_hint(GTK_WINDOW(d->win), GDK_WINDOW_TYPE_HINT_DESKTOP);
    gtk_window_set_skip_taskbar_hint(GTK_WINDOW(d->win), TRUE);
    gtk_window_set_skip_pager_hint(GTK_WINDOW(d->win), TRUE);
    gtk_window_set_title(GTK_WINDOW(d->win), "Nema Desktop");
    gtk_window_set_default_size(GTK_WINDOW(d->win), geo.width, geo.height);
    gtk_window_move(GTK_WINDOW(d->win), geo.x, geo.y);
    gtk_window_stick(GTK_WINDOW(d->win));
    style_window(d);

    d->area = gtk_drawing_area_new();
    gtk_widget_set_can_focus(d->area, TRUE);
    gtk_widget_add_events(d->area, GDK_BUTTON_PRESS_MASK | GDK_BUTTON_RELEASE_MASK | GDK_POINTER_MOTION_MASK | GDK_BUTTON1_MOTION_MASK);
    gtk_container_add(GTK_CONTAINER(d->win), d->area);
    g_signal_connect(d->area, "draw", G_CALLBACK(on_draw), d);
    g_signal_connect(d->area, "button-press-event", G_CALLBACK(on_press), d);
    g_signal_connect(d->area, "button-release-event", G_CALLBACK(on_release), d);
    g_signal_connect(d->area, "motion-notify-event", G_CALLBACK(on_motion), d);
    g_signal_connect(d->area, "size-allocate", G_CALLBACK(on_size), d);
    g_signal_connect(d->win, "key-press-event", G_CALLBACK(on_key), d);

    gtk_drag_dest_set(d->area, 0, targets, 1, GDK_ACTION_COPY | GDK_ACTION_MOVE);
    g_signal_connect(d->area, "drag-motion", G_CALLBACK(on_drag_motion), d);
    g_signal_connect(d->area, "drag-leave", G_CALLBACK(on_drag_leave), d);
    g_signal_connect(d->area, "drag-drop", G_CALLBACK(on_drag_drop), d);
    g_signal_connect(d->area, "drag-data-received", G_CALLBACK(on_drag_received), d);
    g_signal_connect(d->area, "drag-begin", G_CALLBACK(on_drag_begin), d);
    g_signal_connect(d->area, "drag-end", G_CALLBACK(on_drag_end), d);
    g_signal_connect(d->area, "drag-data-get", G_CALLBACK(on_drag_data_get), d);

    gtk_widget_show_all(d->win);
    gtk_window_set_keep_below(GTK_WINDOW(d->win), TRUE);

    d->monitor = g_file_monitor_directory(d->dir, G_FILE_MONITOR_NONE, NULL, NULL);
    if (d->monitor)
        g_signal_connect(d->monitor, "changed", G_CALLBACK(on_monitor), d);
    GFile *trash = g_file_new_for_uri("trash:///");     /* the trash icon shows empty or full */
    d->trash_monitor = g_file_monitor_directory(trash, G_FILE_MONITOR_NONE, NULL, NULL);
    if (d->trash_monitor)
        g_signal_connect(d->trash_monitor, "changed", G_CALLBACK(on_monitor), d);
    g_object_unref(trash);
    rescan(d);
    gtk_widget_grab_focus(d->area);
}
