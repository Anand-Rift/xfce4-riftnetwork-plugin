#include "rift.h"
#include <math.h>
#include <string.h>
#ifdef HAVE_GTK_LAYER_SHELL
#include <gtk-layer-shell.h>
#endif

#define HAVE_POPUP_WINDOW LIBXFCE4PANEL_CHECK_VERSION (4, 19, 0)
#define EDGE   6     /* px grab zone on each border */
#define CORNER 14

enum { E_L = 1, E_R = 2, E_T = 4, E_B = 8 };

static void anim_start (RiftPlugin *rp, gint dir);
static void drag_end  (RiftPlugin *rp);

/* CSS */

static const char *base_css =
  ".rift-title  { font-weight: bold; }"
  ".rift-sub    { font-size: 0.85em; }"
  ".rift-error  { color: @error_color; }"
  ".rift-list   { background: transparent; }"
  ".rift-list row { border-radius: 6px; transition: background-color 150ms ease-out; }"
  ".rift-list row:hover { background-color: alpha(@theme_fg_color, 0.06); }"
  ".rift-chev   { transition: opacity 150ms ease-out; opacity: 0.6; }"
  ".rift-chev:hover { opacity: 1; }";

static void
ensure_base_css (void)
{
  static GtkCssProvider *p = NULL;
  if (p)
    return;
  p = gtk_css_provider_new ();
  gtk_css_provider_load_from_data (p, base_css, -1, NULL);
  gtk_style_context_add_provider_for_screen (gdk_screen_get_default (), GTK_STYLE_PROVIDER (p),
                                             GTK_STYLE_PROVIDER_PRIORITY_APPLICATION);
}

/* per-plugin css, keyed by the unique id */
void
rift_popup_restyle (RiftPlugin *rp)
{
  RiftConfig *c = &rp->cfg;
  ensure_base_css ();

  if (!rp->css)
    {
      rp->css    = gtk_css_provider_new ();
      rp->css_id = g_strdup_printf ("rift-%d", xfce_panel_plugin_get_unique_id (rp->plugin));
      gtk_style_context_add_provider_for_screen (gdk_screen_get_default (), GTK_STYLE_PROVIDER (rp->css),
                                                 GTK_STYLE_PROVIDER_PRIORITY_APPLICATION + 1);
    }

  gchar *acc = gdk_rgba_to_string (&c->accent);
  gchar *fg  = gdk_rgba_to_string (&c->fg);
  const char *id = rp->css_id;
  GString *s = g_string_new (NULL);

  if (c->style != RIFT_STYLE_THEME)
    g_string_append_printf (s,
      "#%1$s, #%1$s label, #%1$s image { color: %2$s; }"
      "#%1$s scrolledwindow, #%1$s viewport, #%1$s list, #%1$s row { background-color: transparent; }"
      "#%1$s .rift-list row:hover { background-color: alpha(%2$s, 0.08); }"
      "#%1$s button { background-image: none; background-color: alpha(%2$s, 0.08);"
      "  border: 1px solid alpha(%2$s, 0.14); color: %2$s; box-shadow: none; text-shadow: none; -gtk-icon-shadow: none; }"
      "#%1$s button:hover { background-color: alpha(%2$s, 0.16); }"
      "#%1$s button:disabled { opacity: 0.5; }"
      "#%1$s .rift-chev { background-color: transparent; border-color: transparent; }"
      "#%1$s entry { background-image: none; background-color: alpha(%2$s, 0.07);"
      "  border: 1px solid alpha(%2$s, 0.16); color: %2$s; box-shadow: none; }"
      "#%1$s switch { background-image: none; background-color: alpha(%2$s, 0.15); border-color: alpha(%2$s, 0.2); }"
      "#%1$s switch slider { background-image: none; background-color: #ffffff; border-color: rgba(0,0,0,0.2); box-shadow: none; }"
      "#%1$s stackswitcher button:checked { background-color: alpha(%2$s, 0.18); }"
      "#%1$s frame > border { border-color: alpha(%2$s, 0.16); }",
      id, fg);

  /* themes such as Arc draw the whole switch as an image, so leave it alone in theme style */
  if (c->style != RIFT_STYLE_THEME)
    g_string_append_printf (s,
      "#%1$s switch:checked { background-image: none; background-color: %2$s; border-color: shade(%2$s, 0.85); }",
      id, acc);

  g_string_append_printf (s,
    "#%1$s .suggested-action { background-image: none; background-color: %2$s; border-color: shade(%2$s, 0.85);"
    "  color: #ffffff; text-shadow: none; }"
    "#%1$s stackswitcher button:checked { box-shadow: inset 0 -2px %2$s; }"
    "#%1$s .rift-connected { color: %2$s; }"
    "#%1$s entry:focus { border-color: %2$s; }"
    "#%1$s spinner { color: %2$s; }",
    id, acc);

  gtk_css_provider_load_from_data (rp->css, s->str, -1, NULL);
  g_string_free (s, TRUE);
  g_free (acc);
  g_free (fg);

  if (rp->popup)
    gtk_widget_queue_draw (rp->popup);
}

