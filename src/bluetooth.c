#include "rift.h"
#include <fcntl.h>
#include <string.h>
#include <unistd.h>
#include <linux/rfkill.h>

#define BLUEZ        "org.bluez"
#define IF_ADAPTER   "org.bluez.Adapter1"
#define IF_DEVICE    "org.bluez.Device1"
#define IF_BATTERY   "org.bluez.Battery1"
#define IF_AGENTMGR  "org.bluez.AgentManager1"
#define IF_PROPS     "org.freedesktop.DBus.Properties"

/* types */

typedef struct {
  RiftBt   *b;
  gchar    *path;
  gchar    *alias;
  gboolean  paired, trusted, connected;
  gint      rssi;          /* G_MININT when unknown */
  gint      battery;       /* -1 when unknown */

  GtkWidget *row, *slide, *icon, *name, *status, *spinner, *btn, *chev;
  GtkWidget *revealer, *details, *trust, *forget;
  gboolean   syncing;
} BRow;

struct _RiftBt {
  RiftPlugin         *rp;
  GCancellable       *cancel;
  GDBusObjectManager *mgr;
  GDBusConnection    *conn;
  gchar              *adapter_path;    /* selected adapter */
  gchar              *adapter_pref;    /* user's choice */
  gchar              *discovering_on;  /* adapter we started discovery on */
  gboolean            want_power;
  guint               power_retry_id;
  gboolean            power_pending;   /* rfkill unblocked, waiting for the adapter to appear */
  guint               power_pending_id;

  /* pairing agent */
  gchar                 *agent_path;
  guint                  agent_reg_id;
  gboolean               agent_registered;
  GDBusMethodInvocation *pending;
  gchar                 *pending_method;
  gchar                 *prompt_text;    /* survives popup rebuilds */
  gboolean               prompt_entry_on, prompt_confirm_on;

  /* bound page */
  GtkWidget  *page, *power, *adapter, *spinner, *search, *list, *placeholder;
  GtkWidget  *prompt_rev, *prompt_label, *prompt_entry, *prompt_ok, *prompt_no;
  GHashTable *rows;      /* path -> BRow (owned by row widget) */
  gchar      *adapters_sig;
  gboolean    syncing;

  GHashTable *busy;      /* path -> method name */
  GHashTable *errors;    /* path -> message */
  guint       refresh_id;
};

static void schedule_refresh (RiftBt *b);
static void prompt_sync      (RiftBt *b);

/* D-Bus helpers */

static GDBusProxy *
iface_proxy (RiftBt *b, const char *path, const char *iface)
{
  if (!b->mgr || !path)
    return NULL;
  return (GDBusProxy *) g_dbus_object_manager_get_interface (b->mgr, path, iface);
}

static gboolean
prop_bool (GDBusProxy *p, const char *name)
{
  GVariant *v = p ? g_dbus_proxy_get_cached_property (p, name) : NULL;
  gboolean r = v && g_variant_is_of_type (v, G_VARIANT_TYPE_BOOLEAN) && g_variant_get_boolean (v);
  if (v)
    g_variant_unref (v);
  return r;
}

static gchar *
prop_str (GDBusProxy *p, const char *name)
{
  GVariant *v = p ? g_dbus_proxy_get_cached_property (p, name) : NULL;
  gchar *r = NULL;
  if (v && (g_variant_is_of_type (v, G_VARIANT_TYPE_STRING)
            || g_variant_is_of_type (v, G_VARIANT_TYPE_OBJECT_PATH)))
    r = g_variant_dup_string (v, NULL);
  if (v)
    g_variant_unref (v);
  return r;
}

static gboolean
prop_has (GDBusProxy *p, const char *name)
{
  GVariant *v = p ? g_dbus_proxy_get_cached_property (p, name) : NULL;
  if (v)
    g_variant_unref (v);
  return v != NULL;
}

static gboolean
bluez_running (RiftBt *b)
{
  if (!b->mgr)
    return FALSE;
  gchar *owner = g_dbus_object_manager_client_get_name_owner (G_DBUS_OBJECT_MANAGER_CLIENT (b->mgr));
  gboolean r = owner != NULL;
  g_free (owner);
  return r;
}

static gchar *
device_alias (RiftBt *b, const char *path)
{
  GDBusProxy *d = iface_proxy (b, path, IF_DEVICE);
  gchar *a = prop_str (d, "Alias");
  g_clear_object (&d);
  return a ? a : g_strdup ("Unknown device");
}

static gboolean
is_cancelled (GError *e)
{
  return g_error_matches (e, G_IO_ERROR, G_IO_ERROR_CANCELLED);
}

static void
set_prop (RiftBt *b, const char *path, const char *iface, const char *prop, GVariant *val,
          GAsyncReadyCallback cb, gpointer data)
{
  g_dbus_connection_call (b->conn, BLUEZ, path, IF_PROPS, "Set",
                          g_variant_new ("(ssv)", iface, prop, val), NULL,
                          G_DBUS_CALL_FLAGS_NONE, 5000, b->cancel, cb, data);
}

/* adapters & power */

static GList *
adapter_paths (RiftBt *b)   /* transfer full: list of gchar* */
{
  GList *out = NULL;
  if (!b->mgr)
    return NULL;
  GList *objs = g_dbus_object_manager_get_objects (b->mgr);
  for (GList *l = objs; l; l = l->next)
    {
      GDBusInterface *i = g_dbus_object_get_interface (l->data, IF_ADAPTER);
      if (i)
        {
          out = g_list_prepend (out, g_strdup (g_dbus_object_get_object_path (l->data)));
          g_object_unref (i);
        }
    }
  g_list_free_full (objs, g_object_unref);
  return g_list_sort (out, (GCompareFunc) g_strcmp0);
}

static void stop_discovery (RiftBt *b);

static void
pick_adapter (RiftBt *b)
{
  GList *paths = adapter_paths (b);
  const char *pick = NULL;
  for (GList *l = paths; l; l = l->next)
    if (b->adapter_pref && g_strcmp0 (l->data, b->adapter_pref) == 0)
      pick = l->data;
  if (!pick)
    for (GList *l = paths; l; l = l->next)
      {
        GDBusProxy *a = iface_proxy (b, l->data, IF_ADAPTER);
        gboolean on = prop_bool (a, "Powered");
        g_clear_object (&a);
        if (on) { pick = l->data; break; }
      }
  if (!pick && paths)
    pick = paths->data;

  if (g_strcmp0 (pick, b->adapter_path) != 0)
    {
      stop_discovery (b);
      g_free (b->adapter_path);
      b->adapter_path = g_strdup (pick);
    }
  g_list_free_full (paths, g_free);
}

static gboolean
adapter_powered (RiftBt *b)
{
  GDBusProxy *a = iface_proxy (b, b->adapter_path, IF_ADAPTER);
  gboolean r = prop_bool (a, "Powered");
  g_clear_object (&a);
  return r;
}

