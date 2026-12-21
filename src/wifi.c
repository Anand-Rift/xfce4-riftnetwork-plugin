#include "rift.h"
#include <NetworkManager.h>

/* types */

typedef struct {
  RiftWifi      *w;
  gchar         *ssid;
  NMAccessPoint *ap;            /* strongest BSS for this SSID */
  gint           strength;
  gboolean       active, busy, saved;
  gboolean       secure, enterprise, sae, owe, wep;

  gchar *key, *iface;            /* key in w->rows, adapter this row belongs to */
  GtkWidget *row, *slide, *icon, *name, *status, *lock, *spinner, *btn, *chev;
  GtkWidget *revealer, *pw_box, *pw_entry, *details, *forget;
} WRow;

struct _RiftWifi {
  RiftPlugin    *rp;
  NMClient      *client;
  GCancellable  *cancel;
  NMAccessPoint *active_ap;      /* ap on the panel, watched for strength changes */
  guint          anim_id;
  gint           anim_frame;

  /* page widgets, NULL when the popup isn't built */
  GtkWidget  *page, *power, *adapter, *spinner, *search, *list, *placeholder;
  GHashTable *rows;              /* ssid -> WRow (owned by the row widget) */

  guint    refresh_id, scan_timer, tick_timer, spin_timeout;
  gboolean syncing;

  /* connection attempt / failure tracking */
  gchar   *attempt_ssid;
  gchar   *attempt_uuid;      /* uuid of the profile this attempt creates */
  gchar   *attempt_iface;     /* adapter the attempt runs on */
  gboolean attempt_new;
  gchar   *fail_ssid, *fail_msg;
  gboolean fail_reveal;
};

static void schedule_refresh (RiftWifi *w);

/* helpers */

static gchar *
bytes_ssid (GBytes *b)
{
  gsize len = 0;
  const guint8 *d = b ? g_bytes_get_data (b, &len) : NULL;
  return (d && len) ? nm_utils_ssid_to_utf8 (d, len) : NULL;
}

static gchar *
ap_ssid (NMAccessPoint *ap)
{
  return bytes_ssid (nm_access_point_get_ssid (ap));
}

static gchar *
conn_ssid (NMConnection *c)
{
  NMSettingWireless *s = nm_connection_get_setting_wireless (c);
  return s ? bytes_ssid (nm_setting_wireless_get_ssid (s)) : NULL;
}

static const char *
signal_icon (gint s)
{
  if (s >= 80) return "network-wireless-signal-excellent-symbolic";
  if (s >= 55) return "network-wireless-signal-good-symbolic";
  if (s >= 30) return "network-wireless-signal-ok-symbolic";
  if (s >= 5)  return "network-wireless-signal-weak-symbolic";
  return "network-wireless-signal-none-symbolic";
}

/* how many of the three arcs light up */
static gint
wifi_bars (gint s)
{
  if (s >= 70) return 3;
  if (s >= 40) return 2;
  if (s >= 10) return 1;
  return 0;
}

static void
ap_security (NMAccessPoint *ap, WRow *r)
{
  NM80211ApFlags         f   = nm_access_point_get_flags (ap);
  NM80211ApSecurityFlags rsn = nm_access_point_get_rsn_flags (ap);
  NM80211ApSecurityFlags all = nm_access_point_get_wpa_flags (ap) | rsn;

  r->enterprise = (all & NM_802_11_AP_SEC_KEY_MGMT_802_1X) != 0;
  r->sae = (rsn & NM_802_11_AP_SEC_KEY_MGMT_SAE) && !(all & NM_802_11_AP_SEC_KEY_MGMT_PSK);
  r->owe = (rsn & (NM_802_11_AP_SEC_KEY_MGMT_OWE | NM_802_11_AP_SEC_KEY_MGMT_OWE_TM))
           && !(all & (NM_802_11_AP_SEC_KEY_MGMT_PSK | NM_802_11_AP_SEC_KEY_MGMT_SAE
                       | NM_802_11_AP_SEC_KEY_MGMT_802_1X));
  r->wep = (f & NM_802_11_AP_FLAGS_PRIVACY) && all == 0;
  r->secure = !r->owe && ((f & NM_802_11_AP_FLAGS_PRIVACY) || all != 0);
}

static const char *
security_label (NMAccessPoint *ap, WRow *r)
{
  NM80211ApSecurityFlags rsn = nm_access_point_get_rsn_flags (ap);
  if (r->enterprise) return "Enterprise (802.1X)";
  if (r->owe)        return "Enhanced Open";
  if (r->wep)        return "WEP";
  if (!r->secure)    return "Open";
  if (r->sae)        return "WPA3";
  if (rsn & NM_802_11_AP_SEC_KEY_MGMT_SAE) return "WPA2/WPA3";
  if (rsn)           return "WPA2";
  return "WPA";
}

static gboolean
needs_password (WRow *r)
{
  return r->secure && !r->enterprise && !r->wep && !r->saved;
}

static gboolean
password_ok (WRow *r)
{
  const char *t = gtk_entry_get_text (GTK_ENTRY (r->pw_entry));
  gsize n = strlen (t);
  if (r->sae)
    return n >= 1;
  if (n == 64)
    {
      for (gsize i = 0; i < n; i++)
        if (!g_ascii_isxdigit (t[i]))
          return FALSE;
      return TRUE;
    }
  return n >= 8 && n <= 63;
}

static void
set_failure (RiftWifi *w, const char *ssid, const char *msg)
{
  g_free (w->fail_ssid);
  g_free (w->fail_msg);
  w->fail_ssid   = g_strdup (ssid);
  w->fail_msg    = g_strdup (msg);
  w->fail_reveal = TRUE;
}

static void
clear_failure (RiftWifi *w)
{
  g_clear_pointer (&w->fail_ssid, g_free);
  g_clear_pointer (&w->fail_msg,  g_free);
  w->fail_reveal = FALSE;
}

static gboolean
is_cancelled (GError *e)
{
  return g_error_matches (e, G_IO_ERROR, G_IO_ERROR_CANCELLED);
}

/* saved conns for one adapter, caller frees (may be NULL) */
static GPtrArray *
device_connections (RiftWifi *w, NMDeviceWifi *dev)
{
  if (!w->client || !dev)
    return NULL;
  return nm_device_filter_connections (NM_DEVICE (dev), nm_client_get_connections (w->client));
}