void
rift_popup_cleanup (RiftPlugin *rp)
{
  rift_popup_destroy (rp);
  if (rp->css)
    {
      gtk_style_context_remove_provider_for_screen (gdk_screen_get_default (), GTK_STYLE_PROVIDER (rp->css));
      g_clear_object (&rp->css);
    }
  g_clear_pointer (&rp->css_id, g_free);
  g_clear_pointer (&rp->last_tab, g_free);
}

/* shared row helpers */

GtkWidget *
rift_small_label (gboolean dim)
{
  GtkWidget *l = gtk_label_new (NULL);
  gtk_label_set_xalign (GTK_LABEL (l), 0);
  gtk_label_set_ellipsize (GTK_LABEL (l), PANGO_ELLIPSIZE_END);
  gtk_style_context_add_class (gtk_widget_get_style_context (l), "rift-sub");
  if (dim)
    gtk_style_context_add_class (gtk_widget_get_style_context (l), "dim-label");
  return l;
}

static gboolean
reveal_idle (gpointer data)
{
  gtk_revealer_set_reveal_child (GTK_REVEALER (data), TRUE);
  g_object_unref (data);
  return G_SOURCE_REMOVE;
}

void
rift_reveal_later (GtkWidget *revealer)
{
  g_idle_add (reveal_idle, g_object_ref (revealer));
}

/* drawing */

static gboolean
can_composite (GtkWidget *w)
{
  GdkScreen *s = gtk_widget_get_screen (w);
  return gdk_screen_get_rgba_visual (s) && gdk_screen_is_composited (s);
}

static void
rounded (cairo_t *cr, double x, double y, double w, double h, double r)
{
  r = MIN (r, MIN (w, h) / 2);
  cairo_new_sub_path (cr);
  cairo_arc (cr, x + w - r, y + r,     r, -G_PI / 2, 0);
  cairo_arc (cr, x + w - r, y + h - r, r, 0,          G_PI / 2);
  cairo_arc (cr, x + r,     y + h - r, r, G_PI / 2,   G_PI);
  cairo_arc (cr, x + r,     y + r,     r, G_PI,       3 * G_PI / 2);
  cairo_close_path (cr);
}

static gdouble
anim_value (RiftPlugin *rp)
{
  gdouble p = rp->anim_lin;
  if (rp->anim_dir < 0)
    return p * p * (3 - 2 * p);          /* smoothstep while closing */
  return 1 - pow (1 - p, 3);             /* ease-out cubic while opening */
}

static gboolean
popup_draw (GtkWidget *win, cairo_t *cr, RiftPlugin *rp)
{
  if (!can_composite (win))
    return FALSE;                         /* no compositor: plain theme drawing */

  RiftConfig *c = &rp->cfg;
  gdouble w = gtk_widget_get_allocated_width (win);
  gdouble h = gtk_widget_get_allocated_height (win);
  gdouble t = c->anim == RIFT_ANIM_NONE ? 1.0 : anim_value (rp);
  gdouble r = c->radius;

  cairo_save (cr);
  cairo_set_operator (cr, CAIRO_OPERATOR_SOURCE);
  cairo_set_source_rgba (cr, 0, 0, 0, 0);
  cairo_paint (cr);
  cairo_restore (cr);

  cairo_push_group (cr);

  /* slide / zoom from the panel side */
  GtkArrowType arrow = xfce_panel_plugin_arrow_type (rp->plugin);
  if (c->anim == RIFT_ANIM_SLIDE || c->anim == RIFT_ANIM_FADE_SLIDE)
    {
      gdouble off = (1 - t) * 22;
      cairo_translate (cr,
                       arrow == GTK_ARROW_LEFT ? off : arrow == GTK_ARROW_RIGHT ? -off : 0,
                       arrow == GTK_ARROW_UP   ? off : arrow == GTK_ARROW_DOWN  ? -off : 0);
    }
  else if (c->anim == RIFT_ANIM_ZOOM)
    {
      gdouble s  = 0.92 + 0.08 * t;
      gdouble ax = arrow == GTK_ARROW_LEFT ? w : arrow == GTK_ARROW_RIGHT ? 0 : w / 2;
      gdouble ay = arrow == GTK_ARROW_UP   ? h : arrow == GTK_ARROW_DOWN  ? 0 : h / 2;
      cairo_translate (cr, ax, ay);
      cairo_scale (cr, s, s);
      cairo_translate (cr, -ax, -ay);
    }

  /* background */
  rounded (cr, 0, 0, w, h, r);
  cairo_save (cr);
  cairo_clip (cr);
  if (c->style == RIFT_STYLE_THEME)
    gtk_render_background (gtk_widget_get_style_context (win), cr, 0, 0, w, h);
  else
    {
      gdk_cairo_set_source_rgba (cr, &c->bg);
      cairo_paint (cr);
      if (c->style == RIFT_STYLE_GLASS)
        {
                  /* shine across the top */
          cairo_pattern_t *g = cairo_pattern_create_linear (0, 0, 0, h);
          cairo_pattern_add_color_stop_rgba (g, 0.00, 1, 1, 1, 0.20);
          cairo_pattern_add_color_stop_rgba (g, 0.30, 1, 1, 1, 0.06);
          cairo_pattern_add_color_stop_rgba (g, 0.60, 1, 1, 1, 0.00);
          cairo_pattern_add_color_stop_rgba (g, 1.00, 1, 1, 1, 0.04);
          cairo_set_source (cr, g);
          cairo_paint (cr);
          cairo_pattern_destroy (g);

          /* diagonal shine */
          g = cairo_pattern_create_linear (0, 0, w, h);
          cairo_pattern_add_color_stop_rgba (g, 0.00, 1, 1, 1, 0.00);
          cairo_pattern_add_color_stop_rgba (g, 0.45, 1, 1, 1, 0.05);
          cairo_pattern_add_color_stop_rgba (g, 0.55, 1, 1, 1, 0.00);
          cairo_set_source (cr, g);
          cairo_paint (cr);
          cairo_pattern_destroy (g);
        }
    }
  cairo_restore (cr);

  /* border */
  if (c->style == RIFT_STYLE_GLASS)
    {
      cairo_pattern_t *g = cairo_pattern_create_linear (0, 0, 0, h);
      cairo_pattern_add_color_stop_rgba (g, 0, 1, 1, 1, 0.45);
      cairo_pattern_add_color_stop_rgba (g, 1, 1, 1, 1, 0.08);
      rounded (cr, 1.5, 1.5, w - 3, h - 3, MAX (0, r - 1.5));
      cairo_set_source (cr, g);
      cairo_set_line_width (cr, 1);
      cairo_stroke (cr);
      cairo_pattern_destroy (g);
    }
  rounded (cr, 0.5, 0.5, w - 1, h - 1, r);
  if (c->style == RIFT_STYLE_THEME)
    {
      GdkRGBA b;
      if (!gtk_style_context_lookup_color (gtk_widget_get_style_context (win), "borders", &b))
        gdk_rgba_parse (&b, "rgba(0,0,0,0.25)");
      gdk_cairo_set_source_rgba (cr, &b);
    }
  else
    gdk_cairo_set_source_rgba (cr, &c->border);
  cairo_set_line_width (cr, 1);
  cairo_stroke (cr);

  /* content, clipped to the rounded corners */
  rounded (cr, 0, 0, w, h, r);
  cairo_clip (cr);
  gtk_container_propagate_draw (GTK_CONTAINER (win), gtk_bin_get_child (GTK_BIN (win)), cr);

  cairo_pop_group_to_source (cr);
  gboolean fade = c->anim == RIFT_ANIM_FADE || c->anim == RIFT_ANIM_FADE_SLIDE || c->anim == RIFT_ANIM_ZOOM;
  cairo_paint_with_alpha (cr, fade ? t : 1.0);
  return TRUE;
}