static gboolean
rfkill_unblock_bt (void)
{
  int fd = open ("/dev/rfkill", O_WRONLY | O_CLOEXEC);
  if (fd < 0)
    return FALSE;
  struct rfkill_event ev;
  memset (&ev, 0, sizeof ev);
  ev.type = RFKILL_TYPE_BLUETOOTH;
  ev.op   = RFKILL_OP_CHANGE_ALL;
  ev.soft = 0;
  ssize_t n = write (fd, &ev, sizeof ev);
  close (fd);
  return n > 0;
}

/* some laptops (ThinkPad) remove the adapter while Bluetooth is rfkill-blocked,
 * so the block has to be read from sysfs, not from BlueZ */
static gboolean
rfkill_flag (const char *dev, const char *file)
{
  gchar *path = g_build_filename ("/sys/class/rfkill", dev, file, NULL);
  gchar *text = NULL;
  gboolean on = g_file_get_contents (path, &text, NULL, NULL) && text[0] == '1';
  g_free (text);
  g_free (path);
  return on;
}

static void
rfkill_bt_state (gboolean *soft, gboolean *hard)
{
  *soft = *hard = FALSE;
  GDir *dir = g_dir_open ("/sys/class/rfkill", 0, NULL);
  if (!dir)
    return;
  const char *dev;
  while ((dev = g_dir_read_name (dir)))
    {
      gchar *path = g_build_filename ("/sys/class/rfkill", dev, "type", NULL);
      gchar *type = NULL;
      if (g_file_get_contents (path, &type, NULL, NULL) && g_str_equal (g_strstrip (type), "bluetooth"))
        {
          *soft |= rfkill_flag (dev, "soft");
          *hard |= rfkill_flag (dev, "hard");
        }
      g_free (type);
      g_free (path);
    }
  g_dir_close (dir);
}

static gboolean
power_pending_expired (gpointer data)
{
  RiftBt *b = data;
  b->power_pending_id = 0;
  b->power_pending    = FALSE;   /* no adapter appeared, let the switch show the real state */
  schedule_refresh (b);
  return G_SOURCE_REMOVE;
}

static void power_done (GObject *src, GAsyncResult *res, gpointer data);

static gboolean
power_retry (gpointer data)
{
  RiftBt *b = data;
  b->power_retry_id = 0;
  if (b->adapter_path)
    set_prop (b, b->adapter_path, IF_ADAPTER, "Powered", g_variant_new_boolean (TRUE), power_done, NULL);
  return G_SOURCE_REMOVE;
}

/* retry after rfkill */
static void
power_done (GObject *src, GAsyncResult *res, gpointer data)
{
  GError *e = NULL;
  GVariant *r = g_dbus_connection_call_finish (G_DBUS_CONNECTION (src), res, &e);
  if (r)
    g_variant_unref (r);
  if (!e)
    return;
  if (!is_cancelled (e) && data)
    {
      RiftBt *b = data;
      if (b->want_power && rfkill_unblock_bt ())
        b->power_retry_id = g_timeout_add (400, power_retry, b);  /* bluetoothd needs a moment */
      else
        schedule_refresh (b);                                       /* snap switch back */
    }
  g_error_free (e);
}

static void
on_power (GObject *sw, GParamSpec *p, RiftBt *b)
{
  if (b->syncing)
    return;
  b->want_power = gtk_switch_get_active (GTK_SWITCH (sw));
  if (!b->adapter_path)
    {
      /* no adapter: it may only be hidden by an rfkill block */
      b->power_pending = b->want_power && rfkill_unblock_bt ();
      if (b->power_pending_id)
        g_source_remove (b->power_pending_id);
      b->power_pending_id = b->power_pending
                          ? g_timeout_add_seconds (10, power_pending_expired, b) : 0;
      schedule_refresh (b);
      return;
    }
  /* turning off: cancel pending connects first, or bluez keeps the switch waiting */
  if (!b->want_power && b->conn)
    {
      GHashTableIter it;
      gpointer k, v;
      g_hash_table_iter_init (&it, b->busy);
      while (g_hash_table_iter_next (&it, &k, &v))
        if (g_str_equal (v, "Connect"))
          g_dbus_connection_call (b->conn, BLUEZ, k, IF_DEVICE, "Disconnect", NULL, NULL,
                                  G_DBUS_CALL_FLAGS_NONE, -1, NULL, NULL, NULL);
    }
  set_prop (b, b->adapter_path, IF_ADAPTER, "Powered", g_variant_new_boolean (b->want_power),
            power_done, b);
}

/* discovery */

static void
start_discovery (RiftBt *b)
{
  if (!b->conn || !b->adapter_path || b->discovering_on || !adapter_powered (b))
    return;
  b->discovering_on = g_strdup (b->adapter_path);
  g_dbus_connection_call (b->conn, BLUEZ, b->adapter_path, IF_ADAPTER, "StartDiscovery",
                          NULL, NULL, G_DBUS_CALL_FLAGS_NONE, -1, NULL, NULL, NULL);
}

static void
stop_discovery (RiftBt *b)
{
  if (!b->discovering_on)
    return;
  if (b->conn)
    g_dbus_connection_call (b->conn, BLUEZ, b->discovering_on, IF_ADAPTER, "StopDiscovery",
                            NULL, NULL, G_DBUS_CALL_FLAGS_NONE, -1, NULL, NULL, NULL);
  g_clear_pointer (&b->discovering_on, g_free);
}

/* device actions */

typedef struct {
  RiftBt *b;
  gchar  *path;
  gchar  *method;
} CallCtx;

static void device_call (RiftBt *b, const char *path, const char *method);

static void
call_done (GObject *src, GAsyncResult *res, gpointer data)
{
  CallCtx *c = data;
  GError *e = NULL;
  GVariant *r = g_dbus_connection_call_finish (G_DBUS_CONNECTION (src), res, &e);
  if (r)
    g_variant_unref (r);

  if (!is_cancelled (e))
    {
      RiftBt *b = c->b;
      g_hash_table_remove (b->busy, c->path);
      if (e)
        {
          g_dbus_error_strip_remote_error (e);
          const char *what = g_str_equal (c->method, "Pair")       ? "Pairing failed"
                           : g_str_equal (c->method, "Connect")    ? "Couldn’t connect"
                           : g_str_equal (c->method, "Disconnect") ? "Couldn’t disconnect"
                           :                                         "Failed";
          gboolean user_cancel = strstr (e->message, "Canceled") || strstr (e->message, "Rejected");
          if (!user_cancel)
            g_hash_table_replace (b->errors, g_strdup (c->path), g_strdup (what));
        }
      else
        {
          g_hash_table_remove (b->errors, c->path);
          if (g_str_equal (c->method, "Pair"))
            {
              /* kde does this too: new pairs get trusted + connected */
              set_prop (b, c->path, IF_DEVICE, "Trusted", g_variant_new_boolean (TRUE), NULL, NULL);
              device_call (b, c->path, "Connect");
            }
        }
      if (!b->pending && !b->prompt_confirm_on && !b->prompt_entry_on)
        g_clear_pointer (&b->prompt_text, g_free);      /* drop display-only prompts */
      prompt_sync (b);
      schedule_refresh (b);
    }

  g_clear_error (&e);
  g_free (c->path);
  g_free (c->method);
  g_free (c);
}

