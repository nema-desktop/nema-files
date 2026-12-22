#pragma once
#include <gtk/gtk.h>
#include <glib/gi18n.h>
#include <string.h>
#include <gio/gdesktopappinfo.h>
#include <errno.h>

#define NF_VERSION "0.9.3"

/* ---- settings (settings.c): ~/.config/nema-files/settings.ini ---- */
typedef struct {
    int      width, height, sidebar;
    gboolean maximized, hidden, icons, sort_desc, search_sub, preview, sb_hide_desktop, sb_hide_trash;
    char *columns;
    int  trash_days;               /* 0 = never empty the trash by itself */
    gboolean hide_menubar, hide_statusbar, hide_sidebar, hide_toolbar;   /* View menu */
    char    *sort;                 /* name, size, type or modified */
    char    *wallpaper;            /* desktop picture, used when the screen has no compositor */
    char   **recent;               /* recently visited folders (URIs), newest first */
} NfSettings;

NfSettings *nf_settings(void);
void        nf_settings_load(void);
gboolean    nf_settings_save(void);
void        nf_settings_add_recent(const char *uri);
#define NF_RECENT_MAX 12

/* ---- file operations (ops.c) ---- */
typedef enum { NF_COPY, NF_MOVE, NF_TRASH, NF_DELETE, NF_RESTORE, NF_UNDO, NF_REDO } NfOpKind;

/* what the user chose when a name already exists */
typedef enum { NF_C_SKIP, NF_C_BOTH, NF_C_REPLACE, NF_C_CANCEL } NfConflict;

/* files: list of GFile* (copied). dest is used by NF_COPY and NF_MOVE only. */
void nf_ops_start(GtkWindow *parent, NfOpKind kind, GList *files, GFile *dest);

/* undo: the last copy, move, trash, restore, rename or create */
void        nf_ops_undo(GtkWindow *parent);
void        nf_ops_redo(GtkWindow *parent);
const char *nf_redo_label(void);                 /* NULL when there is nothing to redo */
void        nf_undo_push_renames(GList *renamed, GList *originals);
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
int  nf_actions_append(GtkWidget *menu, GtkWindow *win, GList *sel, GFile *dir);
char *nf_actions_dir(void);
char *nf_scripts_dir(void);

/* ---- archives (archive.c) ---- */
gboolean nf_archive_is_archive(const char *content_type, const char *name);
void     nf_archive_extract(GtkWindow *parent, GFile *archive, GFile *dir);
void     nf_archive_compress(GtkWindow *parent, GList *files, GFile *dir);
gboolean nf_archive_compress_named(GtkWindow *parent, GList *files, GFile *dir, const char *name, const char *format);

/* ---- batch rename (rename.c) ---- */
void nf_batch_rename(GtkWindow *parent, GList *files);

/* ---- preview pane (preview.c) ---- */
GtkWidget *nf_preview_new(void);
void       nf_preview_show(GtkWidget *preview, GFile *file);   /* NULL clears it */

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
void       nf_view_set_filter(NfView *v, const char *text, gboolean recursive);   /* recursive: look in subfolders too */
GList     *nf_view_selected(NfView *v);          /* GFile*, free with g_object_unref */
void       nf_view_select_all(NfView *v);
void       nf_view_invert_selection(NfView *v);
int        nf_view_select_pattern(NfView *v, const char *pattern, gboolean select);   /* returns the number of matches */
void       nf_view_set_sort(NfView *v, const char *key, gboolean descending);        /* name, size, type, modified */
void       nf_view_zoom(NfView *v, int delta);                                         /* +1 bigger, -1 smaller, 0 normal */
void       nf_view_open_selected(NfView *v);
void       nf_view_focus(NfView *v);
void       nf_trash_autoclean(void);
void       nf_view_set_content(NfView *v, gboolean on, gboolean subfolders);
void       nf_view_set_columns(NfView *v, const char *csv);
/* the action a drop would do: move by default, copy while Ctrl is held (0 = nothing possible) */
GdkDragAction nf_drag_action(GtkWidget *w, GdkDragContext *ctx);

/* ---- window actions used by the views (window.c) ---- */
void nf_window_new(GtkApplication *app, GFile *dir);
char *nf_ask_name(GtkWindow *parent, const char *title, const char *initial);   /* NULL when cancelled or invalid */
void nf_spawn_terminal(GtkWindow *parent, const char *dir);

/* ---- the desktop (desktop.c) ---- */
void nf_empty_trash(GtkWindow *parent);
void nf_desktop_new(GtkApplication *app);   /* icons of ~/Desktop, placed freely, positions remembered */
void nf_window_open_tab(GtkWidget *from, GFile *dir);
void nf_window_context_menu(GtkWidget *from, GdkEvent *event);
void nf_error(GtkWindow *parent, const char *title, const char *detail);
