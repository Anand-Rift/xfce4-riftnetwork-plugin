#include "rift.h"

/* load / save */

void
rift_config_defaults (RiftConfig *c)
{
  c->popup_width  = 380;
  c->popup_height = 460;
  c->style        = RIFT_STYLE_THEME;
  gdk_rgba_parse (&c->bg,     "rgba(28,30,38,0.72)");
  gdk_rgba_parse (&c->fg,     "rgb(240,242,247)");
  gdk_rgba_parse (&c->accent, "rgb(61,174,233)");
  gdk_rgba_parse (&c->border, "rgba(255,255,255,0.16)");
  c->radius       = 12;
  c->anim         = RIFT_ANIM_FADE_SLIDE;
  c->anim_ms      = 200;
  c->show_search  = TRUE;
  c->resizable    = TRUE;
  c->show_pct     = FALSE;
  c->start_tab    = RIFT_TAB_LAST;
}

static void
read_color (XfceRc *rc, const char *key, GdkRGBA *out)
{
  GdkRGBA tmp;
  const char *s = xfce_rc_read_entry (rc, key, NULL);
  if (s && gdk_rgba_parse (&tmp, s))
    *out = tmp;
}

static void
write_color (XfceRc *rc, const char *key, const GdkRGBA *c)
{
  gchar *s = gdk_rgba_to_string (c);
  xfce_rc_write_entry (rc, key, s);
  g_free (s);
}

void
rift_config_load (RiftPlugin *rp)
{
  RiftConfig *c = &rp->cfg;
  rift_config_defaults (c);

  gchar *file = xfce_panel_plugin_lookup_rc_file (rp->plugin);
  if (!file)
    return;
  XfceRc *rc = xfce_rc_simple_open (file, TRUE);
  g_free (file);
  if (!rc)
    return;

  c->popup_width  = CLAMP (xfce_rc_read_int_entry (rc, "popup_width",  c->popup_width),  RIFT_MIN_W, RIFT_MAX_W);
  c->popup_height = CLAMP (xfce_rc_read_int_entry (rc, "popup_height", c->popup_height), RIFT_MIN_H, RIFT_MAX_H);
  c->style        = CLAMP (xfce_rc_read_int_entry (rc, "style",     c->style),     0, RIFT_STYLE_GLASS);
  c->radius       = CLAMP (xfce_rc_read_int_entry (rc, "radius",    c->radius),    0, 32);
  c->anim         = CLAMP (xfce_rc_read_int_entry (rc, "anim",      c->anim),      0, RIFT_ANIM_ZOOM);
  c->anim_ms      = CLAMP (xfce_rc_read_int_entry (rc, "anim_ms",   c->anim_ms),   60, 800);
  c->start_tab    = CLAMP (xfce_rc_read_int_entry (rc, "start_tab", c->start_tab), 0, RIFT_TAB_LAST);
  c->show_search  = xfce_rc_read_bool_entry (rc, "show_search", c->show_search);
  c->resizable    = xfce_rc_read_bool_entry (rc, "resizable",   c->resizable);
  c->show_pct     = xfce_rc_read_bool_entry (rc, "show_pct",    c->show_pct);
  read_color (rc, "bg",     &c->bg);
  read_color (rc, "fg",     &c->fg);
  read_color (rc, "accent", &c->accent);
  read_color (rc, "border", &c->border);
  xfce_rc_close (rc);
}

void
rift_config_save (RiftPlugin *rp)
{
  RiftConfig *c = &rp->cfg;
  gchar *file = xfce_panel_plugin_save_location (rp->plugin, TRUE);
  if (!file)
    return;
  XfceRc *rc = xfce_rc_simple_open (file, FALSE);
  g_free (file);
  if (!rc)
    return;

  xfce_rc_write_int_entry  (rc, "popup_width",  c->popup_width);
  xfce_rc_write_int_entry  (rc, "popup_height", c->popup_height);
  xfce_rc_write_int_entry  (rc, "style",        c->style);
  xfce_rc_write_int_entry  (rc, "radius",       c->radius);
  xfce_rc_write_int_entry  (rc, "anim",         c->anim);
  xfce_rc_write_int_entry  (rc, "anim_ms",      c->anim_ms);
  xfce_rc_write_int_entry  (rc, "start_tab",    c->start_tab);
  xfce_rc_write_bool_entry (rc, "show_search",  c->show_search);
  xfce_rc_write_bool_entry (rc, "resizable",    c->resizable);
  xfce_rc_write_bool_entry (rc, "show_pct",     c->show_pct);
  write_color (rc, "bg",     &c->bg);
  write_color (rc, "fg",     &c->fg);
  write_color (rc, "accent", &c->accent);
  write_color (rc, "border", &c->border);
  xfce_rc_close (rc);
}

