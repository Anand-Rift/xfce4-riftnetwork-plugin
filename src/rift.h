#ifndef RIFT_H
#define RIFT_H

#include <gtk/gtk.h>
#include <libxfce4util/libxfce4util.h>
#include <libxfce4panel/libxfce4panel.h>

#define RIFT_MIN_W  280
#define RIFT_MAX_W 1000
#define RIFT_MIN_H  220
#define RIFT_MAX_H 1200

/* from the desktop file name */
typedef enum { RIFT_MODE_COMBINED = 0, RIFT_MODE_WIFI, RIFT_MODE_BLUETOOTH } RiftMode;
typedef enum { RIFT_STYLE_THEME = 0, RIFT_STYLE_SOLID, RIFT_STYLE_GLASS } RiftStyle;
typedef enum { RIFT_ANIM_NONE = 0, RIFT_ANIM_FADE, RIFT_ANIM_SLIDE, RIFT_ANIM_FADE_SLIDE, RIFT_ANIM_ZOOM } RiftAnim;
typedef enum { RIFT_TAB_WIFI = 0, RIFT_TAB_BT, RIFT_TAB_LAST } RiftTab;

typedef struct {
  gint      popup_width, popup_height;
  RiftStyle style;
  GdkRGBA   bg, fg, accent, border;
  gint      radius;
  RiftAnim  anim;
  gint      anim_ms;
  gboolean  show_search;
  gboolean  resizable;
  gboolean  show_pct;
  RiftTab   start_tab;
} RiftConfig;

typedef struct _RiftWifi RiftWifi;
typedef struct _RiftBt   RiftBt;

typedef struct {
  XfcePanelPlugin *plugin;
  RiftMode         mode;
  RiftConfig       cfg;
  GtkWidget       *button, *icon_box, *wifi_icon, *pct_label, *bt_icon;
  RiftWifi        *wifi;
  RiftBt          *bt;

  /* popup, rebuilt on every open */
  GtkWidget       *popup;
  GtkWidget       *edges[8];
  GtkCssProvider  *css;
  gchar           *css_id;
  gchar           *last_tab;
  guint            destroy_id;

  /* open/close anim */
  guint            tick_id;
  gint             anim_dir;     /* +1 opening, -1 closing, 0 idle */
  gboolean         menu_open;    /* adapter dropdown is showing, don't close on clicks in it */
  gdouble          anim_from, anim_lin;
  gint64           anim_start;

  /* resizing */
  gboolean         dragging, waiting;
  guint            drag_edges;
  gint             win_x, win_y, want_w, want_h;
  gdouble          grab_dx, grab_dy;
  gint64           wait_since;
} RiftPlugin;

/* config.c */
void rift_config_defaults (RiftConfig *c);
void rift_config_load     (RiftPlugin *rp);
void rift_config_save     (RiftPlugin *rp);
void rift_config_dialog   (RiftPlugin *rp);

/* popup.c */
void rift_popup_show      (RiftPlugin *rp);
void rift_popup_show_page (RiftPlugin *rp, const char *page);  /* "wifi" / "bt" */
void rift_popup_hide      (RiftPlugin *rp);   /* animated */
void rift_popup_destroy   (RiftPlugin *rp);   /* immediate */
void rift_popup_restyle   (RiftPlugin *rp);   /* live CSS update */
void rift_popup_cleanup   (RiftPlugin *rp);   /* plugin teardown */

GtkWidget *rift_small_label  (gboolean dim);
void       rift_reveal_later (GtkWidget *revealer);

/* wifi.c */
void      rift_panel_refresh (RiftPlugin *rp);
RiftWifi *rift_wifi_new    (RiftPlugin *rp);
void      rift_wifi_free   (RiftWifi *w);
void      rift_wifi_attach (RiftWifi *w, GtkWidget *page);

/* bluetooth.c */
RiftBt *rift_bt_new    (RiftPlugin *rp);
void    rift_bt_free   (RiftBt *b);
void    rift_bt_attach (RiftBt *b, GtkWidget *page);

#endif
