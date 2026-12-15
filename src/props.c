/* Properties window: details, folder size (measured in the background), permissions. */
#include "nema-files.h"
#include <unistd.h>

typedef struct {
    GFile     *file;
    guint32    mode;
    GtkWidget *bits[9];     /* owner, group, others x read, write, execute */
    gboolean   editable;
} Props;

static void props_free(Props *p)
{
    g_object_unref(p->file);
    g_free(p);
}

static void on_measured(GObject *src, GAsyncResult *res, gpointer data)
{
    GtkWidget *label = data;               /* we hold a reference, so it is safe even if the window closed */
    guint64 bytes = 0, dirs = 0, files = 0;
    GError *error = NULL;
    if (g_file_measure_disk_usage_finish(G_FILE(src), res, &bytes, &dirs, &files, &error)) {
        char *size = g_format_size(bytes);
        gulong items = (gulong)(files + dirs > 0 ? files + dirs - 1 : 0);   /* the folder itself does not count */
        char *text = g_strdup_printf(ngettext("%s, %lu item", "%s, %lu items", items), size, items);
        gtk_label_set_text(GTK_LABEL(label), text);
        g_free(text);
        g_free(size);
    }
    g_clear_error(&error);
    g_object_unref(label);
}

static void cancel_and_unref(gpointer c)
{
    g_cancellable_cancel(c);
    g_object_unref(c);
}

static GtkWidget *row(GtkWidget *grid, int r, const char *name, const char *value, GtkWidget **value_label)
{
    GtkWidget *k = gtk_label_new(name);
    gtk_label_set_xalign(GTK_LABEL(k), 0);
    gtk_style_context_add_class(gtk_widget_get_style_context(k), "dim-label");
    GtkWidget *v = gtk_label_new(value);
    gtk_label_set_xalign(GTK_LABEL(v), 0);
    gtk_label_set_selectable(GTK_LABEL(v), TRUE);
    gtk_label_set_line_wrap(GTK_LABEL(v), TRUE);
    gtk_label_set_line_wrap_mode(GTK_LABEL(v), PANGO_WRAP_WORD_CHAR);
    gtk_label_set_max_width_chars(GTK_LABEL(v), 48);
    gtk_grid_attach(GTK_GRID(grid), k, 0, r, 1, 1);
    gtk_grid_attach(GTK_GRID(grid), v, 1, r, 1, 1);
    if (value_label)
        *value_label = v;
    return v;
}

static void on_response(GtkDialog *d, int response, Props *p)
{
    if (response == GTK_RESPONSE_OK && p->editable) {
        guint32 bits = 0;
        for (int i = 0; i < 9; i++)
            if (gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(p->bits[i])))
                bits |= 0400 >> i;
        guint32 mode = (p->mode & ~0777u) | bits;
        if (mode != p->mode) {
            GError *error = NULL;
            if (!g_file_set_attribute_uint32(p->file, G_FILE_ATTRIBUTE_UNIX_MODE, mode,
                                             G_FILE_QUERY_INFO_NONE, NULL, &error))
                nf_error(gtk_window_get_transient_for(GTK_WINDOW(d)), _("Cannot change the permissions"),
                         error->message);
            g_clear_error(&error);
        }
    }
    gtk_widget_destroy(GTK_WIDGET(d));
    props_free(p);
}

