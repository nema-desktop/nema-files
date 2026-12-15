#pragma once
#include <gtk/gtk.h>
#include <glib/gi18n.h>
#include <string.h>

#define NF_VERSION "0.2.0"

/* ---- settings (settings.c): ~/.config/nema-files/settings.ini ---- */
typedef struct {
    int      width, height, sidebar;
    gboolean maximized, hidden, icons, sort_desc;
    char    *sort;                 /* name, size, type or modified */
} NfSettings;

NfSettings *nf_settings(void);
void        nf_settings_load(void);
void        nf_settings_save(void);

/* ---- file operations (ops.c) ---- */
typedef enum { NF_COPY, NF_MOVE, NF_TRASH, NF_DELETE, NF_RESTORE, NF_UNDO } NfOpKind;

/* what the user chose when a name already exists */
typedef enum { NF_C_SKIP, NF_C_BOTH, NF_C_REPLACE, NF_C_CANCEL } NfConflict;

/* files: list of GFile* (copied). dest is used by NF_COPY and NF_MOVE only. */
void nf_ops_start(GtkWindow *parent, NfOpKind kind, GList *files, GFile *dest);

/* undo: the last copy, move, trash, restore, rename or create */
void        nf_ops_undo(GtkWindow *parent);
const char *nf_undo_label(void);                 /* NULL when there is nothing to undo */
void        nf_undo_push_rename(GFile *renamed, GFile *original);
void        nf_undo_push_created(GFile *created);

/* tests only: answers conflicts without a dialog */
extern int (*nf_conflict_hook)(GFile *src, GFile *dst, gboolean *apply_all);

/* ---- clipboard (clipboard.c) ---- */
void nf_clipboard_set(GList *files, gboolean cut);
void nf_clipboard_paste(GtkWindow *parent, GFile *dest);

/* ---- properties dialog (props.c) ---- */
void nf_properties(GtkWindow *parent, GFile *file);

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
/* the action a drop would do: move by default, copy while Ctrl is held (0 = nothing possible) */
GdkDragAction nf_drag_action(GtkWidget *w, GdkDragContext *ctx);

/* ---- window actions used by the views (window.c) ---- */
void nf_window_new(GtkApplication *app, GFile *dir);
void nf_window_open_tab(GtkWidget *from, GFile *dir);
void nf_window_context_menu(GtkWidget *from, GdkEvent *event);
void nf_error(GtkWindow *parent, const char *title, const char *detail);