static void
device_call (RiftBt *b, const char *path, const char *method)
{
  if (!b->conn)
    return;
  /* a few at once is enough: piling up connects is what froze the tab */
  if (!g_str_equal (method, "Disconnect") && g_hash_table_size (b->busy) >= 2)
    {
      g_hash_table_replace (b->errors, g_strdup (path), g_strdup ("Wait for the other device first"));
      schedule_refresh (b);
      return;
    }
  CallCtx *c = g_new0 (CallCtx, 1);
  c->b      = b;
  c->path   = g_strdup (path);
  c->method = g_strdup (method);
  g_hash_table_replace (b->busy, g_strdup (path), g_strdup (method));
  g_hash_table_remove (b->errors, path);
  gint timeout = g_str_equal (method, "Pair") ? 90000 : 30000;
  g_dbus_connection_call (b->conn, BLUEZ, path, IF_DEVICE, method, NULL, NULL,
                          G_DBUS_CALL_FLAGS_NONE, timeout, b->cancel, call_done, c);
  schedule_refresh (b);
}

static void
forget_device (RiftBt *b, const char *path)
{
  GDBusProxy *d = iface_proxy (b, path, IF_DEVICE);
  gchar *adapter = prop_str (d, "Adapter");
  if (adapter)
    g_dbus_connection_call (b->conn, BLUEZ, adapter, IF_ADAPTER, "RemoveDevice",
                            g_variant_new ("(o)", path), NULL, G_DBUS_CALL_FLAGS_NONE,
                            -1, NULL, NULL, NULL);
  g_free (adapter);
  g_clear_object (&d);
}

/* pairing agent (org.bluez.Agent1) */

static const char agent_xml[] =
  "<node><interface name='org.bluez.Agent1'>"
  " <method name='Release'/>"
  " <method name='RequestPinCode'><arg type='o' direction='in'/><arg type='s' direction='out'/></method>"
  " <method name='DisplayPinCode'><arg type='o' direction='in'/><arg type='s' direction='in'/></method>"
  " <method name='RequestPasskey'><arg type='o' direction='in'/><arg type='u' direction='out'/></method>"
  " <method name='DisplayPasskey'><arg type='o' direction='in'/><arg type='u' direction='in'/><arg type='q' direction='in'/></method>"
  " <method name='RequestConfirmation'><arg type='o' direction='in'/><arg type='u' direction='in'/></method>"
  " <method name='RequestAuthorization'><arg type='o' direction='in'/></method>"
  " <method name='AuthorizeService'><arg type='o' direction='in'/><arg type='s' direction='in'/></method>"
  " <method name='Cancel'/>"
  "</interface></node>";

static void
pending_reject (RiftBt *b, const char *err)
{
  if (b->pending)
    g_dbus_method_invocation_return_dbus_error (b->pending, err, "Rejected by user");
  b->pending = NULL;
  g_clear_pointer (&b->pending_method, g_free);
}

static void
prompt_clear (RiftBt *b)
{
  g_clear_pointer (&b->prompt_text, g_free);
  b->prompt_entry_on = b->prompt_confirm_on = FALSE;
  prompt_sync (b);
}

/* popup has to be open first (rift_popup_show_page) */
static void
prompt_open (RiftBt *b, gchar *text, gboolean entry, gboolean confirm)   /* takes text */
{
  g_free (b->prompt_text);
  b->prompt_text       = text;
  b->prompt_entry_on   = entry;
  b->prompt_confirm_on = confirm;
  if (b->prompt_entry)
    gtk_entry_set_text (GTK_ENTRY (b->prompt_entry), "");
  prompt_sync (b);
  if (entry && b->prompt_entry)
    gtk_widget_grab_focus (b->prompt_entry);
}

static void
agent_method (GDBusConnection *conn, const char *sender, const char *path, const char *iface,
              const char *method, GVariant *params, GDBusMethodInvocation *inv, gpointer data)
{
  RiftBt *b = data;

  if (g_str_equal (method, "Release") || g_str_equal (method, "Cancel"))
    {
      pending_reject (b, "org.bluez.Error.Canceled");
      prompt_clear (b);
      g_dbus_method_invocation_return_value (inv, NULL);
      return;
    }

  const char *dev = NULL;
  g_variant_get_child (params, 0, "&o", &dev);
  gchar *raw  = device_alias (b, dev);
  gchar *name = g_markup_escape_text (raw, -1);
  g_free (raw);

  if (g_str_equal (method, "DisplayPinCode"))
    {
      const char *pin = NULL;
      g_variant_get_child (params, 1, "&s", &pin);
      rift_popup_show_page (b->rp, "bt");
      prompt_open (b, g_strdup_printf ("Type PIN <b>%s</b> on %s", pin, name), FALSE, FALSE);
      g_dbus_method_invocation_return_value (inv, NULL);
    }
  else if (g_str_equal (method, "DisplayPasskey"))
    {
      guint32 key = 0;
      g_variant_get_child (params, 1, "u", &key);
      rift_popup_show_page (b->rp, "bt");
      prompt_open (b, g_strdup_printf ("Type <b>%06u</b> on %s, then press Enter", key, name), FALSE, FALSE);
      g_dbus_method_invocation_return_value (inv, NULL);
    }
  else
    {
      GDBusProxy *d = iface_proxy (b, dev, IF_DEVICE);
      gboolean trusted = prop_bool (d, "Trusted");
      g_clear_object (&d);

      if (g_str_equal (method, "AuthorizeService") && trusted)
        {
          g_dbus_method_invocation_return_value (inv, NULL);
          g_free (name);
          return;
        }

      /* open the popup first, a rebuild would kill the pending request */
      rift_popup_show_page (b->rp, "bt");
      pending_reject (b, "org.bluez.Error.Canceled");    /* only one prompt at a time */
      b->pending        = inv;
      b->pending_method = g_strdup (method);

      const char *esc = name;
      gchar *txt;
      gboolean entry = FALSE;
      if (g_str_equal (method, "RequestPinCode"))
        txt = g_strdup_printf ("Enter the PIN for <b>%s</b>", esc), entry = TRUE;
      else if (g_str_equal (method, "RequestPasskey"))
        txt = g_strdup_printf ("Enter the passkey for <b>%s</b>", esc), entry = TRUE;
      else if (g_str_equal (method, "RequestConfirmation"))
        {
          guint32 key = 0;
          g_variant_get_child (params, 1, "u", &key);
          txt = g_strdup_printf ("Does <b>%s</b> show <b>%06u</b>?", esc, key);
        }
      else if (g_str_equal (method, "RequestAuthorization"))
        txt = g_strdup_printf ("Allow <b>%s</b> to pair?", esc);
      else
        txt = g_strdup_printf ("Allow <b>%s</b> to connect?", esc);
      prompt_open (b, txt, entry, TRUE);
    }
  g_free (name);
}