/* Properties dialog (live) */

typedef struct {
  RiftPlugin *rp;
  gboolean    loading;
  GtkWidget  *style, *bg, *fg, *accent, *border, *radius, *color_box, *glass_note;
  GtkWidget  *anim, *anim_ms;
  GtkWidget  *search, *resizable, *show_pct, *start_tab, *width, *height;
} Dlg;

static void
dlg_sensitivity (Dlg *d)
{
  gtk_widget_set_sensitive (d->color_box, d->rp->cfg.style != RIFT_STYLE_THEME);
  gtk_widget_set_sensitive (d->anim_ms,   d->rp->cfg.anim  != RIFT_ANIM_NONE);
}

/* copy controls into cfg and restyle now, popup rebuilds on next open */
static void
dlg_changed (GtkWidget *w, Dlg *d)
{
  if (d->loading)
    return;
  RiftConfig *c = &d->rp->cfg;

  c->style   = gtk_combo_box_get_active (GTK_COMBO_BOX (d->style));
  gtk_color_chooser_get_rgba (GTK_COLOR_CHOOSER (d->bg),     &c->bg);
  gtk_color_chooser_get_rgba (GTK_COLOR_CHOOSER (d->fg),     &c->fg);
  gtk_color_chooser_get_rgba (GTK_COLOR_CHOOSER (d->accent), &c->accent);
  gtk_color_chooser_get_rgba (GTK_COLOR_CHOOSER (d->border), &c->border);
  c->radius      = gtk_spin_button_get_value_as_int (GTK_SPIN_BUTTON (d->radius));
  c->anim        = gtk_combo_box_get_active (GTK_COMBO_BOX (d->anim));
  c->anim_ms     = gtk_spin_button_get_value_as_int (GTK_SPIN_BUTTON (d->anim_ms));
  c->show_search = gtk_toggle_button_get_active (GTK_TOGGLE_BUTTON (d->search));
  c->resizable   = gtk_toggle_button_get_active (GTK_TOGGLE_BUTTON (d->resizable));
  c->show_pct    = gtk_toggle_button_get_active (GTK_TOGGLE_BUTTON (d->show_pct));
  c->start_tab   = gtk_combo_box_get_active (GTK_COMBO_BOX (d->start_tab));
  c->popup_width  = gtk_spin_button_get_value_as_int (GTK_SPIN_BUTTON (d->width));
  c->popup_height = gtk_spin_button_get_value_as_int (GTK_SPIN_BUTTON (d->height));

  dlg_sensitivity (d);
  rift_popup_destroy (d->rp);
  rift_popup_restyle (d->rp);
  rift_panel_refresh (d->rp);
}

static void
dlg_load (Dlg *d)
{
  RiftConfig *c = &d->rp->cfg;
  d->loading = TRUE;
  gtk_combo_box_set_active (GTK_COMBO_BOX (d->style), c->style);
  gtk_color_chooser_set_rgba (GTK_COLOR_CHOOSER (d->bg),     &c->bg);
  gtk_color_chooser_set_rgba (GTK_COLOR_CHOOSER (d->fg),     &c->fg);
  gtk_color_chooser_set_rgba (GTK_COLOR_CHOOSER (d->accent), &c->accent);
  gtk_color_chooser_set_rgba (GTK_COLOR_CHOOSER (d->border), &c->border);
  gtk_spin_button_set_value (GTK_SPIN_BUTTON (d->radius),  c->radius);
  gtk_combo_box_set_active (GTK_COMBO_BOX (d->anim), c->anim);
  gtk_spin_button_set_value (GTK_SPIN_BUTTON (d->anim_ms), c->anim_ms);
  gtk_toggle_button_set_active (GTK_TOGGLE_BUTTON (d->search),    c->show_search);
  gtk_toggle_button_set_active (GTK_TOGGLE_BUTTON (d->resizable), c->resizable);
  gtk_toggle_button_set_active (GTK_TOGGLE_BUTTON (d->show_pct), c->show_pct);
  gtk_combo_box_set_active (GTK_COMBO_BOX (d->start_tab), c->start_tab);
  gtk_spin_button_set_value (GTK_SPIN_BUTTON (d->width),  c->popup_width);
  gtk_spin_button_set_value (GTK_SPIN_BUTTON (d->height), c->popup_height);
  d->loading = FALSE;
  dlg_sensitivity (d);
}

