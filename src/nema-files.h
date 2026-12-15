#pragma once
#include <gtk/gtk.h>

#define NF_VERSION "0.1.0"

/* ---- file operations (ops.c) ---- */
typedef enum { NF_COPY, NF_MOVE, NF_TRASH, NF_DELETE, NF_RESTORE } NfOpKind;

/* files: list of GFile* (copied). dest is used by NF_COPY and NF_MOVE only. */
void     nf_ops_start(GtkWindow *parent, NfOpKind kind, GList *files, GFile *dest);

/* ---- clipboard (clipboard.c) ---- */
void nf_clipboard_set(GList *files, gboolean cut);
void nf_clipboard_paste(GtkWindow *parent, GFile *dest);

/* ---- one tab (view.c) ---- */
typedef struct _NfView NfView;
typedef void (*NfViewNotify)(NfView *view, gpointer data);

NfView    *nf_view_new(GFile *dir, NfViewNotify changed, gpointer data);
GtkWidget *nf_view_widget(NfView *v);
GFile     *nf_view_dir(NfView *v);
const char*nf_view_status(NfView *v);
void       nf_view_go(NfView *v, GFile *dir);
void       nf_view_back(NfView *v);
void       nf_view_forward(NfView *v);
void       nf_view_up(NfView *v);
void       nf_view_reload(NfView *v);
gboolean   nf_view_can_back(NfView *v);
gboolean   nf_view_can_forward(NfView *v);
void       nf_view_set_hidden(NfView *v, gboolean show);
void       nf_view_set_icons(NfView *v, gboolean icons);
void       nf_view_set_filter(NfView *v, const char *text);
GList     *nf_view_selected(NfView *v);          /* GFile*, free with g_object_unref */
void       nf_view_select_all(NfView *v);
void       nf_view_open_selected(NfView *v);
void       nf_view_focus(NfView *v);

/* ---- window actions used by the views (window.c) ---- */
void nf_window_new(GtkApplication *app, GFile *dir);
void nf_window_open_tab(GtkWidget *from, GFile *dir);
void nf_window_context_menu(GtkWidget *from, GdkEvent *event);
void nf_error(GtkWindow *parent, const char *title, const char *detail);