static void
on_prompt_ok (GtkWidget *w, RiftBt *b)
{
  if (b->pending)
    {
      const char *m = b->pending_method;
      const char *t = b->prompt_entry ? gtk_entry_get_text (GTK_ENTRY (b->prompt_entry)) : "";
      if (g_str_equal (m, "RequestPinCode"))
        g_dbus_method_invocation_return_value (b->pending, g_variant_new ("(s)", t));
      else if (g_str_equal (m, "RequestPasskey"))
        g_dbus_method_invocation_return_value (b->pending,
                                               g_variant_new ("(u)", (guint32) g_ascii_strtoull (t, NULL, 10)));
      else
        g_dbus_method_invocation_return_value (b->pending, NULL);
      b->pending = NULL;
      g_clear_pointer (&b->pending_method, g_free);
    }
  prompt_clear (b);
}

static void
on_prompt_no (GtkWidget *w, RiftBt *b)
{
  pending_reject (b, "org.bluez.Error.Rejected");
  prompt_clear (b);
}

static void
register_agent (RiftBt *b)
{
  if (!b->conn || b->agent_registered || !bluez_running (b))
    return;

  if (!b->agent_reg_id)
    {
      static GDBusNodeInfo *info = NULL;
      static const GDBusInterfaceVTable vtable = { agent_method, NULL, NULL };
      if (!info)
        info = g_dbus_node_info_new_for_xml (agent_xml, NULL);
      b->agent_reg_id = g_dbus_connection_register_object (b->conn, b->agent_path, info->interfaces[0],
                                                           &vtable, b, NULL, NULL);
      if (!b->agent_reg_id)
        return;
    }

  g_dbus_connection_call (b->conn, BLUEZ, "/org/bluez", IF_AGENTMGR, "RegisterAgent",
                          g_variant_new ("(os)", b->agent_path, "KeyboardDisplay"),
                          NULL, G_DBUS_CALL_FLAGS_NONE, -1, NULL, NULL, NULL);
  g_dbus_connection_call (b->conn, BLUEZ, "/org/bluez", IF_AGENTMGR, "RequestDefaultAgent",
                          g_variant_new ("(o)", b->agent_path),
                          NULL, G_DBUS_CALL_FLAGS_NONE, -1, NULL, NULL, NULL);
  b->agent_registered = TRUE;
}

/* panel icon */

static void
update_panel_icon (RiftBt *b)
{
  const char *icon = "bluetooth-disabled-symbolic";
  gdouble alpha = 1.0;
  gchar *tip;

  gboolean soft, hard;
  rfkill_bt_state (&soft, &hard);

  if (!bluez_running (b))
    tip = g_strdup ("Bluetooth: service not running");
  else if (!b->adapter_path)
    tip = g_strdup (soft || hard ? "Bluetooth is off" : "Bluetooth: no adapter");
  else if (!adapter_powered (b))
    tip = g_strdup ("Bluetooth is off");
  else
    {
      GString *names = g_string_new (NULL);
      GList *objs = g_dbus_object_manager_get_objects (b->mgr);
      for (GList *l = objs; l; l = l->next)
        {
          const char *p = g_dbus_object_get_object_path (l->data);
          GDBusProxy *d = iface_proxy (b, p, IF_DEVICE);
          if (d && prop_bool (d, "Connected"))
            {
              gchar *a = prop_str (d, "Alias");
              GDBusProxy *bat = iface_proxy (b, p, IF_BATTERY);
              GVariant *pct = bat ? g_dbus_proxy_get_cached_property (bat, "Percentage") : NULL;
              g_string_append_printf (names, "%s%s", names->len ? ", " : "", a ? a : "device");
              if (pct)
                {
                  g_string_append_printf (names, " (%u%%)", g_variant_get_byte (pct));
                  g_variant_unref (pct);
                }
              g_clear_object (&bat);
              g_free (a);
            }
          g_clear_object (&d);
        }
      g_list_free_full (objs, g_object_unref);

      icon = "bluetooth-active-symbolic";
      if (names->len)
        tip = g_strdup_printf ("Bluetooth: %s", names->str);
      else
        {
          tip = g_strdup ("Bluetooth: on, nothing connected");
          alpha = 0.55;                                 /* on but idle: dimmed */
        }
      g_string_free (names, TRUE);
    }

  gtk_image_set_from_icon_name (GTK_IMAGE (b->rp->bt_icon), icon, GTK_ICON_SIZE_BUTTON);
  gtk_widget_set_opacity (b->rp->bt_icon, alpha);
  gtk_widget_set_tooltip_text (b->rp->bt_icon, tip);
  g_free (tip);
}

/* rows */

static const char *
device_icon (const char *bluez_icon)
{
  static gchar buf[96];
  if (bluez_icon)
    {
      g_snprintf (buf, sizeof buf, "%s-symbolic", bluez_icon);
      if (gtk_icon_theme_has_icon (gtk_icon_theme_get_default (), buf))
        return buf;
    }
  return "bluetooth-active-symbolic";
}

static void
row_set_expanded (BRow *r, gboolean on)
{
  gtk_revealer_set_reveal_child (GTK_REVEALER (r->revealer), on);
  gtk_button_set_image (GTK_BUTTON (r->chev),
                        gtk_image_new_from_icon_name (on ? "pan-up-symbolic" : "pan-down-symbolic",
                                                      GTK_ICON_SIZE_BUTTON));
}

static void
on_row_button (GtkButton *btn, BRow *r)
{
  RiftBt *b = r->b;
  const char *busy = g_hash_table_lookup (b->busy, r->path);
  if (busy && g_str_equal (busy, "Pair"))
    g_dbus_connection_call (b->conn, BLUEZ, r->path, IF_DEVICE, "CancelPairing",
                            NULL, NULL, G_DBUS_CALL_FLAGS_NONE, -1, NULL, NULL, NULL);
  else if (busy)
    return;
  else if (r->connected)
    device_call (b, r->path, "Disconnect");
  else if (r->paired)
    device_call (b, r->path, "Connect");
  else
    device_call (b, r->path, "Pair");
}

static void
on_chev (GtkButton *btn, BRow *r)
{
  row_set_expanded (r, !gtk_revealer_get_reveal_child (GTK_REVEALER (r->revealer)));
}

static void
on_trust (GtkToggleButton *t, BRow *r)
{
  if (r->syncing)
    return;
  set_prop (r->b, r->path, IF_DEVICE, "Trusted",
            g_variant_new_boolean (gtk_toggle_button_get_active (t)), NULL, NULL);
}