#define RESP_DEFAULTS 1

static void
on_response (GtkDialog *dlg, gint resp, Dlg *d)
{
  if (resp == RESP_DEFAULTS)
    {
      rift_config_defaults (&d->rp->cfg);
      dlg_load (d);
      dlg_changed (NULL, d);
      return;
    }
  rift_config_save (d->rp);
  xfce_panel_plugin_unblock_menu (d->rp->plugin);
  gtk_widget_destroy (GTK_WIDGET (dlg));
  g_free (d);
}

/* --- small builders --- */

static GtkWidget *
new_grid (void)
{
  GtkWidget *g = gtk_grid_new ();
  gtk_grid_set_row_spacing (GTK_GRID (g), 8);
  gtk_grid_set_column_spacing (GTK_GRID (g), 16);
  gtk_container_set_border_width (GTK_CONTAINER (g), 14);
  return g;
}

static void
row (GtkWidget *grid, gint r, const char *label, GtkWidget *w)
{
  GtkWidget *l = gtk_label_new_with_mnemonic (label);
  gtk_widget_set_halign (l, GTK_ALIGN_START);
  gtk_label_set_mnemonic_widget (GTK_LABEL (l), w);
  gtk_widget_set_hexpand (w, TRUE);
  gtk_grid_attach (GTK_GRID (grid), l, 0, r, 1, 1);
  gtk_grid_attach (GTK_GRID (grid), w, 1, r, 1, 1);
}

static GtkWidget *
combo (Dlg *d, const char *const *items)
{
  GtkWidget *c = gtk_combo_box_text_new ();
  for (; *items; items++)
    gtk_combo_box_text_append_text (GTK_COMBO_BOX_TEXT (c), *items);
  g_signal_connect (c, "changed", G_CALLBACK (dlg_changed), d);
  return c;
}

static GtkWidget *
color (Dlg *d, const char *title)
{
  GtkWidget *b = gtk_color_button_new ();
  gtk_color_chooser_set_use_alpha (GTK_COLOR_CHOOSER (b), TRUE);
  gtk_color_button_set_title (GTK_COLOR_BUTTON (b), title);
  g_signal_connect (b, "color-set", G_CALLBACK (dlg_changed), d);
  return b;
}

static GtkWidget *
spin (Dlg *d, gint lo, gint hi, gint step)
{
  GtkWidget *s = gtk_spin_button_new_with_range (lo, hi, step);
  g_signal_connect (s, "value-changed", G_CALLBACK (dlg_changed), d);
  return s;
}

static GtkWidget *
check (Dlg *d, const char *label)
{
  GtkWidget *c = gtk_check_button_new_with_mnemonic (label);
  g_signal_connect (c, "toggled", G_CALLBACK (dlg_changed), d);
  return c;
}

static GtkWidget *
note (const char *text)
{
  GtkWidget *l = gtk_label_new (text);
  gtk_label_set_line_wrap (GTK_LABEL (l), TRUE);
  gtk_label_set_max_width_chars (GTK_LABEL (l), 44);
  gtk_label_set_xalign (GTK_LABEL (l), 0);
  gtk_style_context_add_class (gtk_widget_get_style_context (l), "dim-label");
  return l;
}

