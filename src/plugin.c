#include "rift.h"

static RiftMode
mode_from_name (const char *name)
{
  if (g_str_has_suffix (name, "-wifi"))
    return RIFT_MODE_WIFI;
  if (g_str_has_suffix (name, "-bluetooth"))
    return RIFT_MODE_BLUETOOTH;
  return RIFT_MODE_COMBINED;
}

static void
on_toggled (GtkToggleButton *b, RiftPlugin *rp)
{
  if (gtk_toggle_button_get_active (b))
    rift_popup_show (rp);
  else
    rift_popup_hide (rp);
}

static gboolean
on_size_changed (XfcePanelPlugin *plugin, gint size, RiftPlugin *rp)
{
  gint px = xfce_panel_plugin_get_icon_size (plugin);
  gtk_image_set_pixel_size (GTK_IMAGE (rp->wifi_icon), px);
  gtk_image_set_pixel_size (GTK_IMAGE (rp->bt_icon), px);
  return TRUE;
}

static void
on_mode_changed (XfcePanelPlugin *plugin, XfcePanelPluginMode mode, RiftPlugin *rp)
{
  gtk_orientable_set_orientation (GTK_ORIENTABLE (rp->icon_box),
                                  xfce_panel_plugin_get_orientation (plugin));
  on_size_changed (plugin, xfce_panel_plugin_get_size (plugin), rp);
}

static void
on_configure (XfcePanelPlugin *plugin, RiftPlugin *rp)
{
  rift_config_dialog (rp);
}

static void
on_save (XfcePanelPlugin *plugin, RiftPlugin *rp)
{
  rift_config_save (rp);
}

static void
on_free (XfcePanelPlugin *plugin, RiftPlugin *rp)
{
  rift_popup_cleanup (rp);
  if (rp->wifi)
    rift_wifi_free (rp->wifi);
  if (rp->bt)
    rift_bt_free (rp->bt);
  g_free (rp);
}

static void
rift_construct (XfcePanelPlugin *plugin)
{
  RiftPlugin *rp = g_new0 (RiftPlugin, 1);
  rp->plugin = plugin;
  rp->mode   = mode_from_name (xfce_panel_plugin_get_name (plugin));
  rift_config_load (rp);

  rp->button    = xfce_panel_create_toggle_button ();
  rp->icon_box  = gtk_box_new (xfce_panel_plugin_get_orientation (plugin), 2);
  rp->wifi_icon = gtk_image_new_from_icon_name ("network-wireless-offline-symbolic", GTK_ICON_SIZE_BUTTON);
  rp->bt_icon   = gtk_image_new_from_icon_name ("bluetooth-disabled-symbolic",       GTK_ICON_SIZE_BUTTON);

  rp->pct_label = gtk_label_new (NULL);
  gtk_style_context_add_class (gtk_widget_get_style_context (rp->pct_label), "rift-sub");
  gtk_widget_set_no_show_all (rp->pct_label, TRUE);

  gtk_box_pack_start (GTK_BOX (rp->icon_box), rp->wifi_icon, FALSE, FALSE, 0);
  gtk_box_pack_start (GTK_BOX (rp->icon_box), rp->pct_label, FALSE, FALSE, 0);
  gtk_box_pack_start (GTK_BOX (rp->icon_box), rp->bt_icon,   FALSE, FALSE, 0);
  gtk_container_add (GTK_CONTAINER (rp->button), rp->icon_box);
  gtk_container_add (GTK_CONTAINER (plugin), rp->button);

  xfce_panel_plugin_add_action_widget (plugin, rp->button);
  xfce_panel_plugin_set_small (plugin, TRUE);
  xfce_panel_plugin_menu_show_configure (plugin);

  g_signal_connect (rp->button, "toggled",          G_CALLBACK (on_toggled),      rp);
  g_signal_connect (plugin,     "size-changed",     G_CALLBACK (on_size_changed), rp);
  g_signal_connect (plugin,     "mode-changed",     G_CALLBACK (on_mode_changed), rp);
  g_signal_connect (plugin,     "configure-plugin", G_CALLBACK (on_configure),    rp);
  g_signal_connect (plugin,     "save",             G_CALLBACK (on_save),         rp);
  g_signal_connect (plugin,     "free-data",        G_CALLBACK (on_free),         rp);

  gtk_widget_show_all (rp->button);
  gtk_widget_set_visible (rp->wifi_icon, rp->mode != RIFT_MODE_BLUETOOTH);
  gtk_widget_set_visible (rp->bt_icon,   rp->mode != RIFT_MODE_WIFI);

  if (rp->mode != RIFT_MODE_BLUETOOTH)
    rp->wifi = rift_wifi_new (rp);
  if (rp->mode != RIFT_MODE_WIFI)
    rp->bt = rift_bt_new (rp);
}

XFCE_PANEL_PLUGIN_REGISTER (rift_construct);
