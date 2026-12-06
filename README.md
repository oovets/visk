# Visk

Visk is a small, keyboard-first messaging client for Linux. Read and send
text in your existing iMessage and Telegram conversations from one compact
chat window. Connect either service or both. On Hyprland, Visk opens in the
lower-right corner of your active display. On Omarchy, it follows your theme,
text size and language.

| Chat list | Split view |
| --- | --- |
| [<img src="share/chat-list.png" alt="Visk showing the conversation list" width="386">](share/chat-list.png) | [<img src="share/split-view.png" alt="Visk showing two conversations in one window" width="386">](share/split-view.png) |

## Install from source on Arch Linux or Omarchy

```sh
sudo pacman -S --needed git base-devel cmake dbus go qt6-base qt6-declarative \
  qt6-wayland qt6-svg layer-shell-qt libyaml libsecret libsoup3

git clone https://github.com/oovets/visk.git
cd visk
bin/build
cmake --install build --prefix "$HOME/.local"
```

Open **Visk** from your app launcher or run `~/.local/bin/visk`.

The default build uses Go to build the Telegram helper. For an iMessage-only
build, configure CMake with `-DVISK_ENABLE_TELEGRAM=OFF`.

## Connect to BlueBubbles

For iMessage, Visk connects to a running BlueBubbles server on macOS.
Keep the server URL and BlueBubbles password handy. [BlueBubbles server setup](https://bluebubbles.app/install/)

Open Visk and enter the server URL, such as `https://bluebubbles.example.com`,
and its password. Visk uses your desktop keyring to save the password between
launches. To switch servers later, open **Connection settings** from the
conversation list’s three-dot button and choose **BlueBubbles**.

Visk can also reuse credentials from an existing `imessage-tui` setup. If you
already export `BB_SERVER_URL` and `BB_PASSWORD` in your shell, run
`~/.local/bin/visk --import-environment` once to save them. The import requires
a desktop keyring that supports Secret Service.

## Connect to Telegram

Select **Telegram** on first launch or from **Connection settings** in the
conversation list’s three-dot menu. For your first Visk connection, choose
**Connect** to use an existing Telegram session from `imessage-tui` in the
same desktop keyring.

To sign in to Telegram for Visk, run this in a terminal.

```sh
~/.local/bin/visk-telegram login
```

In the Telegram mobile app, open **Settings → Devices → Link Desktop Device**
and scan the QR code. To sign in with a phone number and code, add `--phone`
to the command.

The login command can use an API ID and hash from an existing session, or
from `BB_TELEGRAM_API_ID` and `BB_TELEGRAM_API_HASH` or `TG_API_ID` and
`TG_API_HASH`. It prompts for them when needed. Get your API ID and hash
under **API development tools**. [Telegram API setup](https://core.telegram.org/api/obtaining_api_id)

Visk saves the session in your desktop keyring. After signing in, select
**Connect** in Visk. Telegram uses the same conversation list, composer, split
view and desktop notifications as iMessage.

## Using Visk

- Find conversations by name. A dot marks chats with unread messages.
- Open a direct conversation and click the pencil or press **F2** to set a
  contact alias. Visk saves aliases locally. Remove an alias from the same
  dialog to use the original name again.
- See a short quote and who sent it above a reply.
- Hover over a message and click **↩** to reply. The original appears above the
  writing field until you send the reply or close the quote. Sending iMessage
  replies requires the [BlueBubbles Private API](https://docs.bluebubbles.app/client).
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
| Ctrl+T | Show or hide message timestamps, which start hidden |
| Esc | Go back, close the photo viewer, or hide Visk |
| Ctrl+W | Hide Visk or close the photo viewer |
| Ctrl+Q | Quit Visk |
| F1 | Show keyboard shortcuts |

## Development

Run `bin/test` to build Visk and run its Qt tests offscreen. The tests use
local BlueBubbles and Telegram fixtures.

Visk is licensed under the [MIT License](LICENSE).