void
rift_config_dialog (RiftPlugin *rp)
{
  static const char *const styles[] = { "Follow GTK theme", "Solid color", "Liquid glass", NULL };
  static const char *const anims[]  = { "None", "Fade", "Slide", "Fade + slide", "Zoom", NULL };
  static const char *const tabs[]   = { "Wi-Fi", "Bluetooth", "Last used", NULL };

  Dlg *d = g_new0 (Dlg, 1);
  d->rp = rp;
  xfce_panel_plugin_block_menu (rp->plugin);
  rift_popup_destroy (rp);

  GtkWidget *dlg = gtk_dialog_new_with_buttons (xfce_panel_plugin_get_display_name (rp->plugin), NULL, 0,
                                                "Restore _Defaults", RESP_DEFAULTS,
                                                "_Close", GTK_RESPONSE_CLOSE, NULL);
  gtk_window_set_icon_name (GTK_WINDOW (dlg), rp->mode == RIFT_MODE_BLUETOOTH ? "bluetooth" : "network-wireless");
  gtk_window_set_default_size (GTK_WINDOW (dlg), 420, -1);
  GtkWidget *nb = gtk_notebook_new ();

  /* Appearance */
  GtkWidget *g = new_grid ();
  d->style = combo (d, styles);
  d->radius = spin (d, 0, 32, 1);
  row (g, 0, "_Style",         d->style);
  row (g, 1, "Corner _radius", d->radius);

  d->color_box = new_grid ();
  gtk_container_set_border_width (GTK_CONTAINER (d->color_box), 0);
  d->bg     = color (d, "Background");
  d->fg     = color (d, "Text");
  d->accent = color (d, "Accent");
  d->border = color (d, "Border");
  row (d->color_box, 0, "_Background", d->bg);
  row (d->color_box, 1, "_Text",       d->fg);
  row (d->color_box, 2, "_Border",     d->border);
  gtk_grid_attach (GTK_GRID (g), d->color_box, 0, 2, 2, 1);
  row (g, 3, "_Accent", d->accent);
  gtk_grid_attach (GTK_GRID (g),
                   note ("Accent applies to every style. Lower the background’s alpha for a see-through "
                         "look; Liquid glass adds a sheen and a lit rim. True background blur needs "
                         "compositor support that labwc and xfwm4 don’t offer, so glass is a "
                         "translucent pane rather than frosted."), 0, 4, 2, 1);
  if (!gdk_screen_is_composited (gdk_screen_get_default ()))
    gtk_grid_attach (GTK_GRID (g),
                     note ("⚠ No compositor detected: transparency, rounded corners and animations are off. "
                           "On xfwm4 enable it in Window Manager Tweaks → Compositor."), 0, 5, 2, 1);
  gtk_notebook_append_page (GTK_NOTEBOOK (nb), g, gtk_label_new ("Appearance"));

  /* Animation */
  g = new_grid ();
  d->anim    = combo (d, anims);
  d->anim_ms = spin (d, 60, 800, 10);
  row (g, 0, "_Open/close effect", d->anim);
  row (g, 1, "_Duration (ms)",     d->anim_ms);
  gtk_grid_attach (GTK_GRID (g), note ("Closing runs a little faster than opening."), 0, 2, 2, 1);
  gtk_notebook_append_page (GTK_NOTEBOOK (nb), g, gtk_label_new ("Animation"));

  /* Behavior */
  g = new_grid ();
  d->search    = check (d, "Show _search bar");
  d->resizable = check (d, "Resize by dragging the _edges");
  d->show_pct  = check (d, "Show Wi-Fi _percentage next to the icon");
  d->start_tab = combo (d, tabs);
  d->width     = spin (d, RIFT_MIN_W, RIFT_MAX_W, 10);
  d->height    = spin (d, RIFT_MIN_H, RIFT_MAX_H, 10);
  gtk_grid_attach (GTK_GRID (g), d->search,    0, 0, 2, 1);
  gtk_grid_attach (GTK_GRID (g), d->resizable, 0, 1, 2, 1);
  gtk_grid_attach (GTK_GRID (g), d->show_pct,  0, 2, 2, 1);
  row (g, 3, "Open on _tab",   d->start_tab);
  row (g, 4, "Popup _width",   d->width);
  row (g, 5, "Popup _height",  d->height);
  gtk_widget_set_sensitive (d->start_tab, rp->mode == RIFT_MODE_COMBINED);
  gtk_notebook_append_page (GTK_NOTEBOOK (nb), g, gtk_label_new ("Behavior"));

  gtk_box_pack_start (GTK_BOX (gtk_dialog_get_content_area (GTK_DIALOG (dlg))), nb, TRUE, TRUE, 0);
  dlg_load (d);
  g_signal_connect (dlg, "response", G_CALLBACK (on_response), d);
  gtk_widget_show_all (dlg);
}
