/* Preview pane: text, images and the first page of a PDF. Loading happens in a thread;
 * a counter makes sure only the newest request is shown. */
#include "nema-files.h"

#define TEXT_MAX   (64 * 1024)
#define IMAGE_FILE (40 * 1024 * 1024)
#define PREVIEW_PX 320

typedef struct {
    GtkWidget *box, *title, *stack, *image, *text, *info;
    GFile     *shown;
    guint      generation;
} Preview;

typedef enum { PV_INFO, PV_TEXT, PV_IMAGE } PvKind;

typedef struct {
    Preview   *p;
    guint      generation;
    GFile     *file;
    PvKind     kind;
    char      *text;        /* PV_TEXT: the content; PV_INFO: what to say */
    gboolean   truncated;
    GdkPixbuf *pixbuf;
    char      *title;
} Job;

static void job_free(Job *j)
{
    g_object_unref(j->file);
    g_free(j->text);
    g_free(j->title);
    g_clear_object(&j->pixbuf);
    g_free(j);
}

static char *details(GFileInfo *i)
{
    const char *ct = g_file_info_get_content_type(i);
    char *type = ct ? g_content_type_get_description(ct) : g_strdup("?");
    char *size = g_format_size(g_file_info_get_size(i));
    GDateTime *dt = g_date_time_new_from_unix_local(g_file_info_get_attribute_uint64(i, G_FILE_ATTRIBUTE_TIME_MODIFIED));
    char *when = dt ? g_date_time_format(dt, "%Y-%m-%d %H:%M") : g_strdup("?");
    char *out = g_file_info_get_file_type(i) == G_FILE_TYPE_DIRECTORY
        ? g_strdup_printf("%s\n%s", type, when)
        : g_strdup_printf("%s\n%s\n%s", type, size, when);
    if (dt)
        g_date_time_unref(dt);
    g_free(type);
    g_free(size);
    g_free(when);
    return out;
}

/* only ever scaled down: a small picture stays small */
static GdkPixbuf *fit(GdkPixbuf *pb)
{
    int w = gdk_pixbuf_get_width(pb), h = gdk_pixbuf_get_height(pb);
    if (w <= PREVIEW_PX && h <= PREVIEW_PX)
        return pb;
    double f = MIN((double)PREVIEW_PX / w, (double)PREVIEW_PX / h);
    GdkPixbuf *s = gdk_pixbuf_scale_simple(pb, MAX(1, (int)(w * f)), MAX(1, (int)(h * f)), GDK_INTERP_BILINEAR);
    g_object_unref(pb);
    return s;
}

static GdkPixbuf *pixbuf_from_bytes(GBytes *b)
{
    GInputStream *s = g_memory_input_stream_new_from_bytes(b);
    GdkPixbuf *pb = gdk_pixbuf_new_from_stream(s, NULL, NULL);
    g_object_unref(s);
    return pb ? fit(pb) : NULL;
}

