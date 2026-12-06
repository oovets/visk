# Visk

Visk is a small, keyboard-first BlueBubbles client for Linux. Read and send
text in your existing iMessage conversations from a compact chat window. On
Hyprland, Visk opens in the lower-right corner of your active display. On
Omarchy, it follows your theme, text size and language.

![Visk showing a sample iMessage conversation](share/preview.png)

## Install from source on Arch Linux or Omarchy

Visk connects to a running BlueBubbles server on macOS with iMessage set up.
Have the server URL and BlueBubbles password ready. [BlueBubbles server setup](https://bluebubbles.app/install/)

```sh
sudo pacman -S --needed git base-devel cmake dbus qt6-base qt6-declarative \
  qt6-wayland qt6-svg layer-shell-qt libyaml libsecret libsoup3

git clone https://github.com/oovets/visk.git
cd visk
bin/build
cmake --install build --prefix "$HOME/.local"
```

Open **Visk** from your app launcher or run `~/.local/bin/visk`.

## Connect to BlueBubbles

Open Visk and enter the server URL, such as `https://bluebubbles.example.com`,
and its password. Visk uses your desktop keyring to save the password between
launches. To switch servers later, open **Connection settings** from the
conversation list’s three-dot button.

Visk can also reuse credentials from an existing `imessage-tui` setup. If you
already export `BB_SERVER_URL` and `BB_PASSWORD` in your shell, run
`~/.local/bin/visk --import-environment` once to save them. The import requires
a desktop keyring that supports Secret Service.

## Using Visk

- Find conversations by name. Visk uses contact names from BlueBubbles when
  available, and a dot marks chats with unread messages.
- Open a direct conversation and click the pencil or press **F2** to set a
  contact alias. Visk saves aliases locally for that server. Remove an alias
  from the same dialog to use the original name again.
- See a short quote and who sent it above each iMessage reply. Visk fetches
  older originals from BlueBubbles when needed.
- See reactions such as ❤️, 👍 and 😂 under the message they belong to.
- Click a link to open it in your browser. Click a photo to open it fullscreen,
  choose **100%** for original size, and press **Esc** to return to the chat.

Press **Ctrl+D** in a chat to choose a second conversation. Both chats appear
in the same window, one above the other. Click a chat’s header to write in that
chat. Press **Ctrl+D** again to return to the selected conversation.

## Tray and global shortcut

Closing the chat window hides Visk in the system tray while it keeps receiving
messages. New messages show up in your desktop notifications when you are away
from their conversation. Click an active notification to open its conversation.
Click Visk’s tray icon to show the app again, or choose **Quit Visk** from the
tray menu to exit.

Bind `visk --toggle` to a global shortcut to show or hide Visk. On Omarchy with
Lua bindings, add a line like this to `~/.config/hypr/bindings.lua`. Use the full
path to the binary if `~/.local/bin` is missing from your session’s `PATH`.

```lua
o.bind("SUPER + SHIFT + V", "Show or hide Visk", "visk --toggle")
```

## Keyboard shortcuts

| Key | Action |
|---|---|
| ↑ / ↓ | Move through the conversation list |
| Enter | Open the selected conversation or send a message |
| Shift+Enter | Insert a line break |
| Ctrl+K | Find a conversation |
| F2 | Edit the current contact's alias |
| Ctrl+↑ / Ctrl+↓ | Grow or shrink the window |
| Ctrl+D | Open or close the split view |
| Ctrl+R | Show or hide message reactions |
| Ctrl+Shift+R | Reload the current view |
| Ctrl+T | Show or hide message timestamps |
| Esc | Go back, close the photo viewer, or hide Visk |
| Ctrl+W | Hide Visk or close the photo viewer |
| Ctrl+Q | Quit Visk |
| F1 | Show keyboard shortcuts |

## Development

Run `bin/test` to build Visk and run its Qt tests offscreen. The tests use a
local BlueBubbles fixture.

Visk is licensed under the [MIT License](LICENSE).