/* open / close animation */

static void finish_close (RiftPlugin *rp);

static gboolean
anim_tick (GtkWidget *w, GdkFrameClock *clock, gpointer data)
{
  RiftPlugin *rp = data;
  gint64 now = gdk_frame_clock_get_frame_time (clock);
  if (!rp->anim_start)
    rp->anim_start = now;

  gdouble dur = rp->cfg.anim_ms * (rp->anim_dir < 0 ? 0.75 : 1.0) * 1000.0;
  gdouble p   = (now - rp->anim_start) / dur;
  rp->anim_lin = CLAMP (rp->anim_from + rp->anim_dir * p, 0.0, 1.0);
  gtk_widget_queue_draw (w);

  gboolean done = rp->anim_dir > 0 ? rp->anim_lin >= 1.0 : rp->anim_lin <= 0.0;
  if (!done)
    return G_SOURCE_CONTINUE;

  rp->tick_id = 0;
  if (rp->anim_dir < 0)
    finish_close (rp);
  rp->anim_dir = 0;
  return G_SOURCE_REMOVE;
}

static void
anim_start (RiftPlugin *rp, gint dir)
{
  rp->anim_dir   = dir;
  rp->anim_from  = rp->anim_lin;
  rp->anim_start = 0;
  if (!rp->tick_id)
    rp->tick_id = gtk_widget_add_tick_callback (rp->popup, anim_tick, rp, NULL);
}

static gboolean
animations_on (RiftPlugin *rp)
{
  return rp->cfg.anim != RIFT_ANIM_NONE && can_composite (rp->popup);
}

static void
finish_close (RiftPlugin *rp)
{
  rp->anim_dir = 0;
  if (rp->popup && gtk_widget_get_visible (rp->popup))
    gtk_widget_hide (rp->popup);
}

static void
begin_close (RiftPlugin *rp)
{
  if (!rp->popup || !gtk_widget_get_visible (rp->popup) || rp->anim_dir < 0)
    return;
  drag_end (rp);
  if (animations_on (rp))
    anim_start (rp, -1);
  else
    finish_close (rp);
}

/* we connect before the panel does, so esc / click outside / focus loss
 * hit us first and we can animate instead of just vanishing */
/* a dropdown list (gtk menu) is its own popup window, true while one is showing */
static gboolean
dropdown_open (RiftPlugin *rp)
{
  if (rp->menu_open)
    return TRUE;
  gboolean found = FALSE;
  GList *wins = gtk_window_list_toplevels ();
  for (GList *l = wins; l && !found; l = l->next)
    if (l->data != (gpointer) rp->popup &&
        gtk_window_get_window_type (GTK_WINDOW (l->data)) == GTK_WINDOW_POPUP &&
        gtk_widget_get_visible (GTK_WIDGET (l->data)))
      found = TRUE;
  g_list_free (wins);
  return found;
}