static NMConnection *
find_saved (RiftWifi *w, NMDeviceWifi *dev, NMAccessPoint *ap)
{
  NMConnection *res = NULL;
  GPtrArray *dc = device_connections (w, dev);
  if (!dc)
    return NULL;
  GPtrArray *ac = nm_access_point_filter_connections (ap, dc);
  if (ac && ac->len)
    res = g_object_ref (g_ptr_array_index (ac, 0));
  if (ac)
    g_ptr_array_unref (ac);
  g_ptr_array_unref (dc);
  return res;
}

/* forget a network everywhere, on every adapter */
static void
forget_ssid (RiftWifi *w, const char *ssid)
{
  const GPtrArray *all = w->client ? nm_client_get_connections (w->client) : NULL;
  for (guint i = 0; all && i < all->len; i++)
    {
      NMConnection *c = g_ptr_array_index (all, i);
      gchar *s = conn_ssid (c);
      if (g_strcmp0 (s, ssid) == 0 && NM_IS_REMOTE_CONNECTION (c))
        nm_remote_connection_delete_async (NM_REMOTE_CONNECTION (c), NULL, NULL, NULL);
      g_free (s);
    }
}

/* panel icon */

static void
track_active_ap (RiftWifi *w, NMAccessPoint *ap)
{
  if (ap == w->active_ap)
    return;
  if (w->active_ap)
    {
      g_signal_handlers_disconnect_by_data (w->active_ap, w);
      g_object_unref (w->active_ap);
    }
  w->active_ap = ap ? g_object_ref (ap) : NULL;
  if (ap)
    g_signal_connect_swapped (ap, "notify::strength", G_CALLBACK (schedule_refresh), w);
}

/* phone-style wifi glyph: a dot and three arcs, lit ones full, the rest faded */
static void
draw_wifi_glyph (RiftPlugin *rp, gint lit, gboolean connected)
{
  gint px = MAX (16, xfce_panel_plugin_get_icon_size (rp->plugin));
  GdkRGBA fg;
  gtk_style_context_get_color (gtk_widget_get_style_context (rp->wifi_icon),
                               GTK_STATE_FLAG_NORMAL, &fg);

  cairo_surface_t *surf = cairo_image_surface_create (CAIRO_FORMAT_ARGB32, px, px);
  cairo_t *cr = cairo_create (surf);
  gdouble ox = px / 2.0, oy = px * 0.80;

  cairo_set_line_cap (cr, CAIRO_LINE_CAP_ROUND);
  cairo_set_line_width (cr, px * 0.10);
  for (gint i = 0; i < 3; i++)
    {
      gdouble r = px * (0.30 + 0.21 * i);
      fg.alpha = (connected && i < lit) ? 1.0 : 0.28;
      gdk_cairo_set_source_rgba (cr, &fg);
      cairo_new_path (cr);
      cairo_arc (cr, ox, oy, r, -125 * G_PI / 180, -55 * G_PI / 180);
      cairo_stroke (cr);
    }

  fg.alpha = connected ? 1.0 : 0.28;
  gdk_cairo_set_source_rgba (cr, &fg);
  cairo_arc (cr, ox, oy, px * 0.085, 0, 2 * G_PI);
  cairo_fill (cr);

  cairo_destroy (cr);
  gtk_image_set_from_surface (GTK_IMAGE (rp->wifi_icon), surf);
  cairo_surface_destroy (surf);
}

static gboolean
panel_anim_cb (gpointer data)
{
  RiftWifi *w = data;
  w->anim_frame = (w->anim_frame + 1) % 4;
  draw_wifi_glyph (w->rp, w->anim_frame, TRUE);
  return G_SOURCE_CONTINUE;
}

static void
panel_anim (RiftWifi *w, gboolean on)
{
  if (on && !w->anim_id)
    w->anim_id = g_timeout_add (300, panel_anim_cb, w);
  else if (!on && w->anim_id)
    {
      g_source_remove (w->anim_id);
      w->anim_id = 0;
    }
}

/* the panel shows whatever the default route goes through */
static void
update_panel_icon (RiftWifi *w)
{
  RiftPlugin *rp = w->rp;
  const char *icon = "network-wireless-offline-symbolic";
  const char *kind = NULL;
  gboolean glyph = FALSE;
  gint lit = 0;
  gchar *tip = NULL, *ssid = NULL;
  NMAccessPoint *ap = NULL;
  NMActiveConnection *base = NULL;
  gboolean vpn = FALSE, connecting = FALSE, wifi_off = FALSE;

  if (!w->client || !nm_client_get_nm_running (w->client))
    {
      tip = g_strdup ("NetworkManager is not running");
      goto out;
    }

  wifi_off = !nm_client_wireless_get_enabled (w->client);

  const GPtrArray *acts = nm_client_get_active_connections (w->client);
  for (guint i = 0; acts && i < acts->len; i++)
    {
      NMActiveConnection *ac = g_ptr_array_index (acts, i);
      NMActiveConnectionState st = nm_active_connection_get_state (ac);
      if (NM_IS_VPN_CONNECTION (ac))
        {
          if (st == NM_ACTIVE_CONNECTION_STATE_ACTIVATED)
            vpn = TRUE;
        }
      else if (st == NM_ACTIVE_CONNECTION_STATE_ACTIVATING)
        connecting = TRUE;
      else if (st == NM_ACTIVE_CONNECTION_STATE_ACTIVATED && !base)
        base = ac;
    }

  /* default route wins over whatever else is up */
  NMActiveConnection *pri = nm_client_get_primary_connection (w->client);
  if (pri && !NM_IS_VPN_CONNECTION (pri) && nm_active_connection_get_state (pri) == NM_ACTIVE_CONNECTION_STATE_ACTIVATED)
    base = pri;

  if (base)
    {
      const char *type = nm_active_connection_get_connection_type (base);
      if (g_strcmp0 (type, NM_SETTING_WIRELESS_SETTING_NAME) == 0)
        {
          const GPtrArray *devs = nm_active_connection_get_devices (base);
          for (guint i = 0; devs && i < devs->len; i++)
            if (NM_IS_DEVICE_WIFI (g_ptr_array_index (devs, i)))
              {
                ap = nm_device_wifi_get_active_access_point (g_ptr_array_index (devs, i));
                break;
              }
          if (ap)
            {
              glyph = TRUE;
              lit = wifi_bars (nm_access_point_get_strength (ap));
              ssid = ap_ssid (ap);
              kind = "Wi-Fi";
            }
          else
            glyph = TRUE;
        }
      else if (g_strcmp0 (type, NM_SETTING_WIRED_SETTING_NAME) == 0)
        {
          /* usb tethering shows up as ethernet too */
          icon = "network-wired-symbolic";
          kind = "Wired";
        }
      else if (g_strcmp0 (type, NM_SETTING_GSM_SETTING_NAME) == 0 ||
               g_strcmp0 (type, NM_SETTING_CDMA_SETTING_NAME) == 0)
        {
          icon = "network-cellular-symbolic";
          kind = "Cellular";
        }
      else if (g_strcmp0 (type, NM_SETTING_BLUETOOTH_SETTING_NAME) == 0)
        {
          icon = "bluetooth-symbolic";
          kind = "Bluetooth network";
        }
      else
        {
          icon = "network-wired-symbolic";
          kind = type;
        }
    }
  else if (connecting)
    glyph = TRUE;
  else if (wifi_off)
    icon = "network-wireless-disabled-symbolic";
  else
    glyph = TRUE;

  if (ap)
    tip = ssid ? g_strdup_printf ("%s: %s (%d%%)", kind, ssid, nm_access_point_get_strength (ap))
               : g_strdup_printf ("%s (%d%%)", kind, nm_access_point_get_strength (ap));
  else if (kind)
    tip = g_strdup (kind);
  else if (connecting)
    tip = g_strdup ("connecting...");
  else if (wifi_off)
    tip = g_strdup ("Wi-Fi is off");
  else
    tip = g_strdup ("not connected");
  if (vpn)
    {
      gchar *t = g_strdup_printf ("%s, VPN on", tip);
      g_free (tip);
      tip = t;
    }

out:
  track_active_ap (w, ap);
  panel_anim (w, connecting && !base);
  if (vpn || (!glyph && !w->anim_id))
    gtk_image_set_from_icon_name (GTK_IMAGE (rp->wifi_icon), vpn ? "network-vpn-symbolic" : icon,
                                  GTK_ICON_SIZE_BUTTON);
  else if (!w->anim_id)
    draw_wifi_glyph (rp, lit, ap != NULL);
  gtk_widget_set_tooltip_text (rp->wifi_icon, tip);

  gtk_widget_set_visible (rp->pct_label, ap != NULL && rp->cfg.show_pct);
  if (ap)
    {
      gchar *pct = g_strdup_printf ("%d%%", nm_access_point_get_strength (ap));
      gtk_label_set_text (GTK_LABEL (rp->pct_label), pct);
      g_free (pct);
    }

  g_free (ssid);
  g_free (tip);
}