static void
on_forget (GtkButton *btn, BRow *r)
{
  row_set_expanded (r, FALSE);
  forget_device (r->b, r->path);
}

static void
row_free (gpointer data)
{
  BRow *r = data;
  g_free (r->path);
  g_free (r->alias);
  g_free (r);
}

static BRow *
row_new (RiftBt *b, const char *path)
{
  BRow *r = g_new0 (BRow, 1);
  r->b    = b;
  r->path = g_strdup (path);

  r->row   = gtk_list_box_row_new ();
  r->slide = gtk_revealer_new ();
  gtk_revealer_set_transition_type (GTK_REVEALER (r->slide), GTK_REVEALER_TRANSITION_TYPE_SLIDE_DOWN);
  gtk_revealer_set_transition_duration (GTK_REVEALER (r->slide), 180);

  GtkWidget *v = gtk_box_new (GTK_ORIENTATION_VERTICAL, 0);
  gtk_widget_set_margin_start (v, 6);
  gtk_widget_set_margin_end (v, 6);
  gtk_widget_set_margin_top (v, 4);
  gtk_widget_set_margin_bottom (v, 4);

  GtkWidget *h = gtk_box_new (GTK_ORIENTATION_HORIZONTAL, 8);
  r->icon = gtk_image_new ();
  gtk_image_set_pixel_size (GTK_IMAGE (r->icon), 22);

  GtkWidget *texts = gtk_box_new (GTK_ORIENTATION_VERTICAL, 0);
  gtk_widget_set_valign (texts, GTK_ALIGN_CENTER);
  r->name = gtk_label_new (NULL);
  gtk_label_set_xalign (GTK_LABEL (r->name), 0);
  gtk_label_set_ellipsize (GTK_LABEL (r->name), PANGO_ELLIPSIZE_END);
  r->status = rift_small_label (TRUE);
  gtk_box_pack_start (GTK_BOX (texts), r->name,   FALSE, FALSE, 0);
  gtk_box_pack_start (GTK_BOX (texts), r->status, FALSE, FALSE, 0);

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
  gtk_box_pack_start (GTK_BOX (h), r->spinner, FALSE, FALSE, 0);
  gtk_box_pack_start (GTK_BOX (h), r->btn,     FALSE, FALSE, 0);
  gtk_box_pack_start (GTK_BOX (h), r->chev,    FALSE, FALSE, 0);

  r->revealer = gtk_revealer_new ();
  gtk_revealer_set_transition_type (GTK_REVEALER (r->revealer), GTK_REVEALER_TRANSITION_TYPE_SLIDE_DOWN);
  gtk_revealer_set_transition_duration (GTK_REVEALER (r->revealer), 160);

  GtkWidget *ex = gtk_box_new (GTK_ORIENTATION_VERTICAL, 6);
  gtk_widget_set_margin_start (ex, 30);
  gtk_widget_set_margin_top (ex, 6);
  gtk_widget_set_margin_bottom (ex, 4);

  r->details = rift_small_label (TRUE);
  gtk_label_set_ellipsize (GTK_LABEL (r->details), PANGO_ELLIPSIZE_NONE);
  gtk_label_set_line_wrap (GTK_LABEL (r->details), TRUE);
  gtk_label_set_selectable (GTK_LABEL (r->details), TRUE);

  GtkWidget *actions = gtk_box_new (GTK_ORIENTATION_HORIZONTAL, 12);
  r->trust  = gtk_check_button_new_with_label ("Trusted");
  gtk_widget_set_tooltip_text (r->trust, "Trusted devices can connect without asking");
  r->forget = gtk_button_new_with_label ("Forget");
  gtk_widget_set_no_show_all (r->forget, TRUE);
  gtk_box_pack_start (GTK_BOX (actions), r->trust,  FALSE, FALSE, 0);
  gtk_box_pack_start (GTK_BOX (actions), r->forget, FALSE, FALSE, 0);

  gtk_box_pack_start (GTK_BOX (ex), r->details, FALSE, FALSE, 0);
  gtk_box_pack_start (GTK_BOX (ex), actions,    FALSE, FALSE, 0);
  gtk_container_add (GTK_CONTAINER (r->revealer), ex);

  gtk_box_pack_start (GTK_BOX (v), h,           FALSE, FALSE, 0);
  gtk_box_pack_start (GTK_BOX (v), r->revealer, FALSE, FALSE, 0);
  gtk_container_add (GTK_CONTAINER (r->slide), v);
  gtk_container_add (GTK_CONTAINER (r->row), r->slide);

  g_object_set_data_full (G_OBJECT (r->row), "brow", r, row_free);

  g_signal_connect (r->btn,    "clicked", G_CALLBACK (on_row_button), r);
  g_signal_connect (r->chev,   "clicked", G_CALLBACK (on_chev),       r);
  g_signal_connect (r->trust,  "toggled", G_CALLBACK (on_trust),      r);
  g_signal_connect (r->forget, "clicked", G_CALLBACK (on_forget),     r);

  gtk_widget_show_all (r->row);
  gtk_container_add (GTK_CONTAINER (b->list), r->row);
  rift_reveal_later (r->slide);
  return r;
}