static gboolean
on_key (GtkWidget *w, GdkEventKey *ev, RiftPlugin *rp)
{
  if (ev->keyval != GDK_KEY_Escape)
    return FALSE;
  begin_close (rp);
  return TRUE;
}

static gboolean
on_press (GtkWidget *w, GdkEventButton *ev, RiftPlugin *rp)
{
  /* a click on the dropdown list is not "outside" */
  if (dropdown_open (rp))
    return FALSE;
  GdkWindow *at = gdk_device_get_window_at_position (ev->device, NULL, NULL);
  if (at && gdk_window_get_effective_toplevel (at) == gtk_widget_get_window (w))
    return FALSE;
  begin_close (rp);
  return TRUE;
}

static void
on_focus (GObject *o, GParamSpec *p, RiftPlugin *rp)
{
#ifdef HAVE_GTK_LAYER_SHELL
  if (!gtk_layer_is_layer_window (GTK_WINDOW (o)) || gtk_window_has_toplevel_focus (GTK_WINDOW (o)))
    return;
  /* focus moves to the dropdown list when it opens, that is not "outside" */
  if (dropdown_open (rp))
    return;
  g_signal_stop_emission_by_name (o, "notify::has-toplevel-focus");
  begin_close (rp);
#endif
}

/* border resize */

static void
current_origin (RiftPlugin *rp, gint *x, gint *y)
{
  GtkWindow *win = GTK_WINDOW (rp->popup);
#ifdef HAVE_GTK_LAYER_SHELL
  if (gtk_layer_is_layer_window (win))
    {
      GdkRectangle g = { 0 };
      GdkMonitor *m = gtk_layer_get_monitor (win);
      if (m)
        gdk_monitor_get_geometry (m, &g);
      *x = g.x + gtk_layer_get_margin (win, GTK_LAYER_SHELL_EDGE_LEFT);
      *y = g.y + gtk_layer_get_margin (win, GTK_LAYER_SHELL_EDGE_TOP);
      return;
    }
#endif
  gdk_window_get_origin (gtk_widget_get_window (rp->popup), x, y);
}

static void
apply_geometry (RiftPlugin *rp, gint x, gint y, gint w, gint h)
{
  GtkWindow *win = GTK_WINDOW (rp->popup);
  gtk_widget_set_size_request (rp->popup, w, h);
#ifdef HAVE_GTK_LAYER_SHELL
  if (gtk_layer_is_layer_window (win))
    {
      GdkRectangle g = { 0 };
      GdkMonitor *m = gtk_layer_get_monitor (win);
      if (m)
        gdk_monitor_get_geometry (m, &g);
      gtk_layer_set_margin (win, GTK_LAYER_SHELL_EDGE_LEFT, x - g.x);
      gtk_layer_set_margin (win, GTK_LAYER_SHELL_EDGE_TOP,  y - g.y);
      return;
    }
#endif
  gtk_window_move (win, x, y);
  gdk_window_move_resize (gtk_widget_get_window (rp->popup), x, y, w, h);
}

static void
drag_end (RiftPlugin *rp)
{
  if (rp->dragging)
    gdk_seat_ungrab (gdk_display_get_default_seat (gdk_display_get_default ()));
  rp->dragging = FALSE;
  rp->waiting  = FALSE;
}

static void
drag_move (RiftPlugin *rp, gint lx, gint ly)
{
  /* last resize hasn't landed yet, wait for it */
  if (rp->waiting && g_get_monotonic_time () - rp->wait_since < 100000)
    return;
  rp->waiting = FALSE;

  gint w = gtk_widget_get_allocated_width (rp->popup);
  gint h = gtk_widget_get_allocated_height (rp->popup);
  gint x = rp->win_x, y = rp->win_y;
  gint nw = w, nh = h;

  if (rp->drag_edges & E_R) nw = lx + rp->grab_dx;
  if (rp->drag_edges & E_L) nw = w - (lx - rp->grab_dx);
  if (rp->drag_edges & E_B) nh = ly + rp->grab_dy;
  if (rp->drag_edges & E_T) nh = h - (ly - rp->grab_dy);

  GdkRectangle g = { 0, 0, G_MAXINT / 4, G_MAXINT / 4 };
  GdkMonitor *m = gdk_display_get_monitor_at_window (gdk_display_get_default (), gtk_widget_get_window (rp->popup));
  if (m)
    gdk_monitor_get_workarea (m, &g);

  gint right = x + w, bottom = y + h;
  nw = CLAMP (nw, RIFT_MIN_W, RIFT_MAX_W);
  nh = CLAMP (nh, RIFT_MIN_H, RIFT_MAX_H);
  if (rp->drag_edges & E_L) nw = MIN (nw, right - g.x);
  else                      nw = MIN (nw, g.x + g.width - x);
  if (rp->drag_edges & E_T) nh = MIN (nh, bottom - g.y);
  else                      nh = MIN (nh, g.y + g.height - y);

  if (nw == w && nh == h)
    return;

  gint nx = (rp->drag_edges & E_L) ? right - nw : x;   /* the far edge stays put */
  gint ny = (rp->drag_edges & E_T) ? bottom - nh : y;

  rp->win_x = nx;
  rp->win_y = ny;
  rp->want_w = nw;
  rp->want_h = nh;
  rp->waiting = TRUE;
  rp->wait_since = g_get_monotonic_time ();
  rp->cfg.popup_width  = nw;
  rp->cfg.popup_height = nh;
  apply_geometry (rp, nx, ny, nw, nh);
}