/* actions */

static void
clear_attempt (RiftWifi *w)
{
  g_clear_pointer (&w->attempt_ssid, g_free);
  g_clear_pointer (&w->attempt_uuid, g_free);
  g_clear_pointer (&w->attempt_iface, g_free);
}

/* delete one profile by uuid, never by ssid */
static void
delete_uuid (RiftWifi *w, const char *uuid)
{
  NMRemoteConnection *c = (w->client && uuid) ? nm_client_get_connection_by_uuid (w->client, uuid) : NULL;
  if (c)
    nm_remote_connection_delete_async (c, NULL, NULL, NULL);
}

static void
activate_done (GObject *src, GAsyncResult *res, gpointer data)
{
  GError *e = NULL;
  NMActiveConnection *ac = nm_client_activate_connection_finish (NM_CLIENT (src), res, &e);
  if (is_cancelled (e))
    {
      g_error_free (e);
      return;
    }
  RiftWifi *w = data;
  if (!ac && w->attempt_ssid)
    {
      set_failure (w, w->attempt_ssid, "Connection failed");
      clear_attempt (w);
    }
  g_clear_object (&ac);
  g_clear_error (&e);
  schedule_refresh (w);
}

static void
add_activate_done (GObject *src, GAsyncResult *res, gpointer data)
{
  GError *e = NULL;
  NMActiveConnection *ac = nm_client_add_and_activate_connection_finish (NM_CLIENT (src), res, &e);
  if (is_cancelled (e))
    {
      g_error_free (e);
      return;
    }
  RiftWifi *w = data;
  if (!ac && w->attempt_ssid)
    {
      set_failure (w, w->attempt_ssid, "Connection failed");
      clear_attempt (w);
    }
  g_clear_object (&ac);
  g_clear_error (&e);
  schedule_refresh (w);
}

/* the adapter a row belongs to, NULL if it has gone away */
static NMDeviceWifi *
row_dev (WRow *r)
{
  NMDevice *d = r->w->client ? nm_client_get_device_by_iface (r->w->client, r->iface) : NULL;
  return NM_IS_DEVICE_WIFI (d) ? NM_DEVICE_WIFI (d) : NULL;
}

static void
do_connect (WRow *r)
{
  RiftWifi *w = r->w;
  NMDeviceWifi *dev = row_dev (r);
  if (!w->client || !dev || !r->ap)
    return;

  clear_failure (w);
  clear_attempt (w);
  w->attempt_ssid  = g_strdup (r->ssid);
  w->attempt_iface = g_strdup (r->iface);

  const char *ap_path = nm_object_get_path (NM_OBJECT (r->ap));
  NMConnection *saved = find_saved (w, dev, r->ap);

  if (saved)
    {
      w->attempt_new = FALSE;
      nm_client_activate_connection_async (w->client, saved, NM_DEVICE (dev), ap_path,
                                           w->cancel, activate_done, w);
      g_object_unref (saved);
    }
  else
    {
      NMConnection *partial = nm_simple_connection_new ();
      w->attempt_uuid = nm_utils_uuid_generate ();
      NMSetting *con = nm_setting_connection_new ();
      g_object_set (con, NM_SETTING_CONNECTION_ID, r->ssid,
                    NM_SETTING_CONNECTION_UUID, w->attempt_uuid,
                    NM_SETTING_CONNECTION_TYPE, NM_SETTING_WIRELESS_SETTING_NAME, NULL);
      nm_connection_add_setting (partial, con);
      g_object_unref (con);
      if (r->secure || r->owe)
        {
          NMSetting *sec = nm_setting_wireless_security_new ();
          if (r->owe)
            g_object_set (sec, NM_SETTING_WIRELESS_SECURITY_KEY_MGMT, "owe", NULL);
          else
            g_object_set (sec,
                          NM_SETTING_WIRELESS_SECURITY_KEY_MGMT, r->sae ? "sae" : "wpa-psk",
                          NM_SETTING_WIRELESS_SECURITY_PSK, gtk_entry_get_text (GTK_ENTRY (r->pw_entry)),
                          NULL);
          nm_connection_add_setting (partial, sec);
        }
      w->attempt_new = TRUE;
      nm_client_add_and_activate_connection_async (w->client, partial, NM_DEVICE (dev), ap_path,
                                                   w->cancel, add_activate_done, w);
      g_clear_object (&partial);
    }

  gtk_entry_set_text (GTK_ENTRY (r->pw_entry), "");
  gtk_revealer_set_reveal_child (GTK_REVEALER (r->revealer), FALSE);
  schedule_refresh (w);
}