static void
row_update (BRow *r, GDBusProxy *d, GDBusProxy *bat)
{
  RiftBt *b = r->b;

  g_free (r->alias);
  r->alias     = prop_str (d, "Alias");
  r->paired    = prop_bool (d, "Paired");
  r->trusted   = prop_bool (d, "Trusted");
  r->connected = prop_bool (d, "Connected");

  GVariant *v = g_dbus_proxy_get_cached_property (d, "RSSI");
  r->rssi = v ? g_variant_get_int16 (v) : G_MININT;
  if (v) g_variant_unref (v);

  v = bat ? g_dbus_proxy_get_cached_property (bat, "Percentage") : NULL;
  r->battery = v ? g_variant_get_byte (v) : -1;
  if (v) g_variant_unref (v);

  gchar *icon = prop_str (d, "Icon");
  gtk_image_set_from_icon_name (GTK_IMAGE (r->icon), device_icon (icon), GTK_ICON_SIZE_BUTTON);
  gtk_label_set_text (GTK_LABEL (r->name), r->alias ? r->alias : "Unknown device");

  const char *busy = g_hash_table_lookup (b->busy, r->path);
  const char *err  = g_hash_table_lookup (b->errors, r->path);
  gchar *status;

  if (busy)
    status = g_strdup (g_str_equal (busy, "Pair")       ? "Pairing…"
                     : g_str_equal (busy, "Disconnect") ? "Disconnecting…" : "Connecting…");
  else if (err)
    status = g_strdup (err);
  else if (r->connected && r->battery >= 0)
    status = g_strdup_printf ("Connected · Battery %d%%", r->battery);
  else if (r->connected)
    status = g_strdup ("Connected");
  else if (r->paired)
    status = g_strdup ("Paired");
  else
    status = g_strdup ("Not paired");
  gtk_label_set_text (GTK_LABEL (r->status), status);
  g_free (status);

  GtkStyleContext *sc = gtk_widget_get_style_context (r->status);
  if (err && !busy)
    gtk_style_context_add_class (sc, "rift-error");
  else
    gtk_style_context_remove_class (sc, "rift-error");
  if (r->connected && !busy && !err)
    gtk_style_context_add_class (sc, "rift-connected");
  else
    gtk_style_context_remove_class (sc, "rift-connected");

  gtk_widget_set_visible (r->spinner, busy != NULL);
  if (busy)
    gtk_spinner_start (GTK_SPINNER (r->spinner));
  else
    gtk_spinner_stop (GTK_SPINNER (r->spinner));

  const char *label = r->connected ? "Disconnect" : r->paired ? "Connect" : "Pair";
  if (busy && g_str_equal (busy, "Pair"))
    label = "Cancel";
  gtk_button_set_label (GTK_BUTTON (r->btn), label);
  gtk_widget_set_sensitive (r->btn, !busy || g_str_equal (busy, "Pair"));

  gchar *addr = prop_str (d, "Address");
  GString *det = g_string_new (addr ? addr : "");
  if (icon)
    g_string_append_printf (det, " · %s", icon);
  if (r->battery >= 0)
    g_string_append_printf (det, "\nBattery %d%%", r->battery);
  if (r->rssi != G_MININT)
    g_string_append_printf (det, "%sSignal %d dBm", r->battery >= 0 ? " · " : "\n", r->rssi);
  gtk_label_set_text (GTK_LABEL (r->details), det->str);
  g_string_free (det, TRUE);
  g_free (addr);
  g_free (icon);

  r->syncing = TRUE;
  gtk_toggle_button_set_active (GTK_TOGGLE_BUTTON (r->trust), r->trusted);
  r->syncing = FALSE;
  gtk_widget_set_visible (r->forget, r->paired);
}

static void
on_row_activated (GtkListBox *list, GtkListBoxRow *row, RiftBt *b)
{
  BRow *r = g_object_get_data (G_OBJECT (row), "brow");
  if (r)
    on_chev (NULL, r);
}

static gint
sort_rows (GtkListBoxRow *a, GtkListBoxRow *b, gpointer data)
{
  BRow *x = g_object_get_data (G_OBJECT (a), "brow");
  BRow *y = g_object_get_data (G_OBJECT (b), "brow");
  gint rx = x->connected ? 0 : x->paired ? 1 : 2;
  gint ry = y->connected ? 0 : y->paired ? 1 : 2;
  if (rx != ry)
    return rx - ry;
  if (rx == 2 && x->rssi != y->rssi)
    return y->rssi > x->rssi ? 1 : -1;
  return g_utf8_collate (x->alias ? x->alias : "", y->alias ? y->alias : "");
}

static gboolean
filter_rows (GtkListBoxRow *row, gpointer data)
{
  RiftBt *b = data;
  const char *q = gtk_entry_get_text (GTK_ENTRY (b->search));
  if (!*q)
    return TRUE;
  BRow *r = g_object_get_data (G_OBJECT (row), "brow");
  gchar *x = g_utf8_casefold (r->alias ? r->alias : "", -1);
  gchar *y = g_utf8_casefold (q, -1);
  gboolean hit = strstr (x, y) != NULL;
  g_free (x);
  g_free (y);
  return hit;
}

static void
clear_rows (RiftBt *b)
{
  GHashTableIter it;
  gpointer k, v;
  if (!b->rows)
    return;
  g_hash_table_iter_init (&it, b->rows);
  while (g_hash_table_iter_next (&it, &k, &v))
    {
      g_hash_table_iter_remove (&it);
      gtk_widget_destroy (((BRow *) v)->row);
    }
}

/* prompt banner */

static void
prompt_sync (RiftBt *b)
{
  if (!b->prompt_rev)
    return;
  gboolean show = b->prompt_text != NULL;
  if (show)
    {
      gtk_label_set_markup (GTK_LABEL (b->prompt_label), b->prompt_text);
      gtk_widget_set_visible (b->prompt_entry, b->prompt_entry_on);
      gtk_button_set_label (GTK_BUTTON (b->prompt_ok), b->prompt_entry_on ? "Pair" : "Confirm");
      gtk_widget_set_visible (b->prompt_ok, b->prompt_confirm_on);
      gtk_button_set_label (GTK_BUTTON (b->prompt_no), b->prompt_confirm_on ? "Reject" : "Dismiss");
    }
  gtk_revealer_set_reveal_child (GTK_REVEALER (b->prompt_rev), show);
}

static void
build_prompt (RiftBt *b)
{
  b->prompt_rev = gtk_revealer_new ();
  gtk_revealer_set_transition_type (GTK_REVEALER (b->prompt_rev), GTK_REVEALER_TRANSITION_TYPE_SLIDE_DOWN);
  gtk_revealer_set_transition_duration (GTK_REVEALER (b->prompt_rev), 180);

  GtkWidget *frame = gtk_frame_new (NULL);
  GtkWidget *box   = gtk_box_new (GTK_ORIENTATION_VERTICAL, 6);
  gtk_container_set_border_width (GTK_CONTAINER (box), 8);

  b->prompt_label = gtk_label_new (NULL);
  gtk_label_set_line_wrap (GTK_LABEL (b->prompt_label), TRUE);
  gtk_label_set_xalign (GTK_LABEL (b->prompt_label), 0);

  b->prompt_entry = gtk_entry_new ();
  gtk_widget_set_no_show_all (b->prompt_entry, TRUE);

  GtkWidget *btns = gtk_box_new (GTK_ORIENTATION_HORIZONTAL, 6);
  gtk_widget_set_halign (btns, GTK_ALIGN_END);
  b->prompt_no = gtk_button_new_with_label ("Reject");
  b->prompt_ok = gtk_button_new_with_label ("Confirm");
  gtk_widget_set_no_show_all (b->prompt_ok, TRUE);
  gtk_style_context_add_class (gtk_widget_get_style_context (b->prompt_ok), "suggested-action");
  gtk_box_pack_start (GTK_BOX (btns), b->prompt_no, FALSE, FALSE, 0);
  gtk_box_pack_start (GTK_BOX (btns), b->prompt_ok, FALSE, FALSE, 0);

  gtk_box_pack_start (GTK_BOX (box), b->prompt_label, FALSE, FALSE, 0);
  gtk_box_pack_start (GTK_BOX (box), b->prompt_entry, FALSE, FALSE, 0);
  gtk_box_pack_start (GTK_BOX (box), btns,            FALSE, FALSE, 0);
  gtk_container_add (GTK_CONTAINER (frame), box);
  gtk_container_add (GTK_CONTAINER (b->prompt_rev), frame);

  g_signal_connect (b->prompt_ok,    "clicked",  G_CALLBACK (on_prompt_ok), b);
  g_signal_connect (b->prompt_entry, "activate", G_CALLBACK (on_prompt_ok), b);
  g_signal_connect (b->prompt_no,    "clicked",  G_CALLBACK (on_prompt_no), b);

  gtk_widget_show_all (b->prompt_rev);
  gtk_box_pack_start (GTK_BOX (b->page), b->prompt_rev, FALSE, FALSE, 0);
  gtk_box_reorder_child (GTK_BOX (b->page), b->prompt_rev, 1);   /* right under the header */
}