static void preview_thread(GTask *task, gpointer src, gpointer data, GCancellable *c)
{
    (void)src; (void)c;
    Job *j = data;
    GFileInfo *i = g_file_query_info(j->file, "standard::*,time::modified", G_FILE_QUERY_INFO_NONE, NULL, NULL);
    if (!i) {
        j->kind = PV_INFO;
        j->text = g_strdup("");
        g_task_return_boolean(task, TRUE);
        return;
    }
    j->title = g_strdup(g_file_info_get_display_name(i));
    const char *ct = g_file_info_get_content_type(i);
    goffset size = g_file_info_get_size(i);
    j->kind = PV_INFO;
    j->text = details(i);

    if (g_file_info_get_file_type(i) == G_FILE_TYPE_REGULAR && ct) {
        if (g_str_has_prefix(ct, "image/") && size < IMAGE_FILE) {
            GFileInputStream *in = g_file_read(j->file, NULL, NULL);
            if (in) {
                GdkPixbuf *pb = gdk_pixbuf_new_from_stream(G_INPUT_STREAM(in), NULL, NULL);
                g_object_unref(in);
                if (pb) {
                    GdkPixbuf *rot = gdk_pixbuf_apply_embedded_orientation(pb);
                    g_object_unref(pb);
                    j->pixbuf = fit(rot);
                    j->kind = PV_IMAGE;
                }
            }
        } else if (!strcmp(ct, "application/pdf") && g_file_is_native(j->file)) {
            char *path = g_file_get_path(j->file);
            GError *e = NULL;
            GSubprocess *sp = g_subprocess_new(G_SUBPROCESS_FLAGS_STDOUT_PIPE | G_SUBPROCESS_FLAGS_STDERR_SILENCE, &e,
                                               "pdftoppm", "-png", "-r", "70", "-f", "1", "-l", "1", path, NULL);
            if (sp) {
                GBytes *out = NULL;
                GCancellable *timeout = g_cancellable_new();
                if (g_subprocess_communicate(sp, NULL, timeout, &out, NULL, NULL) && out && g_bytes_get_size(out) > 0) {
                    GdkPixbuf *pb = pixbuf_from_bytes(out);
                    if (pb) {
                        j->pixbuf = pb;
                        j->kind = PV_IMAGE;
                    }
                }
                if (out)
                    g_bytes_unref(out);
                g_object_unref(timeout);
                g_object_unref(sp);
            } else {
                g_free(j->text);
                j->text = g_strdup(_("To preview PDF files, install poppler (pdftoppm)."));
                g_clear_error(&e);
            }
            g_free(path);
        } else if (g_str_has_prefix(ct, "text/") || g_content_type_is_a(ct, "text/plain") ||
                   g_content_type_is_a(ct, "application/json") || g_content_type_is_a(ct, "application/xml") ||
                   g_content_type_is_a(ct, "application/x-shellscript") || g_content_type_is_a(ct, "application/javascript") ||
                   !strcmp(ct, "application/octet-stream") || g_content_type_is_a(ct, "application/x-yaml")) {
            GFileInputStream *in = g_file_read(j->file, NULL, NULL);
            if (in) {
                char *buf = g_malloc(TEXT_MAX + 1);
                gssize n = g_input_stream_read(G_INPUT_STREAM(in), buf, TEXT_MAX, NULL, NULL);
                g_object_unref(in);
                gboolean text = n > 0 && !memchr(buf, 0, n);   /* binary files contain NUL bytes */
                if (text) {
                    buf[n] = 0;
                    const char *bad = NULL;
                    if (!g_utf8_validate(buf, n, &bad) && bad < buf + n - 4)   /* a cut character at the end is fine */
                        text = FALSE;
                    else if (bad)
                        buf[bad - buf] = 0;
                }
                if (text) {
                    g_free(j->text);
                    j->text = buf;
                    j->truncated = size > TEXT_MAX;
                    j->kind = PV_TEXT;
                    buf = NULL;
                }
                g_free(buf);
            }
        }
    }
    g_object_unref(i);
    g_task_return_boolean(task, TRUE);
}

static void preview_done(GObject *src, GAsyncResult *res, gpointer data)
{
    (void)src; (void)res;
    Job *j = data;
    Preview *p = j->p;
    if (j->generation == p->generation && p->box) {   /* an older request: drop it */
        gtk_label_set_text(GTK_LABEL(p->title), j->title ? j->title : "");
        if (j->kind == PV_IMAGE) {
            gtk_image_set_from_pixbuf(GTK_IMAGE(p->image), j->pixbuf);
            gtk_stack_set_visible_child_name(GTK_STACK(p->stack), "image");
        } else if (j->kind == PV_TEXT) {
            GtkTextBuffer *b = gtk_text_view_get_buffer(GTK_TEXT_VIEW(p->text));
            gtk_text_buffer_set_text(b, j->text, -1);
            if (j->truncated) {
                GtkTextIter end;
                gtk_text_buffer_get_end_iter(b, &end);
                gtk_text_buffer_insert(b, &end, _("\n… (only the beginning is shown)"), -1);
            }
            gtk_stack_set_visible_child_name(GTK_STACK(p->stack), "text");
        } else {
            gtk_label_set_text(GTK_LABEL(p->info), j->text);
            gtk_stack_set_visible_child_name(GTK_STACK(p->stack), "info");
        }
    }
    job_free(j);
}