static void
do_disconnect (WRow *r)
{
  NMDeviceWifi *dev = row_dev (r);
  NMActiveConnection *ac = dev ? nm_device_get_active_connection (NM_DEVICE (dev)) : NULL;
  if (ac)
    nm_client_deactivate_connection_async (r->w->client, ac, NULL, NULL, NULL);
  clear_attempt (r->w);
}

static void
open_connection_editor (RiftWifi *w)
{
  gchar *path = g_find_program_in_path ("nm-connection-editor");
  if (path)
    {
      g_spawn_command_line_async ("nm-connection-editor --create --type=802-11-wireless", NULL);
      rift_popup_hide (w->rp);
    }
  g_free (path);
}

/* rows */

static void
row_set_expanded (WRow *r, gboolean on)
{
  gtk_revealer_set_reveal_child (GTK_REVEALER (r->revealer), on);
  gtk_button_set_image (GTK_BUTTON (r->chev),
                        gtk_image_new_from_icon_name (on ? "pan-up-symbolic" : "pan-down-symbolic",
                                                      GTK_ICON_SIZE_BUTTON));
  if (on && needs_password (r))
    gtk_widget_grab_focus (r->pw_entry);
}

static void
row_sync_button (WRow *r)
{
  const char *label = "Connect";
  gboolean sensitive = TRUE;

  if (r->active)
    label = "Disconnect";
  else if ((r->enterprise || r->wep) && !r->saved)
    label = "Set up…";
  else if (needs_password (r) && gtk_revealer_get_reveal_child (GTK_REVEALER (r->revealer)))
    sensitive = password_ok (r);

  gtk_button_set_label (GTK_BUTTON (r->btn), label);
  gtk_widget_set_sensitive (r->btn, sensitive);
}

static void
on_row_button (GtkButton *b, WRow *r)
{
  if (r->active)
    {
      do_disconnect (r);
      return;
    }
  if ((r->enterprise || r->wep) && !r->saved)
    {
      open_connection_editor (r->w);
      return;
    }
  if (needs_password (r))
    {
      if (!gtk_revealer_get_reveal_child (GTK_REVEALER (r->revealer)))
        {
          row_set_expanded (r, TRUE);
          row_sync_button (r);
          return;
        }
      if (!password_ok (r))
        return;
    }
  do_connect (r);
}

static void
on_chev (GtkButton *b, WRow *r)
{
  row_set_expanded (r, !gtk_revealer_get_reveal_child (GTK_REVEALER (r->revealer)));
  row_sync_button (r);
}

static void
on_pw_changed (GtkEditable *e, WRow *r)
{
  row_sync_button (r);
}

static void
on_pw_activate (GtkEntry *e, WRow *r)
{
  if (password_ok (r))
    do_connect (r);
}

static void
on_pw_icon (GtkEntry *e, GtkEntryIconPosition pos, GdkEvent *ev, WRow *r)
{
  gboolean vis = !gtk_entry_get_visibility (e);
  gtk_entry_set_visibility (e, vis);
  gtk_entry_set_icon_from_icon_name (e, GTK_ENTRY_ICON_SECONDARY,
                                     vis ? "view-conceal-symbolic" : "view-reveal-symbolic");
}

static void
on_forget (GtkButton *b, WRow *r)
{
  RiftWifi *w = r->w;
  if (r->active)
    do_disconnect (r);
  forget_ssid (w, r->ssid);
  clear_failure (w);
  row_set_expanded (r, FALSE);
}

static void
row_free (gpointer data)
{
  WRow *r = data;
  g_free (r->key);
  g_free (r->iface);
  g_free (r->ssid);
  g_clear_object (&r->ap);
  g_free (r);
}

static gboolean
reveal_idle (gpointer data)
{
  GtkRevealer *rv = data;
  gtk_revealer_set_reveal_child (rv, TRUE);
  g_object_unref (rv);
  return G_SOURCE_REMOVE;
}

static GtkWidget *
small_label (gboolean dim)
{
  GtkWidget *l = gtk_label_new (NULL);
  gtk_label_set_xalign (GTK_LABEL (l), 0);
  gtk_label_set_ellipsize (GTK_LABEL (l), PANGO_ELLIPSIZE_END);
  gtk_style_context_add_class (gtk_widget_get_style_context (l), "rift-sub");
  if (dim)
    gtk_style_context_add_class (gtk_widget_get_style_context (l), "dim-label");
  return l;
}