/* refresh */

static void
sync_adapters (RiftBt *b)
{
  GList *paths = adapter_paths (b);
  GString *sig = g_string_new (NULL);
  for (GList *l = paths; l; l = l->next)
    g_string_append_printf (sig, "%s;", (char *) l->data);

  if (g_strcmp0 (sig->str, b->adapters_sig) != 0)
    {
      g_free (b->adapters_sig);
      b->adapters_sig = g_strdup (sig->str);
      gtk_combo_box_text_remove_all (GTK_COMBO_BOX_TEXT (b->adapter));
      for (GList *l = paths; l; l = l->next)
        {
          GDBusProxy *a = iface_proxy (b, l->data, IF_ADAPTER);
          gchar *alias = prop_str (a, "Alias");
          const char *hci = strrchr (l->data, '/');
          gchar *label = g_strdup_printf ("%s (%s)", alias ? alias : "Adapter", hci ? hci + 1 : "");
          gtk_combo_box_text_append (GTK_COMBO_BOX_TEXT (b->adapter), l->data, label);
          g_free (label);
          g_free (alias);
          g_clear_object (&a);
        }
    }
  if (b->adapter_path)
    gtk_combo_box_set_active_id (GTK_COMBO_BOX (b->adapter), b->adapter_path);
  gtk_widget_set_visible (b->adapter, g_list_length (paths) > 1);
  g_string_free (sig, TRUE);
  g_list_free_full (paths, g_free);
}

static gboolean
do_refresh (gpointer data)
{
  RiftBt *b = data;
  b->refresh_id = 0;

  pick_adapter (b);
  register_agent (b);

  /* the adapter came back after an unblock from the switch: power it on */
  if (b->power_pending && b->adapter_path)
    {
      b->power_pending = FALSE;
      if (b->power_pending_id)
        {
          g_source_remove (b->power_pending_id);
          b->power_pending_id = 0;
        }
      if (b->want_power && !adapter_powered (b))
        set_prop (b, b->adapter_path, IF_ADAPTER, "Powered", g_variant_new_boolean (TRUE), power_done, b);
    }

  update_panel_icon (b);
  if (!b->page)
    return G_SOURCE_REMOVE;

  gboolean running = bluez_running (b);
  gboolean on      = running && (adapter_powered (b) || b->power_pending);
  gboolean soft, hard;
  rfkill_bt_state (&soft, &hard);
  gboolean unblockable = !b->adapter_path && soft && !hard;

  b->syncing = TRUE;
  gtk_widget_set_sensitive (b->power, running && (b->adapter_path || unblockable || b->power_pending));
  gtk_switch_set_active (GTK_SWITCH (b->power), on);
  sync_adapters (b);
  b->syncing = FALSE;

  GDBusProxy *ad = iface_proxy (b, b->adapter_path, IF_ADAPTER);
  if (prop_bool (ad, "Discovering"))
    gtk_spinner_start (GTK_SPINNER (b->spinner));
  else
    gtk_spinner_stop (GTK_SPINNER (b->spinner));
  g_clear_object (&ad);

  const char *ph = NULL;
  if (!running)              ph = "The Bluetooth service (bluetoothd) is not running.";
  else if (!b->adapter_path) ph = b->power_pending ? "Turning Bluetooth on…"
                                : hard            ? "Bluetooth is disabled by a hardware switch."
                                : soft            ? "Bluetooth is off."
                                :                   "No Bluetooth adapter found.";
  else if (!on)              ph = "Bluetooth is off.";
  if (ph)
    {
      clear_rows (b);
      gtk_label_set_text (GTK_LABEL (b->placeholder), ph);
      return G_SOURCE_REMOVE;
    }
  gtk_label_set_text (GTK_LABEL (b->placeholder), "Searching for devices…");
  if (gtk_widget_get_mapped (b->page))
    start_discovery (b);

  /* paired or connected always, the rest only if they have a name */
  GHashTable *seen = g_hash_table_new (g_str_hash, g_str_equal);
  GList *objs = g_dbus_object_manager_get_objects (b->mgr);
  for (GList *l = objs; l; l = l->next)
    {
      const char *path = g_dbus_object_get_object_path (l->data);
      GDBusProxy *d = iface_proxy (b, path, IF_DEVICE);
      if (!d)
        continue;
      gchar *adapter = prop_str (d, "Adapter");
      gboolean keep = g_strcmp0 (adapter, b->adapter_path) == 0
                   && (prop_bool (d, "Paired") || prop_bool (d, "Connected")
                       || prop_has (d, "Name") || g_hash_table_contains (b->busy, path));
      g_free (adapter);
      if (keep)
        {
          GDBusProxy *bat = iface_proxy (b, path, IF_BATTERY);
          BRow *r = g_hash_table_lookup (b->rows, path);
          if (!r)
            {
              r = row_new (b, path);
              g_hash_table_insert (b->rows, r->path, r);
            }
          row_update (r, d, bat);
          g_hash_table_add (seen, r->path);
          g_clear_object (&bat);
        }
      g_object_unref (d);
    }
  g_list_free_full (objs, g_object_unref);

  GHashTableIter it;
  gpointer k, v;
  g_hash_table_iter_init (&it, b->rows);
  while (g_hash_table_iter_next (&it, &k, &v))
    if (!g_hash_table_contains (seen, k))
      {
        g_hash_table_iter_remove (&it);
        gtk_widget_destroy (((BRow *) v)->row);
      }
  g_hash_table_unref (seen);

  gtk_list_box_invalidate_sort (GTK_LIST_BOX (b->list));
  return G_SOURCE_REMOVE;
}

static void
schedule_refresh (RiftBt *b)
{
  if (!b->refresh_id)
    b->refresh_id = g_timeout_add (150, do_refresh, b);
}

/* page binding */

static void
on_page_map (GtkWidget *page, RiftBt *b)
{
  start_discovery (b);
  schedule_refresh (b);
}

static void
on_page_unmap (GtkWidget *page, RiftBt *b)
{
  stop_discovery (b);
}

static void
on_adapter (GtkComboBox *cb, RiftBt *b)
{
  const char *id = gtk_combo_box_get_active_id (cb);
  if (b->syncing || !id)
    return;
  g_free (b->adapter_pref);
  b->adapter_pref = g_strdup (id);
  stop_discovery (b);
  clear_rows (b);
  schedule_refresh (b);
}

