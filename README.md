<p align="center">
  <img alt="Xfce panel plugin" src="https://img.shields.io/badge/Xfce-panel%20plugin-2284f2?style=flat-square">
  <img alt="Wayland and X11" src="https://img.shields.io/badge/Wayland%20%7C%20X11-supported-3daee9?style=flat-square">
  <img alt="Language" src="https://img.shields.io/badge/written%20in-C%20%2B%20GTK3-555?style=flat-square">
  <img alt="License" src="https://img.shields.io/badge/license-GPL--3.0--or--later-blue?style=flat-square">
</p>

## Important! : Live in AUR you can download it by running "yay -S xfce4-riftnetwork-plugin" (or paru -S xfce4-riftnetwork-plugin)

<p align="center">
  <b>A real Xfce panel plugin for Wi-Fi and Bluetooth.</b><br>
  KDE-style popups, live signal, pairing, animations, and a theme you can bend to your taste.<br>
  Pure C. No Python. No tray applets.
</p>

<p align="center">
  <img src="docs/screenshots/hero.png" alt="Rift popup open on an Xfce panel" width="85%">
</p>

---

## Why?

Xfce ships proper panel plugins for audio and battery, but **Wi-Fi and Bluetooth are left to generic
tray icons**: `nm-applet` and `blueman-applet`. Those open a whole GTK window (Blueman's is Python
and can take many seconds to appear), look nothing like the rest of the panel, and can't be placed
or configured like a normal panel item.

Rift fills that gap. It's a native `xfce4-panel` plugin that shows up in
**Panel Preferences → Items → Add**, opens instantly, and talks directly to NetworkManager and BlueZ.

## Screenshots

| Wi-Fi | Bluetooth |
|:---:|:---:|
| <img src="docs/screenshots/wifi.png" width="400"> | <img src="docs/screenshots/bluetooth.png" width="400"> |
| **Liquid glass style** | **Properties dialog** |
| <img src="docs/screenshots/glass.png" width="400"> | <img src="docs/screenshots/properties.png" width="400"> |

## Features

### Two panel items, one library

| Item | What it is |
|---|---|
| **Rift Wi-Fi** | Wi-Fi networks |
| **Rift Bluetooth** | Bluetooth devices |

Both share one library and are styled independently, so your Wi-Fi and Bluetooth buttons can look different.

### Wi-Fi