static WRow *
row_new (RiftWifi *w, const char *key, const char *ssid, const char *iface)
{
  WRow *r = g_new0 (WRow, 1);
  r->w     = w;
  r->key   = g_strdup (key);
  r->ssid  = g_strdup (ssid);
  r->iface = g_strdup (iface);

  r->row   = gtk_list_box_row_new ();
  r->slide = gtk_revealer_new ();
  gtk_revealer_set_transition_type (GTK_REVEALER (r->slide), GTK_REVEALER_TRANSITION_TYPE_SLIDE_DOWN);
  gtk_revealer_set_transition_duration (GTK_REVEALER (r->slide), 180);

  GtkWidget *v = gtk_box_new (GTK_ORIENTATION_VERTICAL, 0);
  gtk_widget_set_margin_start (v, 6);
  gtk_widget_set_margin_end (v, 6);
  gtk_widget_set_margin_top (v, 4);
  gtk_widget_set_margin_bottom (v, 4);

  /* main line */
  GtkWidget *h = gtk_box_new (GTK_ORIENTATION_HORIZONTAL, 8);
  r->icon = gtk_image_new ();
  gtk_image_set_pixel_size (GTK_IMAGE (r->icon), 22);

  GtkWidget *texts = gtk_box_new (GTK_ORIENTATION_VERTICAL, 0);
  gtk_widget_set_valign (texts, GTK_ALIGN_CENTER);
  gchar *title = g_strdup_printf ("%s  (%s)", ssid, iface);
  r->name = gtk_label_new (title);
  g_free (title);
  gtk_label_set_xalign (GTK_LABEL (r->name), 0);
  gtk_label_set_ellipsize (GTK_LABEL (r->name), PANGO_ELLIPSIZE_END);
  r->status = small_label (TRUE);
  gtk_box_pack_start (GTK_BOX (texts), r->name,   FALSE, FALSE, 0);
  gtk_box_pack_start (GTK_BOX (texts), r->status, FALSE, FALSE, 0);

  r->lock = gtk_image_new_from_icon_name ("network-wireless-encrypted-symbolic", GTK_ICON_SIZE_MENU);
  gtk_widget_set_opacity (r->lock, 0.6);
  gtk_widget_set_no_show_all (r->lock, TRUE);

  r->spinner = gtk_spinner_new ();
  gtk_widget_set_no_show_all (r->spinner, TRUE);

  r->btn = gtk_button_new_with_label ("Connect");
  gtk_widget_set_valign (r->btn, GTK_ALIGN_CENTER);

  r->chev = gtk_button_new_from_icon_name ("pan-down-symbolic", GTK_ICON_SIZE_BUTTON);
  gtk_button_set_relief (GTK_BUTTON (r->chev), GTK_RELIEF_NONE);
  gtk_widget_set_valign (r->chev, GTK_ALIGN_CENTER);
  gtk_style_context_add_class (gtk_widget_get_style_context (r->chev), "rift-chev");

  gtk_box_pack_start (GTK_BOX (h), r->icon,    FALSE, FALSE, 0);
  gtk_box_pack_start (GTK_BOX (h), texts,      TRUE,  TRUE,  0);
  gtk_box_pack_start (GTK_BOX (h), r->lock,    FALSE, FALSE, 0);
  gtk_box_pack_start (GTK_BOX (h), r->spinner, FALSE, FALSE, 0);
  gtk_box_pack_start (GTK_BOX (h), r->btn,     FALSE, FALSE, 0);
  gtk_box_pack_start (GTK_BOX (h), r->chev,    FALSE, FALSE, 0);

  /* expanded area */
  r->revealer = gtk_revealer_new ();
  gtk_revealer_set_transition_type (GTK_REVEALER (r->revealer), GTK_REVEALER_TRANSITION_TYPE_SLIDE_DOWN);
  gtk_revealer_set_transition_duration (GTK_REVEALER (r->revealer), 160);

  GtkWidget *ex = gtk_box_new (GTK_ORIENTATION_VERTICAL, 6);
  gtk_widget_set_margin_start (ex, 30);
  gtk_widget_set_margin_top (ex, 6);
  gtk_widget_set_margin_bottom (ex, 4);

  r->pw_box   = gtk_box_new (GTK_ORIENTATION_HORIZONTAL, 6);
  r->pw_entry = gtk_entry_new ();
  gtk_entry_set_visibility (GTK_ENTRY (r->pw_entry), FALSE);
  gtk_entry_set_input_purpose (GTK_ENTRY (r->pw_entry), GTK_INPUT_PURPOSE_PASSWORD);
  gtk_entry_set_placeholder_text (GTK_ENTRY (r->pw_entry), "Password");
  gtk_entry_set_icon_from_icon_name (GTK_ENTRY (r->pw_entry), GTK_ENTRY_ICON_SECONDARY,
                                     "view-reveal-symbolic");
  gtk_entry_set_icon_tooltip_text (GTK_ENTRY (r->pw_entry), GTK_ENTRY_ICON_SECONDARY, "Show password");
  gtk_box_pack_start (GTK_BOX (r->pw_box), r->pw_entry, TRUE, TRUE, 0);
  gtk_widget_set_no_show_all (r->pw_box, TRUE);
  gtk_widget_show (r->pw_entry);

  r->details = small_label (TRUE);
  gtk_label_set_ellipsize (GTK_LABEL (r->details), PANGO_ELLIPSIZE_NONE);
  gtk_label_set_line_wrap (GTK_LABEL (r->details), TRUE);
  gtk_label_set_selectable (GTK_LABEL (r->details), TRUE);

  r->forget = gtk_button_new_with_label ("Forget");
  gtk_widget_set_halign (r->forget, GTK_ALIGN_START);
  gtk_widget_set_no_show_all (r->forget, TRUE);

  gtk_box_pack_start (GTK_BOX (ex), r->pw_box,  FALSE, FALSE, 0);
  gtk_box_pack_start (GTK_BOX (ex), r->details, FALSE, FALSE, 0);
  gtk_box_pack_start (GTK_BOX (ex), r->forget,  FALSE, FALSE, 0);
  gtk_container_add (GTK_CONTAINER (r->revealer), ex);

  gtk_box_pack_start (GTK_BOX (v), h,           FALSE, FALSE, 0);
  gtk_box_pack_start (GTK_BOX (v), r->revealer, FALSE, FALSE, 0);
  gtk_container_add (GTK_CONTAINER (r->slide), v);
  gtk_container_add (GTK_CONTAINER (r->row), r->slide);

  g_object_set_data_full (G_OBJECT (r->row), "wrow", r, row_free);

  g_signal_connect (r->btn,      "clicked",   G_CALLBACK (on_row_button),  r);
  g_signal_connect (r->chev,     "clicked",   G_CALLBACK (on_chev),        r);
  g_signal_connect (r->pw_entry, "changed",   G_CALLBACK (on_pw_changed),  r);
  g_signal_connect (r->pw_entry, "activate",  G_CALLBACK (on_pw_activate), r);
  g_signal_connect (r->pw_entry, "icon-press",G_CALLBACK (on_pw_icon),     r);
  g_signal_connect (r->forget,   "clicked",   G_CALLBACK (on_forget),      r);

  gtk_widget_show_all (r->row);
  gtk_container_add (GTK_CONTAINER (w->list), r->row);
  g_idle_add (reveal_idle, g_object_ref (r->slide));   /* slide in */
  return r;
}