void nf_preview_show(GtkWidget *widget, GFile *file)
{
    Preview *p = g_object_get_data(G_OBJECT(widget), "nf-preview");
    if (!p)
        return;
    if (!file) {
        p->generation++;
        g_clear_object(&p->shown);
        gtk_label_set_text(GTK_LABEL(p->title), "");
        gtk_label_set_text(GTK_LABEL(p->info), _("Select a file to preview it."));
        gtk_stack_set_visible_child_name(GTK_STACK(p->stack), "info");
        return;
    }
    if (p->shown && g_file_equal(p->shown, file))
        return;
    g_clear_object(&p->shown);
    p->shown = g_object_ref(file);
    Job *j = g_new0(Job, 1);
    j->p = p;
    j->generation = ++p->generation;
    j->file = g_object_ref(file);
    GTask *t = g_task_new(NULL, NULL, preview_done, j);
    g_task_set_task_data(t, j, NULL);
    g_task_run_in_thread(t, preview_thread);
    g_object_unref(t);
}

static void on_destroy(GtkWidget *w, Preview *p)
{
    (void)w;
    p->box = NULL;
    p->generation++;
    g_clear_object(&p->shown);
}

GtkWidget *nf_preview_new(void)
{
    Preview *p = g_new0(Preview, 1);
    p->box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 6);
    gtk_container_set_border_width(GTK_CONTAINER(p->box), 8);
    gtk_widget_set_size_request(p->box, 260, -1);
    p->title = gtk_label_new("");
    gtk_label_set_ellipsize(GTK_LABEL(p->title), PANGO_ELLIPSIZE_MIDDLE);
    gtk_style_context_add_class(gtk_widget_get_style_context(p->title), "title");
    p->stack = gtk_stack_new();
    p->image = gtk_image_new();
    GtkWidget *isc = gtk_scrolled_window_new(NULL, NULL);
    gtk_container_add(GTK_CONTAINER(isc), p->image);
    p->text = gtk_text_view_new();
    gtk_text_view_set_editable(GTK_TEXT_VIEW(p->text), FALSE);
    gtk_text_view_set_cursor_visible(GTK_TEXT_VIEW(p->text), FALSE);
    gtk_text_view_set_monospace(GTK_TEXT_VIEW(p->text), TRUE);
    gtk_text_view_set_wrap_mode(GTK_TEXT_VIEW(p->text), GTK_WRAP_WORD_CHAR);
    gtk_text_view_set_left_margin(GTK_TEXT_VIEW(p->text), 4);
    GtkWidget *tsc = gtk_scrolled_window_new(NULL, NULL);
    gtk_container_add(GTK_CONTAINER(tsc), p->text);
    p->info = gtk_label_new(_("Select a file to preview it."));
    gtk_label_set_line_wrap(GTK_LABEL(p->info), TRUE);
    gtk_widget_set_valign(p->info, GTK_ALIGN_START);
    gtk_stack_add_named(GTK_STACK(p->stack), isc, "image");
    gtk_stack_add_named(GTK_STACK(p->stack), tsc, "text");
    gtk_stack_add_named(GTK_STACK(p->stack), p->info, "info");
    gtk_box_pack_start(GTK_BOX(p->box), p->title, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(p->box), p->stack, TRUE, TRUE, 0);
    g_object_set_data(G_OBJECT(p->box), "nf-preview", p);
    g_signal_connect(p->box, "destroy", G_CALLBACK(on_destroy), p);
    gtk_widget_show_all(p->box);
    gtk_stack_set_visible_child_name(GTK_STACK(p->stack), "info");
    return p->box;
}