static gboolean
edge_press (GtkWidget *e, GdkEventButton *ev, RiftPlugin *rp)
{
  if (ev->button != 1)
    return FALSE;
  gint lx, ly;
  gtk_widget_translate_coordinates (e, rp->popup, (gint) ev->x, (gint) ev->y, &lx, &ly);
  gint w = gtk_widget_get_allocated_width (rp->popup);
  gint h = gtk_widget_get_allocated_height (rp->popup);

  rp->drag_edges = GPOINTER_TO_UINT (g_object_get_data (G_OBJECT (e), "edges"));
  rp->dragging   = TRUE;
  rp->waiting    = FALSE;
  rp->grab_dx    = (rp->drag_edges & E_R) ? w - lx : lx;
  rp->grab_dy    = (rp->drag_edges & E_B) ? h - ly : ly;
  current_origin (rp, &rp->win_x, &rp->win_y);

  /* grab the pointer so the drag keeps going when the mouse leaves the 6px strip */
  gdk_seat_grab (gdk_display_get_default_seat (gdk_display_get_default ()),
                 gtk_widget_get_window (rp->popup),
                 GDK_SEAT_CAPABILITY_POINTER, TRUE, NULL, NULL, NULL, NULL);
  return TRUE;
}

static gboolean
edge_motion (GtkWidget *e, GdkEventMotion *ev, RiftPlugin *rp)
{
  if (!rp->dragging)
    return FALSE;
  gint lx, ly;
  gtk_widget_translate_coordinates (e, rp->popup, (gint) ev->x, (gint) ev->y, &lx, &ly);
  drag_move (rp, lx, ly);
  return TRUE;
}

/* motion while the pointer is outside the edge strips (grab sends it here) */
static gboolean
win_motion (GtkWidget *w, GdkEventMotion *ev, RiftPlugin *rp)
{
  if (!rp->dragging)
    return FALSE;
  drag_move (rp, (gint) ev->x, (gint) ev->y);
  return TRUE;
}

static gboolean
edge_release (GtkWidget *e, GdkEventButton *ev, RiftPlugin *rp)
{
  if (!rp->dragging)
    return FALSE;
  drag_end (rp);
  rift_config_save (rp);
  return TRUE;
}

static void
on_allocate (GtkWidget *w, GdkRectangle *a, RiftPlugin *rp)
{
  if (rp->waiting && a->width == rp->want_w && a->height == rp->want_h)
    rp->waiting = FALSE;
}

static const struct { guint edges; GtkAlign ha, va; const char *cursor; } edge_spec[8] = {
  { E_L,       GTK_ALIGN_START, GTK_ALIGN_FILL,  "ew-resize"   },
  { E_R,       GTK_ALIGN_END,   GTK_ALIGN_FILL,  "ew-resize"   },
  { E_T,       GTK_ALIGN_FILL,  GTK_ALIGN_START, "ns-resize"   },
  { E_B,       GTK_ALIGN_FILL,  GTK_ALIGN_END,   "ns-resize"   },
  { E_T | E_L, GTK_ALIGN_START, GTK_ALIGN_START, "nwse-resize" },
  { E_T | E_R, GTK_ALIGN_END,   GTK_ALIGN_START, "nesw-resize" },
  { E_B | E_L, GTK_ALIGN_START, GTK_ALIGN_END,   "nesw-resize" },
  { E_B | E_R, GTK_ALIGN_END,   GTK_ALIGN_END,   "nwse-resize" },
};

static void
edge_realize (GtkWidget *e, gpointer data)
{
  GdkCursor *c = gdk_cursor_new_from_name (gtk_widget_get_display (e), data);
  gdk_window_set_cursor (gtk_widget_get_window (e), c);
  g_clear_object (&c);
}

static void
add_edges (RiftPlugin *rp, GtkWidget *overlay)
{
  /* no resizing toward the panel */
  GtkArrowType arrow = xfce_panel_plugin_arrow_type (rp->plugin);
  guint blocked = arrow == GTK_ARROW_UP   ? E_B : arrow == GTK_ARROW_DOWN  ? E_T
                : arrow == GTK_ARROW_LEFT ? E_R : arrow == GTK_ARROW_RIGHT ? E_L : 0;

  for (gint i = 0; i < 8; i++)
    {
      GtkWidget *e = gtk_event_box_new ();
      gtk_widget_set_app_paintable (e, TRUE);
      gtk_widget_set_halign (e, edge_spec[i].ha);
      gtk_widget_set_valign (e, edge_spec[i].va);
      gtk_widget_set_size_request (e, i >= 4 ? CORNER : (edge_spec[i].ha == GTK_ALIGN_FILL ? -1 : EDGE),
                                      i >= 4 ? CORNER : (edge_spec[i].va == GTK_ALIGN_FILL ? -1 : EDGE));
      gtk_widget_add_events (e, GDK_BUTTON_PRESS_MASK | GDK_BUTTON_RELEASE_MASK | GDK_BUTTON1_MOTION_MASK);
      g_object_set_data (G_OBJECT (e), "edges", GUINT_TO_POINTER (edge_spec[i].edges));
      g_signal_connect (e, "realize",              G_CALLBACK (edge_realize), (gpointer) edge_spec[i].cursor);
      g_signal_connect (e, "button-press-event",   G_CALLBACK (edge_press),   rp);
      g_signal_connect (e, "motion-notify-event",  G_CALLBACK (edge_motion),  rp);
      g_signal_connect (e, "button-release-event", G_CALLBACK (edge_release), rp);
      gtk_overlay_add_overlay (GTK_OVERLAY (overlay), e);
      gtk_widget_set_no_show_all (e, TRUE);
      gtk_widget_set_visible (e, rp->cfg.resizable && !(edge_spec[i].edges & blocked));
      rp->edges[i] = e;
    }
}