static void
detach (RiftBt *b)
{
  if (!b->page)
    return;
  /* closing drops any pairing prompt */
  pending_reject (b, "org.bluez.Error.Rejected");
  prompt_clear (b);
  stop_discovery (b);
  clear_rows (b);
  g_clear_pointer (&b->rows, g_hash_table_unref);
  g_clear_pointer (&b->adapters_sig, g_free);
  g_signal_handlers_disconnect_by_data (b->page,    b);
  g_signal_handlers_disconnect_by_data (b->list,    b);
  g_signal_handlers_disconnect_by_data (b->power,   b);
  g_signal_handlers_disconnect_by_data (b->adapter, b);
  g_signal_handlers_disconnect_by_data (b->search,  b->list);
  g_signal_handlers_disconnect_by_data (b->prompt_ok,    b);
  g_signal_handlers_disconnect_by_data (b->prompt_entry, b);
  g_signal_handlers_disconnect_by_data (b->prompt_no,    b);
  b->page = b->power = b->adapter = b->spinner = b->search = b->list = b->placeholder = NULL;
  b->prompt_rev = b->prompt_label = b->prompt_entry = b->prompt_ok = b->prompt_no = NULL;
}

static void
on_page_destroy (GtkWidget *page, RiftBt *b)
{
  detach (b);
}

void
rift_bt_attach (RiftBt *b, GtkWidget *page)
{
  detach (b);

  b->page        = page;
  b->power       = g_object_get_data (G_OBJECT (page), "power");
  b->adapter     = g_object_get_data (G_OBJECT (page), "adapter");
  b->spinner     = g_object_get_data (G_OBJECT (page), "spinner");
  b->search      = g_object_get_data (G_OBJECT (page), "search");
  b->list        = g_object_get_data (G_OBJECT (page), "list");
  b->placeholder = g_object_get_data (G_OBJECT (page), "placeholder");
  b->rows        = g_hash_table_new (g_str_hash, g_str_equal);
  build_prompt (b);
  prompt_sync (b);

  gtk_list_box_set_sort_func (GTK_LIST_BOX (b->list), sort_rows, NULL, NULL);
  gtk_list_box_set_filter_func (GTK_LIST_BOX (b->list), filter_rows, b, NULL);

  g_signal_connect (b->list,    "row-activated",  G_CALLBACK (on_row_activated), b);
  g_signal_connect (b->power,   "notify::active", G_CALLBACK (on_power),         b);
  g_signal_connect (b->adapter, "changed",        G_CALLBACK (on_adapter),       b);
  g_signal_connect_swapped (b->search, "search-changed",
                            G_CALLBACK (gtk_list_box_invalidate_filter), b->list);
  g_signal_connect (page, "map",     G_CALLBACK (on_page_map),     b);
  g_signal_connect (page, "unmap",   G_CALLBACK (on_page_unmap),   b);
  g_signal_connect (page, "destroy", G_CALLBACK (on_page_destroy), b);

  schedule_refresh (b);
}

/* lifecycle */

static void
on_name_owner (GObject *o, GParamSpec *p, RiftBt *b)
{
  /* bluetoothd went away, our registration is gone */
  b->agent_registered = FALSE;
  g_clear_pointer (&b->discovering_on, g_free);
  pending_reject (b, "org.bluez.Error.Canceled");
  prompt_clear (b);
  schedule_refresh (b);
}

static void
mgr_ready (GObject *src, GAsyncResult *res, gpointer data)
{
  GError *e = NULL;
  GDBusObjectManager *m = g_dbus_object_manager_client_new_for_bus_finish (res, &e);
  if (is_cancelled (e))
    {
      g_error_free (e);
      return;
    }
  RiftBt *b = data;
  if (!m)
    {
      g_warning ("riftnetwork: bluez: %s", e->message);
      g_error_free (e);
      schedule_refresh (b);
      return;
    }
  b->mgr  = m;
  b->conn = g_object_ref (g_dbus_object_manager_client_get_connection (G_DBUS_OBJECT_MANAGER_CLIENT (m)));

  g_signal_connect_swapped (m, "object-added",       G_CALLBACK (schedule_refresh), b);
  g_signal_connect_swapped (m, "object-removed",     G_CALLBACK (schedule_refresh), b);
  g_signal_connect_swapped (m, "interface-added",    G_CALLBACK (schedule_refresh), b);
  g_signal_connect_swapped (m, "interface-removed",  G_CALLBACK (schedule_refresh), b);
  g_signal_connect_swapped (m, "interface-proxy-properties-changed", G_CALLBACK (schedule_refresh), b);
  g_signal_connect (m, "notify::name-owner", G_CALLBACK (on_name_owner), b);

  schedule_refresh (b);
}

RiftBt *
rift_bt_new (RiftPlugin *rp)
{
  RiftBt *b = g_new0 (RiftBt, 1);
  b->rp         = rp;
  b->cancel     = g_cancellable_new ();
  b->busy       = g_hash_table_new_full (g_str_hash, g_str_equal, g_free, g_free);
  b->errors     = g_hash_table_new_full (g_str_hash, g_str_equal, g_free, g_free);
  b->agent_path = g_strdup_printf ("/org/xfce/riftnetwork/agent%d",
                                   xfce_panel_plugin_get_unique_id (rp->plugin));
  update_panel_icon (b);
  g_dbus_object_manager_client_new_for_bus (G_BUS_TYPE_SYSTEM,
                                            G_DBUS_OBJECT_MANAGER_CLIENT_FLAGS_NONE,
                                            BLUEZ, "/", NULL, NULL, NULL,
                                            b->cancel, mgr_ready, b);
  return b;
}

void
rift_bt_free (RiftBt *b)
{
  detach (b);
  pending_reject (b, "org.bluez.Error.Canceled");
  g_cancellable_cancel (b->cancel);
  g_clear_object (&b->cancel);
  if (b->refresh_id)
    g_source_remove (b->refresh_id);
  if (b->power_retry_id)
    g_source_remove (b->power_retry_id);
  if (b->power_pending_id)
    g_source_remove (b->power_pending_id);

  if (b->conn)
    {
      if (b->agent_registered)
        g_dbus_connection_call (b->conn, BLUEZ, "/org/bluez", IF_AGENTMGR, "UnregisterAgent",
                                g_variant_new ("(o)", b->agent_path), NULL,
                                G_DBUS_CALL_FLAGS_NONE, -1, NULL, NULL, NULL);
      if (b->agent_reg_id)
        g_dbus_connection_unregister_object (b->conn, b->agent_reg_id);
    }
  if (b->mgr)
    g_signal_handlers_disconnect_by_data (b->mgr, b);
  g_clear_object (&b->mgr);
  g_clear_object (&b->conn);

  g_hash_table_unref (b->busy);
  g_hash_table_unref (b->errors);
  g_free (b->adapter_path);
  g_free (b->adapter_pref);
  g_free (b->agent_path);
  g_free (b->pending_method);
  g_free (b->prompt_text);
  g_free (b);
}
