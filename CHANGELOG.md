# Changelog

## 0.5.2

- Bluetooth: let the power switch remove an rfkill block when the adapter is hidden by rfkill (#4).
- Popup: keep the GTK theme's switch image when using theme style (#4).

## 0.5.1

- Fixed a crash when connecting to a new network. Thanks @hezy (#3).

## 0.5.0

- Renamed the plugin from riftcombined to riftnetwork. Panel items from the old name need to be removed and added again.
- Removed the combined **Rift Network** item. **Rift Wi-Fi** and **Rift Bluetooth** remain.
- Added **Network settings…** (opens `nm-connection-editor`) and **Bluetooth settings…** (opens `blueman-manager`). Each button appears only if its program is installed.
- Wi-Fi: a failed attempt now removes only the profile it created, and only for wrong-password failures. Thanks to @hezy (PR #2). This was re-implemented from the PR description, not merged from the PR branch.
- Bluetooth: at most two connects run at once. Turning the adapter off cancels pending connects first, so the switch no longer waits for them.

## 0.4.1

- Earlier builds, see git history.