/* pages */

static void
on_menu_shown (GObject *o, GParamSpec *p, RiftPlugin *rp)
{
  gboolean shown = FALSE;
  g_object_get (o, "popup-shown", &shown, NULL);
  rp->menu_open = shown;
}

static void
on_settings_clicked (GtkButton *btn, RiftPlugin *rp)
{
  const char *exe = g_object_get_data (G_OBJECT (btn), "exe");
  GError *e = NULL;
  if (!g_spawn_command_line_async (exe, &e))
    {
      g_warning ("riftnetwork: %s", e->message);
      g_error_free (e);
    }
  rift_popup_hide (rp);
}

static GtkWidget *
make_page (RiftPlugin *rp, const char *title, const char *placeholder,
           const char *settings_label, const char *settings_exe)
{
  GtkWidget *page = gtk_box_new (GTK_ORIENTATION_VERTICAL, 8);

  GtkWidget *hdr = gtk_box_new (GTK_ORIENTATION_HORIZONTAL, 6);
  GtkWidget *lbl = gtk_label_new (title);
  gtk_style_context_add_class (gtk_widget_get_style_context (lbl), "rift-title");
  GtkWidget *spinner = gtk_spinner_new ();
  GtkWidget *adapter = gtk_combo_box_text_new ();
  gtk_widget_set_no_show_all (adapter, TRUE);
  g_signal_connect (adapter, "notify::popup-shown", G_CALLBACK (on_menu_shown), rp);
  GtkWidget *power = gtk_switch_new ();
  gtk_widget_set_valign (power, GTK_ALIGN_CENTER);
  gtk_box_pack_start (GTK_BOX (hdr), lbl,     FALSE, FALSE, 0);
  gtk_box_pack_start (GTK_BOX (hdr), spinner, FALSE, FALSE, 0);
  gtk_box_pack_end   (GTK_BOX (hdr), power,   FALSE, FALSE, 0);
  gtk_box_pack_end   (GTK_BOX (hdr), adapter, FALSE, FALSE, 0);

  GtkWidget *search = gtk_search_entry_new ();
  gtk_widget_set_no_show_all (search, !rp->cfg.show_search);

  GtkWidget *list = gtk_list_box_new ();
  gtk_list_box_set_selection_mode (GTK_LIST_BOX (list), GTK_SELECTION_NONE);
  gtk_list_box_set_activate_on_single_click (GTK_LIST_BOX (list), TRUE);
  gtk_style_context_add_class (gtk_widget_get_style_context (list), "rift-list");
  GtkWidget *ph = gtk_label_new (placeholder);
  gtk_label_set_line_wrap (GTK_LABEL (ph), TRUE);
  gtk_label_set_justify (GTK_LABEL (ph), GTK_JUSTIFY_CENTER);
  gtk_widget_set_margin_top (ph, 24);
  gtk_style_context_add_class (gtk_widget_get_style_context (ph), "dim-label");
  gtk_widget_show (ph);
  gtk_list_box_set_placeholder (GTK_LIST_BOX (list), ph);

  GtkWidget *scroll = gtk_scrolled_window_new (NULL, NULL);
  gtk_scrolled_window_set_policy (GTK_SCROLLED_WINDOW (scroll), GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
  gtk_widget_set_vexpand (scroll, TRUE);
  gtk_container_add (GTK_CONTAINER (scroll), list);

  gtk_box_pack_start (GTK_BOX (page), hdr,    FALSE, FALSE, 0);
  gtk_box_pack_start (GTK_BOX (page), search, FALSE, FALSE, 0);
  gtk_box_pack_start (GTK_BOX (page), scroll, TRUE,  TRUE,  0);

  /* footer: only when the settings program is installed */
  gchar *found = g_find_program_in_path (settings_exe);
  if (found)
    {
      GtkWidget *foot = gtk_button_new_with_label (settings_label);
      gtk_button_set_relief (GTK_BUTTON (foot), GTK_RELIEF_NONE);
      gtk_widget_set_halign (foot, GTK_ALIGN_START);
      g_object_set_data (G_OBJECT (foot), "exe", (gpointer) settings_exe);
      g_signal_connect (foot, "clicked", G_CALLBACK (on_settings_clicked), rp);
      gtk_box_pack_start (GTK_BOX (page), foot, FALSE, FALSE, 0);
    }
  g_free (found);

  g_object_set_data (G_OBJECT (page), "power",       power);
  g_object_set_data (G_OBJECT (page), "adapter",     adapter);
  g_object_set_data (G_OBJECT (page), "spinner",     spinner);
  g_object_set_data (G_OBJECT (page), "search",      search);
  g_object_set_data (G_OBJECT (page), "list",        list);
  g_object_set_data (G_OBJECT (page), "placeholder", ph);
  return page;
}

static void
on_tab_changed (GObject *stack, GParamSpec *p, RiftPlugin *rp)
{
  g_free (rp->last_tab);
  rp->last_tab = g_strdup (gtk_stack_get_visible_child_name (GTK_STACK (stack)));
}

/* build / show / hide */

static gboolean
destroy_idle (gpointer data)
{
  RiftPlugin *rp = data;
  rp->destroy_id = 0;
  rift_popup_destroy (rp);
  return G_SOURCE_REMOVE;
}

static void
on_popup_hidden (GtkWidget *w, RiftPlugin *rp)
{
  drag_end (rp);
  rp->menu_open = FALSE;
  gtk_toggle_button_set_active (GTK_TOGGLE_BUTTON (rp->button), FALSE);
  /* throw it all away so the next open is clean (no half typed passwords,
   * no open rows). idle so the panel's hide handler runs first */
  if (!rp->destroy_id)
    rp->destroy_id = g_idle_add (destroy_idle, rp);
}

static GtkWidget *
build_popup (RiftPlugin *rp)
{
  rift_popup_restyle (rp);

  GtkWidget *win = gtk_window_new (GTK_WINDOW_TOPLEVEL);
  gtk_widget_set_name (win, rp->css_id);
  gtk_widget_set_size_request (win, rp->cfg.popup_width, rp->cfg.popup_height);
  gtk_widget_set_app_paintable (win, TRUE);
  if (can_composite (win))
    gtk_widget_set_visual (win, gdk_screen_get_rgba_visual (gtk_widget_get_screen (win)));

  GtkWidget *wifi = NULL, *bt = NULL, *content;
  if (rp->mode != RIFT_MODE_BLUETOOTH)
    wifi = make_page (rp, "Wi-Fi", "Searching for networks…",
                     "Network settings…", "nm-connection-editor");
  if (rp->mode != RIFT_MODE_WIFI)
    bt = make_page (rp, "Bluetooth", "Searching for devices…",
                    "Bluetooth settings…", "blueman-manager");

  GtkWidget *stack = NULL;
  if (wifi && bt)
    {
      GtkWidget *sw = gtk_stack_switcher_new ();
      stack   = gtk_stack_new ();
      content = gtk_box_new (GTK_ORIENTATION_VERTICAL, 10);
      gtk_stack_set_transition_duration (GTK_STACK (stack), 200);
      gtk_stack_add_titled (GTK_STACK (stack), wifi, "wifi", "Wi-Fi");
      gtk_stack_add_titled (GTK_STACK (stack), bt,   "bt",   "Bluetooth");
      gtk_stack_switcher_set_stack (GTK_STACK_SWITCHER (sw), GTK_STACK (stack));
      gtk_widget_set_halign (sw, GTK_ALIGN_CENTER);
      gtk_box_pack_start (GTK_BOX (content), sw,    FALSE, FALSE, 0);
      gtk_box_pack_start (GTK_BOX (content), stack, TRUE,  TRUE,  0);
      g_object_set_data (G_OBJECT (win), "stack", stack);
    }
  else
    content = wifi ? wifi : bt;

  gint m = MAX (12, rp->cfg.radius / 2 + 4);   /* keep stuff off the rounded corners */
  gtk_widget_set_margin_start  (content, m);
  gtk_widget_set_margin_end    (content, m);
  gtk_widget_set_margin_top    (content, m);
  gtk_widget_set_margin_bottom (content, m);

  GtkWidget *overlay = gtk_overlay_new ();
  gtk_container_add (GTK_CONTAINER (overlay), content);
  gtk_container_add (GTK_CONTAINER (win), overlay);
  gtk_widget_show_all (overlay);
  add_edges (rp, overlay);

  if (stack)
    {
      const char *tab = rp->cfg.start_tab == RIFT_TAB_BT ? "bt"
                      : rp->cfg.start_tab == RIFT_TAB_LAST && rp->last_tab ? rp->last_tab : "wifi";
      gtk_stack_set_visible_child_name (GTK_STACK (stack), tab);
      gtk_stack_set_transition_type (GTK_STACK (stack), GTK_STACK_TRANSITION_TYPE_SLIDE_LEFT_RIGHT);
      g_signal_connect (stack, "notify::visible-child-name", G_CALLBACK (on_tab_changed), rp);
    }

  /* before the panel's handlers, so we run first */
  g_signal_connect (win, "draw",                        G_CALLBACK (popup_draw),      rp);
  g_signal_connect (win, "key-press-event",             G_CALLBACK (on_key),          rp);
  g_signal_connect (win, "button-press-event",          G_CALLBACK (on_press),        rp);
  g_signal_connect (win, "notify::has-toplevel-focus",  G_CALLBACK (on_focus),        rp);
  g_signal_connect (win, "size-allocate",               G_CALLBACK (on_allocate),     rp);
  g_signal_connect (win, "hide",                        G_CALLBACK (on_popup_hidden), rp);
  g_signal_connect (win, "delete-event",                G_CALLBACK (gtk_widget_hide_on_delete), NULL);

  gtk_widget_add_events (win, GDK_POINTER_MOTION_MASK | GDK_BUTTON_RELEASE_MASK);
  g_signal_connect (win, "motion-notify-event",         G_CALLBACK (win_motion),      rp);
  g_signal_connect (win, "button-release-event",        G_CALLBACK (edge_release),    rp);

  if (wifi && rp->wifi)
    rift_wifi_attach (rp->wifi, wifi);
  if (bt && rp->bt)
    rift_bt_attach (rp->bt, bt);
  return win;
}

#if !HAVE_POPUP_WINDOW
/* 4.18 fallback (X11): our on_key/on_press already handle closing */
static void
fb_hidden (GtkWidget *w, RiftPlugin *rp)
{
  gdk_seat_ungrab (gdk_display_get_default_seat (gdk_display_get_default ()));
  xfce_panel_plugin_block_autohide (rp->plugin, FALSE);
}

static void
fallback_popup (RiftPlugin *rp, GtkWindow *win)
{
  gint x, y;
  gtk_window_set_type_hint (win, GDK_WINDOW_TYPE_HINT_UTILITY);
  gtk_window_set_decorated (win, FALSE);
  gtk_window_set_resizable (win, FALSE);
  gtk_window_set_skip_taskbar_hint (win, TRUE);
  gtk_window_set_skip_pager_hint (win, TRUE);
  gtk_window_set_keep_above (win, TRUE);
  gtk_window_stick (win);
  g_signal_connect (win, "hide", G_CALLBACK (fb_hidden), rp);

  xfce_panel_plugin_block_autohide (rp->plugin, TRUE);
  xfce_panel_plugin_position_widget (rp->plugin, GTK_WIDGET (win), rp->button, &x, &y);
  gtk_window_move (win, x, y);
  gtk_widget_show (GTK_WIDGET (win));

  for (gint i = 0; i < 25; i++)
    {
      if (gdk_seat_grab (gdk_display_get_default_seat (gdk_display_get_default ()),
                         gtk_widget_get_window (GTK_WIDGET (win)),
                         GDK_SEAT_CAPABILITY_ALL, TRUE, NULL, NULL, NULL, NULL) == GDK_GRAB_SUCCESS)
        break;
      g_usleep (10000);
    }
}
#endif

void
rift_popup_show (RiftPlugin *rp)
{
  /* old popup still waiting to die, kill it so we start clean */
  if (rp->destroy_id)
    {
      g_source_remove (rp->destroy_id);
      rp->destroy_id = 0;
      rift_popup_destroy (rp);
    }

  if (rp->popup && gtk_widget_get_visible (rp->popup))
    {
      if (rp->anim_dir < 0)       /* reopened while closing, go back */
        anim_start (rp, +1);
      return;
    }

  if (!rp->popup)
    rp->popup = build_popup (rp);

  rp->anim_lin = animations_on (rp) ? 0.0 : 1.0;
  rp->anim_dir = 0;

#if HAVE_POPUP_WINDOW
  xfce_panel_plugin_popup_window (rp->plugin, GTK_WINDOW (rp->popup), rp->button);
#else
  fallback_popup (rp, GTK_WINDOW (rp->popup));
#endif

  if (animations_on (rp))
    anim_start (rp, +1);
}

void
rift_popup_show_page (RiftPlugin *rp, const char *page)
{
  if (!gtk_toggle_button_get_active (GTK_TOGGLE_BUTTON (rp->button)))
    gtk_toggle_button_set_active (GTK_TOGGLE_BUTTON (rp->button), TRUE);
  else
    rift_popup_show (rp);
  GtkWidget *stack = rp->popup ? g_object_get_data (G_OBJECT (rp->popup), "stack") : NULL;
  if (stack)
    gtk_stack_set_visible_child_name (GTK_STACK (stack), page);
}

void
rift_popup_hide (RiftPlugin *rp)
{
  begin_close (rp);
}

void
rift_popup_destroy (RiftPlugin *rp)
{
  if (rp->destroy_id)
    {
      g_source_remove (rp->destroy_id);
      rp->destroy_id = 0;
    }
  if (!rp->popup)
    return;
  if (rp->tick_id)
    gtk_widget_remove_tick_callback (rp->popup, rp->tick_id);
  rp->tick_id  = 0;
  rp->anim_dir = 0;
  drag_end (rp);
  g_signal_handlers_disconnect_by_data (rp->popup, rp);
  GtkWidget *stack = g_object_get_data (G_OBJECT (rp->popup), "stack");
  if (stack)
    g_signal_handlers_disconnect_by_data (stack, rp);
  gtk_widget_destroy (rp->popup);
  rp->popup = NULL;
  memset (rp->edges, 0, sizeof rp->edges);
  if (gtk_toggle_button_get_active (GTK_TOGGLE_BUTTON (rp->button)))
    gtk_toggle_button_set_active (GTK_TOGGLE_BUTTON (rp->button), FALSE);
}