static void
row_update (WRow *r, NMAccessPoint *ap, gboolean active, NMDeviceState st, gboolean saved)
{
  RiftWifi *w = r->w;

  g_set_object (&r->ap, ap);
  r->strength = nm_access_point_get_strength (ap);
  r->saved    = saved;
  r->active   = active && st >= NM_DEVICE_STATE_PREPARE && st <= NM_DEVICE_STATE_ACTIVATED;
  r->busy     = r->active && st < NM_DEVICE_STATE_ACTIVATED;
  ap_security (ap, r);

  gtk_image_set_from_icon_name (GTK_IMAGE (r->icon), signal_icon (r->strength), GTK_ICON_SIZE_BUTTON);
  gtk_widget_set_visible (r->lock, r->secure);

  /* status line */
  GtkStyleContext *sc = gtk_widget_get_style_context (r->status);
  gboolean failed = !r->active && g_strcmp0 (w->fail_ssid, r->ssid) == 0;
  const char *status;
  if (r->active && !r->busy)
    status = "Connected";
  else if (r->busy)
    status = st == NM_DEVICE_STATE_NEED_AUTH ? "Waiting for password…" : "Connecting…";
  else if (failed)
    status = w->fail_msg;
  else if (saved)
    status = "Saved";
  else
    status = security_label (ap, r);
  gtk_label_set_text (GTK_LABEL (r->status), status);
  if (failed)
    gtk_style_context_add_class (sc, "rift-error");
  else
    gtk_style_context_remove_class (sc, "rift-error");
  if (r->active && !r->busy)
    gtk_style_context_add_class (sc, "rift-connected");
  else
    gtk_style_context_remove_class (sc, "rift-connected");

  gtk_widget_set_visible (r->spinner, r->busy);
  if (r->busy)
    gtk_spinner_start (GTK_SPINNER (r->spinner));
  else
    gtk_spinner_stop (GTK_SPINNER (r->spinner));

  /* expanded area */
  guint32 freq = nm_access_point_get_frequency (ap);
  const char *band = freq > 5925 ? "6 GHz" : freq > 4900 ? "5 GHz" : "2.4 GHz";
  gchar *det = g_strdup_printf ("%s · Signal %d%%\nChannel %u (%s) · %s",
                                security_label (ap, r), r->strength,
                                nm_utils_wifi_freq_to_channel (freq), band,
                                nm_access_point_get_bssid (ap) ? nm_access_point_get_bssid (ap) : "");
  gtk_label_set_text (GTK_LABEL (r->details), det);
  g_free (det);

  gtk_widget_set_visible (r->pw_box, needs_password (r));
  gtk_widget_set_visible (r->forget, saved);

  if (failed && w->fail_reveal)
    {
      w->fail_reveal = FALSE;
      row_set_expanded (r, TRUE);
    }
  row_sync_button (r);
}

static void
on_row_activated (GtkListBox *list, GtkListBoxRow *row, RiftWifi *w)
{
  WRow *r = g_object_get_data (G_OBJECT (row), "wrow");
  if (r)
    on_chev (NULL, r);
}

static gint
sort_rows (GtkListBoxRow *a, GtkListBoxRow *b, gpointer data)
{
  WRow *x = g_object_get_data (G_OBJECT (a), "wrow");
  WRow *y = g_object_get_data (G_OBJECT (b), "wrow");
  gint rx = x->active ? 0 : x->saved ? 1 : 2;
  gint ry = y->active ? 0 : y->saved ? 1 : 2;
  if (rx != ry)
    return rx - ry;
  if (x->strength != y->strength)
    return y->strength - x->strength;
  return g_utf8_collate (x->ssid, y->ssid);
}

static gboolean
filter_rows (GtkListBoxRow *row, gpointer data)
{
  RiftWifi *w = data;
  const char *q = gtk_entry_get_text (GTK_ENTRY (w->search));
  if (!*q)
    return TRUE;
  WRow *r = g_object_get_data (G_OBJECT (row), "wrow");
  gchar *a = g_utf8_casefold (r->ssid, -1);
  gchar *b = g_utf8_casefold (q, -1);
  gboolean hit = strstr (a, b) != NULL;
  g_free (a);
  g_free (b);
  return hit;
}

static void
clear_rows (RiftWifi *w)
{
  GHashTableIter it;
  gpointer k, v;
  if (!w->rows)
    return;
  g_hash_table_iter_init (&it, w->rows);
  while (g_hash_table_iter_next (&it, &k, &v))
    {
      g_hash_table_iter_remove (&it);
      gtk_widget_destroy (((WRow *) v)->row);
    }
}

/* devices */

static void
spin_stop (RiftWifi *w)
{
  if (w->spin_timeout)
    {
      g_source_remove (w->spin_timeout);
      w->spin_timeout = 0;
    }
  if (w->spinner)
    gtk_spinner_stop (GTK_SPINNER (w->spinner));
}

static gboolean
spin_timeout_cb (gpointer data)
{
  RiftWifi *w = data;
  w->spin_timeout = 0;
  spin_stop (w);
  return G_SOURCE_REMOVE;
}

static void
on_state_changed (NMDevice *dev, guint new_st, guint old_st, guint reason, RiftWifi *w)
{
  /* only the adapter that started the attempt may end it */
  if (w->attempt_ssid && g_strcmp0 (nm_device_get_iface (dev), w->attempt_iface) == 0)
    {
      if (new_st == NM_DEVICE_STATE_ACTIVATED)
        {
          clear_attempt (w);
          clear_failure (w);
        }
      else if (new_st == NM_DEVICE_STATE_FAILED)
        {
          gboolean auth = reason == NM_DEVICE_STATE_REASON_NO_SECRETS
                       || reason == NM_DEVICE_STATE_REASON_SUPPLICANT_DISCONNECT
                       || reason == NM_DEVICE_STATE_REASON_SUPPLICANT_TIMEOUT
                       || reason == NM_DEVICE_STATE_REASON_SUPPLICANT_CONFIG_FAILED;
          set_failure (w, w->attempt_ssid, auth ? "Wrong password?" : "Connection failed");
          /* drop only the profile this attempt made, and only for a bad password */
          if (w->attempt_new && auth)
            delete_uuid (w, w->attempt_uuid);
          clear_attempt (w);
        }
    }
  schedule_refresh (w);
}

static void
on_last_scan (GObject *o, GParamSpec *p, RiftWifi *w)
{
  spin_stop (w);
  schedule_refresh (w);
}

/* hook a wifi adapter's signals once, so any adapter refreshes the list */
static void
watch_device (RiftWifi *w, NMDeviceWifi *dev)
{
  if (g_object_get_data (G_OBJECT (dev), "rift-watched"))
    return;
  g_object_set_data (G_OBJECT (dev), "rift-watched", GINT_TO_POINTER (1));
  g_signal_connect_swapped (dev, "access-point-added",          G_CALLBACK (schedule_refresh), w);
  g_signal_connect_swapped (dev, "access-point-removed",        G_CALLBACK (schedule_refresh), w);
  g_signal_connect_swapped (dev, "notify::active-access-point", G_CALLBACK (schedule_refresh), w);
  g_signal_connect (dev, "state-changed",     G_CALLBACK (on_state_changed), w);
  g_signal_connect (dev, "notify::last-scan", G_CALLBACK (on_last_scan),     w);
}

static void
request_scan (RiftWifi *w)
{
  if (!w->client || !nm_client_wireless_get_enabled (w->client))
    return;
  const GPtrArray *devs = nm_client_get_devices (w->client);
  gboolean any = FALSE;
  for (guint i = 0; devs && i < devs->len; i++)
    {
      NMDevice *d = g_ptr_array_index (devs, i);
      if (NM_IS_DEVICE_WIFI (d))
        {
          nm_device_wifi_request_scan_async (NM_DEVICE_WIFI (d), NULL, NULL, NULL);
          any = TRUE;
        }
    }
  if (!any)
    return;
  if (w->spinner)
    gtk_spinner_start (GTK_SPINNER (w->spinner));
  if (w->spin_timeout)
    g_source_remove (w->spin_timeout);
  w->spin_timeout = g_timeout_add_seconds (8, spin_timeout_cb, w);
}