void nf_properties(GtkWindow *parent, GFile *file)
{
    GFileInfo *i = g_file_query_info(file,
        "standard::*,time::modified,time::access,unix::mode,unix::uid,owner::user,owner::group",
        G_FILE_QUERY_INFO_NOFOLLOW_SYMLINKS, NULL, NULL);
    if (!i)
        return;
    gboolean is_dir = g_file_info_get_file_type(i) == G_FILE_TYPE_DIRECTORY;
    gboolean is_link = g_file_info_get_is_symlink(i);

    Props *p = g_new0(Props, 1);
    p->file = g_object_ref(file);
    p->mode = g_file_info_get_attribute_uint32(i, G_FILE_ATTRIBUTE_UNIX_MODE);
    p->editable = g_file_info_has_attribute(i, G_FILE_ATTRIBUTE_UNIX_MODE) && !is_link
               && g_file_is_native(file)
               && (geteuid() == 0 || geteuid() == g_file_info_get_attribute_uint32(i, G_FILE_ATTRIBUTE_UNIX_UID));

    GtkWidget *d = gtk_dialog_new_with_buttons(_("Properties"), parent, GTK_DIALOG_DESTROY_WITH_PARENT,
                       p->editable ? _("_Cancel") : _("_Close"), GTK_RESPONSE_CANCEL, NULL);
    if (p->editable)
        gtk_dialog_add_button(GTK_DIALOG(d), _("_OK"), GTK_RESPONSE_OK);
    GtkWidget *box = gtk_dialog_get_content_area(GTK_DIALOG(d));
    gtk_container_set_border_width(GTK_CONTAINER(box), 14);
    gtk_box_set_spacing(GTK_BOX(box), 12);

    GtkWidget *grid = gtk_grid_new();
    gtk_grid_set_row_spacing(GTK_GRID(grid), 6);
    gtk_grid_set_column_spacing(GTK_GRID(grid), 14);
    gtk_box_pack_start(GTK_BOX(box), grid, FALSE, FALSE, 0);

    const char *ct = g_file_info_get_content_type(i);
    char *type = ct ? g_content_type_get_description(ct) : g_strdup("?");
    char *where = g_file_get_parse_name(file);
    char *size = g_format_size(g_file_info_get_size(i));
    const char *user = g_file_info_get_attribute_string(i, G_FILE_ATTRIBUTE_OWNER_USER);
    const char *group = g_file_info_get_attribute_string(i, G_FILE_ATTRIBUTE_OWNER_GROUP);
    char *owner = g_strdup_printf("%s : %s", user ? user : "?", group ? group : "?");
    char *times[2];
    const char *time_attrs[2] = { G_FILE_ATTRIBUTE_TIME_MODIFIED, G_FILE_ATTRIBUTE_TIME_ACCESS };
    for (int k = 0; k < 2; k++) {
        GDateTime *dt = g_date_time_new_from_unix_local(g_file_info_get_attribute_uint64(i, time_attrs[k]));
        times[k] = dt ? g_date_time_format(dt, "%Y-%m-%d %H:%M") : g_strdup("?");
        if (dt)
            g_date_time_unref(dt);
    }

    int r = 0;
    row(grid, r++, _("Name"), g_file_info_get_display_name(i), NULL);
    row(grid, r++, _("Type"), type, NULL);
    GtkWidget *size_label;
    row(grid, r++, _("Size"), is_dir ? _("Calculating…") : size, &size_label);
    row(grid, r++, _("Location"), where, NULL);
    row(grid, r++, _("Modified"), times[0], NULL);
    row(grid, r++, _("Accessed"), times[1], NULL);
    row(grid, r++, _("Owner"), owner, NULL);

    if (is_dir) {
        GCancellable *cancel = g_cancellable_new();
        g_object_set_data_full(G_OBJECT(d), "nf-cancel", cancel, cancel_and_unref);
        g_file_measure_disk_usage_async(file, G_FILE_MEASURE_NONE, G_PRIORITY_LOW, cancel, NULL, NULL,
                                        on_measured, g_object_ref(size_label));
    }

    if (g_file_info_has_attribute(i, G_FILE_ATTRIBUTE_UNIX_MODE)) {
        GtkWidget *frame = gtk_frame_new(_("Permissions"));
        GtkWidget *pg = gtk_grid_new();
        gtk_grid_set_row_spacing(GTK_GRID(pg), 6);
        gtk_grid_set_column_spacing(GTK_GRID(pg), 18);
        gtk_container_set_border_width(GTK_CONTAINER(pg), 10);
        gtk_container_add(GTK_CONTAINER(frame), pg);
        const char *cols[3] = { _("Read"), _("Write"), _("Execute") };
        const char *rows[3] = { _("Owner"), _("Group"), _("Others") };
        for (int c = 0; c < 3; c++)
            gtk_grid_attach(GTK_GRID(pg), gtk_label_new(cols[c]), c + 1, 0, 1, 1);
        for (int ro = 0; ro < 3; ro++) {
            GtkWidget *name = gtk_label_new(rows[ro]);
            gtk_label_set_xalign(GTK_LABEL(name), 0);
            gtk_widget_set_hexpand(name, TRUE);
            gtk_grid_attach(GTK_GRID(pg), name, 0, ro + 1, 1, 1);
            for (int c = 0; c < 3; c++) {
                int bit = ro * 3 + c;
                GtkWidget *cb = gtk_check_button_new();
                gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(cb), (p->mode & (0400 >> bit)) != 0);
                gtk_widget_set_sensitive(cb, p->editable);
                gtk_widget_set_halign(cb, GTK_ALIGN_CENTER);
                gtk_grid_attach(GTK_GRID(pg), cb, c + 1, ro + 1, 1, 1);
                p->bits[bit] = cb;
            }
        }
        gtk_box_pack_start(GTK_BOX(box), frame, FALSE, FALSE, 0);
    } else {
        p->editable = FALSE;
    }

    g_signal_connect(d, "response", G_CALLBACK(on_response), p);
    gtk_widget_show_all(d);

    g_free(type);
    g_free(where);
    g_free(size);
    g_free(owner);
    g_free(times[0]);
    g_free(times[1]);
    g_object_unref(i);
}