- Live network list: connected first, then saved, then by signal strength
- Click a row to expand it: security type, signal %, channel and band (2.4 / 5 / 6 GHz), BSSID
- **Inline password** with a show/hide toggle; without opening a fukin seperate dialog
- If you typed the Wrong password The row turns red, the bad profile is removed, and it reopens for another try
- Forget saved networks, search/filter the list
- **Network settings…** button at the bottom opens `nm-connection-editor` (shown only if it's installed) 
- **Multiple adapters:** it automatically names the network like for example if your wifi name is "fiber" it will say fiber (wlan1) and fiber (wlan2) (or as per the name of your adapter) when you have more than one Wi-Fi card
- Scans only while the popup is open

### Bluetooth

- Paired devices first, then nearby ones sorted by signal; discovery runs only while the tab is visible
- Pair, connect, disconnect, and cancel a pairing in progress
- Newly paired devices are trusted and connected automatically, like KDE
- Expand a device for its address, type, battery %, signal, a **Trusted** checkbox, and **Forget**
- **Built-in pairing agent:** confirmation codes, PIN and passkey entry, and "allow this device?" prompts appear inside the popup, and the popup opens itself if a request arrives while it's closed
- Power switch that unblocks rfkill when needed
- **Bluetooth settings…** button at the bottom opens `blueman-manager` (shown only if it's installed)
- **Multiple adapters:** `hci0` / `hci1` picker when you have more than one (currently dosent works)

### The panel icon are animated..theres some bug but its animated

- **Wi-Fi signal bars** drawn at the exact panel icon size: strong (≥70%), medium (≥40%), weak (≥10%)
- **Optional percentage** shown right next to the icon
- **Animated** while connecting
- Changes to a **wired**, **cellular**, or **Bluetooth-network** icon when that's your active connection
- Switches to a **VPN** icon when a VPN is up
- Tooltip shows the network name and signal %

### Looks and feel

- **Styles:** follow your GTK theme, solid color, or **liquid glass** (translucent pane with a sheen and lit rim)
- Custom **background, text, border, and accent colors** (with alpha), plus **corner radius**
- **Open/close animations:** fade, slide, fade + slide, or zoom, with adjustable duration. Closing animates too (Esc, click outside, or focus loss)
- **Resize by dragging any edge or corner** (except the one touching the panel); the size is remembered
- **Starts fresh every time:** closing the popup resets everything. Half-typed passwords, expanded rows, and search text never carry over to the next open.

> **About "liquid glass":** it's a translucent, shimmering pane, not frosted blur. Real background
> blur needs compositor support that neither labwc nor xfwm4 provides.

## Installation

### Arch Linux
```bash
yay -S xfce4-riftnetwork-plugin
```
or

```bash
git clone https://github.com/Anand-Rift/xfce4-riftnetwork-plugin.git
cd xfce4-riftnetwork-plugin
makepkg -si
xfce4-panel -r
```

### Other distros (build from source)

Dependencies: `meson`, `ninja`, a C compiler, and development files for GTK 3, `libxfce4panel-2.0`
(4.18+), `libxfce4util`, `libnm` (1.24+), and optionally `gtk-layer-shell`.

```bash
# Debian / Ubuntu
sudo apt install meson ninja-build build-essential libgtk-3-dev libxfce4panel-2.0-dev \
                 libxfce4util-dev libnm-dev libgtk-layer-shell-dev

# Fedora
sudo dnf install meson ninja-build gcc gtk3-devel xfce4-panel-devel libxfce4util-devel \
                 NetworkManager-libnm-devel gtk-layer-shell-devel
```

```bash
meson setup build --prefix=/usr
ninja -C build
sudo ninja -C build install
xfce4-panel -r
```

Runtime needs `NetworkManager` (Wi-Fi) and `bluez` (Bluetooth). Pass `-Dwayland=disabled` to build
without `gtk-layer-shell`.

## Setup

1. Open **Panel Preferences → Items → +** and add **Rift Wi-Fi**, **Rift Bluetooth**, or both.

   Upgrading from 0.4.x? The old **Rift Network** item no longer exists. Remove it from
   **Panel Preferences → Items** and add the Wi-Fi and Bluetooth items instead.
2. **Remove `nm-applet` and `blueman-applet` from your autostart** (Session and Startup →
   Application Autostart). If they keep running they compete with Rift for password prompts and
   pairing requests, and you'll get their dialogs instead of Rift's.
3. Right-click the item → **Properties** to customize it. Changes apply live.

## Configuration

Right-click → **Properties**:

| Tab | Options |
|---|---|
| **Appearance** | Style (theme / solid / glass), background, text, border and accent colors, corner radius |
| **Animation** | Effect (none / fade / slide / fade + slide / zoom) and duration |
| **Behavior** | Search bar on/off, drag-to-resize on/off, Wi-Fi percentage next to the icon, popup width and height |

**Restore Defaults** is one click away. Settings are stored per panel item in a plain keyfile managed by Xfce.

## Compatibility

| | |
|---|---|
| **Xfce panel** | 4.20 recommended; 4.18+ supported |
| **Wayland** | Developed and tested on Arch Linux with **Xfce 4.20 on labwc** |
| **X11 (xfwm4)** | Supported through a 4.18-compatible code path. Turn on the compositor (*Window Manager Tweaks → Compositor*) for transparency, rounded corners and animations; without one, Rift falls back to plain, square, un-animated drawing |

## How it works

Rift is a small C plugin (~4,000 lines) with no daemon of its own:

- **Wi-Fi:** talks to NetworkManager through `libnm`: scanning, activation, saved connections, rfkill state
- **Bluetooth:** talks to `bluetoothd` over D-Bus (`org.bluez`) through GDBus, with its own `Agent1` implementation for pairing
- **Popup:** on Xfce 4.20 it uses the panel's popup helper for correct placement on both labwc and xfwm4; on 4.18 it falls back to a manual implementation
- **Resizing:** uses window-local pointer coordinates only, because Wayland doesn't expose global pointer positions

Everything is event-driven: the plugin redraws when NetworkManager or BlueZ report a change. It doesn't poll while the popup is closed.

## Known limitations

- Hidden networks and WEP networks aren't supported in the popup
- Enterprise (802.1X) networks need `nm-connection-editor` to set up
- There is no NetworkManager secret agent. If a saved network's password changes, use **Forget** and re-enter it
- Wired, VPN, and tethering connections are reflected in the panel icon, but only Wi-Fi networks appear in the popup list
- Bluetooth connects run two at a time. Clicking more devices shows "Wait for the other device first" until one finishes.
## Thanks

Thanks to [Hezy](https://github.com/hezy)  for the Wi-Fi profile fix in #2. A failed connection now removes only the profile that attempt created, not every saved network with that name. The change was re-implemented from the PR description in 0.5.0.

## Roadmap

- [ ] Wired / VPN / tethering rows in the popup
- [ ] Hidden-network support
- [ ] A NetworkManager secret agent for expired saved passwords
- [ ] Translations

## Contributing

Issues and pull requests are welcome. If something misbehaves, please include your Xfce panel
version, whether you're on X11 or Wayland (and which compositor), and the output of
`xfce4-panel -q && xfce4-panel` run from a terminal.

## License

GPL-3.0-or-later. See [`LICENSE`](LICENSE).

## Credits

Design inspired by the network and Bluetooth applets in KDE Plasma. Built on the shoulders of
`libxfce4panel`, `libnm`, BlueZ, and GTK.