static gboolean
scan_timer_cb (gpointer data)
{
  request_scan (data);
  return G_SOURCE_CONTINUE;
}

static gboolean
tick_timer_cb (gpointer data)
{
  schedule_refresh (data);   /* keeps signal bars live while open */
  return G_SOURCE_CONTINUE;
}

/* refresh */

/* one row's worth of data, collected on each refresh */
typedef struct {
  NMAccessPoint *ap;
  gchar         *ssid, *iface;
  gboolean       active, saved;
  NMDeviceState  st;
} Cand;

static void
cand_free (gpointer p)
{
  Cand *c = p;
  g_free (c->ssid);
  g_free (c->iface);
  g_free (c);
}

static gboolean
do_refresh (gpointer data)
{
  RiftWifi *w = data;
  w->refresh_id = 0;

  update_panel_icon (w);
  if (!w->page)
    return G_SOURCE_REMOVE;

  gboolean running = w->client && nm_client_get_nm_running (w->client);
  gboolean hw      = running && nm_client_wireless_hardware_get_enabled (w->client);
  gboolean on      = running && nm_client_wireless_get_enabled (w->client);

  w->syncing = TRUE;
  gtk_widget_set_sensitive (w->power, hw);
  gtk_switch_set_active (GTK_SWITCH (w->power), on);
  w->syncing = FALSE;

  const GPtrArray *devs = running ? nm_client_get_devices (w->client) : NULL;
  gboolean any_dev = FALSE;
  for (guint i = 0; devs && i < devs->len; i++)
    {
      NMDevice *d = g_ptr_array_index (devs, i);
      if (NM_IS_DEVICE_WIFI (d))
        {
          watch_device (w, NM_DEVICE_WIFI (d));
          any_dev = TRUE;
        }
    }

  const char *ph = NULL;
  if (!running)      ph = "NetworkManager is not running.";
  else if (!hw)      ph = "Wi-Fi is disabled by a hardware switch.";
  else if (!on)      ph = "Wi-Fi is off.";
  else if (!any_dev) ph = "No Wi-Fi adapter found.";
  if (ph)
    {
      clear_rows (w);
      gtk_label_set_text (GTK_LABEL (w->placeholder), ph);
      return G_SOURCE_REMOVE;
    }
  gtk_label_set_text (GTK_LABEL (w->placeholder), "Searching for networks…");

  /* one entry per network per adapter, so the same network can show twice */
  GHashTable *cands = g_hash_table_new_full (g_str_hash, g_str_equal, g_free, cand_free);
  for (guint i = 0; devs && i < devs->len; i++)
    {
      NMDevice *d = g_ptr_array_index (devs, i);
      if (!NM_IS_DEVICE_WIFI (d))
        continue;
      NMDeviceWifi *dev = NM_DEVICE_WIFI (d);
      const char *iface = nm_device_get_iface (d);

      /* strongest AP per SSID on this adapter */
      GHashTable *best = g_hash_table_new_full (g_str_hash, g_str_equal, g_free, NULL);
      const GPtrArray *aps = nm_device_wifi_get_access_points (dev);
      for (guint j = 0; aps && j < aps->len; j++)
        {
          NMAccessPoint *ap = g_ptr_array_index (aps, j);
          gchar *ssid = ap_ssid (ap);
          if (!ssid)
            continue;                                   /* hidden networks */
          NMAccessPoint *cur = g_hash_table_lookup (best, ssid);
          if (!cur || nm_access_point_get_strength (ap) > nm_access_point_get_strength (cur))
            g_hash_table_insert (best, ssid, ap);
          else
            g_free (ssid);
        }

      /* saved SSIDs for this adapter */
      GHashTable *saved = g_hash_table_new_full (g_str_hash, g_str_equal, g_free, NULL);
      GPtrArray *dc = device_connections (w, dev);
      for (guint j = 0; dc && j < dc->len; j++)
        {
          gchar *s = conn_ssid (g_ptr_array_index (dc, j));
          if (s)
            g_hash_table_add (saved, s);
        }
      if (dc)
        g_ptr_array_unref (dc);

      /* SSID of this adapter's active / activating connection */
      gchar *active_ssid = NULL;
      NMActiveConnection *ac = nm_device_get_active_connection (d);
      if (ac && nm_active_connection_get_connection (ac))
        active_ssid = conn_ssid (NM_CONNECTION (nm_active_connection_get_connection (ac)));
      NMDeviceState st = nm_device_get_state (d);

      GHashTableIter it;
      gpointer k, v;
      g_hash_table_iter_init (&it, best);
      while (g_hash_table_iter_next (&it, &k, &v))
        {
          Cand *c = g_new0 (Cand, 1);
          c->ap     = v;
          c->ssid   = g_strdup (k);
          c->iface  = g_strdup (iface);
          c->active = g_strcmp0 (k, active_ssid) == 0;
          c->saved  = g_hash_table_contains (saved, k);
          c->st     = st;
          g_hash_table_insert (cands, g_strdup_printf ("%s\t%s", (const gchar *) k, iface), c);
        }

      g_free (active_ssid);
      g_hash_table_unref (saved);
      g_hash_table_unref (best);
    }

  /* drop vanished rows */
  GHashTableIter it;
  gpointer k, v;
  g_hash_table_iter_init (&it, w->rows);
  while (g_hash_table_iter_next (&it, &k, &v))
    if (!g_hash_table_contains (cands, k))
      {
        g_hash_table_iter_remove (&it);
        gtk_widget_destroy (((WRow *) v)->row);
      }

  /* update in place so expanded rows and typed passwords survive */
  g_hash_table_iter_init (&it, cands);
  while (g_hash_table_iter_next (&it, &k, &v))
    {
      Cand *c = v;
      WRow *r = g_hash_table_lookup (w->rows, k);
      if (!r)
        {
          r = row_new (w, k, c->ssid, c->iface);
          g_hash_table_insert (w->rows, r->key, r);
        }
      row_update (r, c->ap, c->active, c->st, c->saved);
    }

  gtk_list_box_invalidate_sort (GTK_LIST_BOX (w->list));
  g_hash_table_unref (cands);
  return G_SOURCE_REMOVE;
}

static void
schedule_refresh (RiftWifi *w)
{
  if (!w->refresh_id)
    w->refresh_id = g_timeout_add (120, do_refresh, w);
}

/* page binding */

static void
stop_timers (RiftWifi *w)
{
  if (w->scan_timer) { g_source_remove (w->scan_timer); w->scan_timer = 0; }
  if (w->tick_timer) { g_source_remove (w->tick_timer); w->tick_timer = 0; }
  spin_stop (w);
}

static void
on_page_map (GtkWidget *page, RiftWifi *w)
{
  request_scan (w);
  schedule_refresh (w);
  if (!w->scan_timer)
    w->scan_timer = g_timeout_add_seconds (15, scan_timer_cb, w);
  if (!w->tick_timer)
    w->tick_timer = g_timeout_add_seconds (3, tick_timer_cb, w);
}

static void
on_page_unmap (GtkWidget *page, RiftWifi *w)
{
  stop_timers (w);
}

static void
detach (RiftWifi *w)
{
  if (!w->page)
    return;
  stop_timers (w);
  clear_failure (w);                                /* closing the popup = back to normal */
  clear_rows (w);                                   /* rows free themselves via their widgets */
  g_clear_pointer (&w->rows, g_hash_table_unref);
  g_signal_handlers_disconnect_by_data (w->page,    w);
  g_signal_handlers_disconnect_by_data (w->list,    w);
  g_signal_handlers_disconnect_by_data (w->power,   w);
  g_signal_handlers_disconnect_by_data (w->adapter, w);
  g_signal_handlers_disconnect_by_data (w->search,  w->list);
  w->page = w->power = w->adapter = w->spinner = w->search = w->list = w->placeholder = NULL;
}

static void
on_page_destroy (GtkWidget *page, RiftWifi *w)
{
  detach (w);
}

static void
on_power (GObject *sw, GParamSpec *p, RiftWifi *w)
{
  if (w->syncing || !w->client)
    return;
  nm_client_dbus_set_property (w->client, NM_DBUS_PATH, NM_DBUS_INTERFACE, "WirelessEnabled",
                               g_variant_new_boolean (gtk_switch_get_active (GTK_SWITCH (sw))),
                               -1, NULL, NULL, NULL);
}

void
rift_wifi_attach (RiftWifi *w, GtkWidget *page)
{
  detach (w);

  w->page        = page;
  w->power       = g_object_get_data (G_OBJECT (page), "power");
  w->adapter     = g_object_get_data (G_OBJECT (page), "adapter");
  w->spinner     = g_object_get_data (G_OBJECT (page), "spinner");
  w->search      = g_object_get_data (G_OBJECT (page), "search");
  w->list        = g_object_get_data (G_OBJECT (page), "list");
  w->placeholder = g_object_get_data (G_OBJECT (page), "placeholder");
  w->rows        = g_hash_table_new (g_str_hash, g_str_equal);

  gtk_list_box_set_sort_func (GTK_LIST_BOX (w->list), sort_rows, NULL, NULL);
  gtk_list_box_set_filter_func (GTK_LIST_BOX (w->list), filter_rows, w, NULL);

  g_signal_connect (w->list,    "row-activated",  G_CALLBACK (on_row_activated), w);
  g_signal_connect (w->power,   "notify::active", G_CALLBACK (on_power),         w);
  g_signal_connect_swapped (w->search, "search-changed",
                            G_CALLBACK (gtk_list_box_invalidate_filter), w->list);
  g_signal_connect (page, "map",     G_CALLBACK (on_page_map),     w);
  g_signal_connect (page, "unmap",   G_CALLBACK (on_page_unmap),   w);
  g_signal_connect (page, "destroy", G_CALLBACK (on_page_destroy), w);

  schedule_refresh (w);
}

/* lifecycle */

void
rift_panel_refresh (RiftPlugin *rp)
{
  if (rp->wifi)
    schedule_refresh (rp->wifi);
}

static void
on_devices_changed (NMClient *c, NMDevice *d, RiftWifi *w)
{
  schedule_refresh (w);
}

static void
client_ready (GObject *src, GAsyncResult *res, gpointer data)
{
  GError *e = NULL;
  NMClient *c = nm_client_new_finish (res, &e);
  if (is_cancelled (e))
    {
      g_error_free (e);
      return;
    }
  RiftWifi *w = data;
  if (!c)
    {
      g_warning ("riftnetwork: %s", e->message);
      g_error_free (e);
      schedule_refresh (w);
      return;
    }
  w->client = c;

  g_signal_connect_swapped (c, "notify::nm-running",                G_CALLBACK (schedule_refresh), w);
  g_signal_connect_swapped (c, "notify::wireless-enabled",          G_CALLBACK (schedule_refresh), w);
  g_signal_connect_swapped (c, "notify::wireless-hardware-enabled", G_CALLBACK (schedule_refresh), w);
  g_signal_connect_swapped (c, "notify::active-connections",        G_CALLBACK (schedule_refresh), w);
  g_signal_connect_swapped (c, "notify::primary-connection",        G_CALLBACK (schedule_refresh), w);
  g_signal_connect_swapped (c, "connection-added",                  G_CALLBACK (schedule_refresh), w);
  g_signal_connect_swapped (c, "connection-removed",                G_CALLBACK (schedule_refresh), w);
  g_signal_connect (c, "device-added",   G_CALLBACK (on_devices_changed), w);
  g_signal_connect (c, "device-removed", G_CALLBACK (on_devices_changed), w);

  schedule_refresh (w);
}

RiftWifi *
rift_wifi_new (RiftPlugin *rp)
{
  RiftWifi *w = g_new0 (RiftWifi, 1);
  w->rp     = rp;
  w->cancel = g_cancellable_new ();
  nm_client_new_async (w->cancel, client_ready, w);
  return w;
}

void
rift_wifi_free (RiftWifi *w)
{
  detach (w);
  g_cancellable_cancel (w->cancel);
  g_clear_object (&w->cancel);
  if (w->refresh_id)
    g_source_remove (w->refresh_id);
  if (w->anim_id)
    g_source_remove (w->anim_id);
  track_active_ap (w, NULL);
  if (w->client)
    {
      const GPtrArray *devs = nm_client_get_devices (w->client);
      for (guint i = 0; devs && i < devs->len; i++)
        g_signal_handlers_disconnect_by_data (g_ptr_array_index (devs, i), w);
    }
  if (w->client)
    {
      g_signal_handlers_disconnect_by_data (w->client, w);
      g_clear_object (&w->client);
    }
  g_free (w->attempt_ssid);
  g_free (w->attempt_uuid);
  g_free (w->attempt_iface);
  clear_failure (w);
  g_free (w);
}
