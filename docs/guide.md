# Visk guide

[Back to Visk](../README.md)

## Install

### Arch Linux and Omarchy

Download the x86-64 package from [GitHub Releases](https://github.com/oovets/visk/releases/latest).
For Visk 0.3.0, run this from your downloads directory.

```sh
sudo pacman -U ./visk-0.3.0-1-x86_64.pkg.tar.zst
```

Open **Visk** from your app launcher or run `visk`.

### Build from source

Build Visk from source on Arch Linux or Omarchy.

```sh
sudo pacman -S --needed git base-devel cmake dbus go qt6-base qt6-declarative \
  qt6-multimedia qt6-wayland qt6-svg layer-shell-qt libyaml libsecret libsoup3 ffmpeg

git clone https://github.com/oovets/visk.git
cd visk
bin/build
cmake --install build --prefix "$HOME/.local"
```

Open **Visk** from your app launcher or run `~/.local/bin/visk`. If `~/.local/bin`
is missing from your `PATH`, use the full path when running Visk commands.

### macOS

Build the macOS app with [Homebrew](https://brew.sh/) and the Xcode Command Line
Tools. If the tools are missing, install them with `xcode-select --install`.

```sh
brew install cmake go pkgconf qtbase qtdeclarative qtmultimedia qtsvg libyaml libsoup ffmpeg

git clone https://github.com/oovets/visk.git
cd visk
bin/build
cmake --install build --prefix "$HOME/Applications"
open "$HOME/Applications/Visk.app"
```

After installation, you can also open **Visk** from the `Applications` folder
in your home folder in Finder. The app uses the installed Homebrew libraries.
The macOS build has been tested on Apple Silicon.

### Build without Telegram

The default build uses Go to build the Telegram helper. To build for iMessage
only, run `cmake -S . -B build -DVISK_ENABLE_TELEGRAM=OFF` before `bin/build`.

## Connect accounts

Connect either service during setup. To add or change a connection later, click
the gear to open **Settings**, then **Connection settings**. Settings also shows
whether live updates are working.

### iMessage via BlueBubbles

Visk connects to a running BlueBubbles server. The server can run on the same
Mac as Visk or on another reachable Mac.
[BlueBubbles server setup](https://bluebubbles.app/install/#server-installation)

Enter the server URL and password on the setup screen. Choose **BlueBubbles**
in **Connection settings** to reopen this screen. Visk saves the password in
your desktop keyring on Linux or your login Keychain on macOS.

If your `imessage-tui` setup already exports `BB_SERVER_URL` and `BB_PASSWORD`,
run `visk --import-environment` on Linux or the command below on macOS to save
them. On Linux, the import needs a keyring that supports Secret Service.

```sh
"$HOME/Applications/Visk.app/Contents/MacOS/Visk" --import-environment
```

Sending inline iMessage replies requires the BlueBubbles Private API.
[Private API features](https://docs.bluebubbles.app/client#private-api-features)

### Telegram

Choose **Telegram** during setup or in **Connection settings**. If you have an
`imessage-tui` session in the same keyring or Keychain, select **Connect** to
reuse it. To sign in to a new session, run the login command in a terminal.
On Linux, use the following command.

```sh
visk-telegram login
```

On macOS, select **Copy login command** in Visk and paste it into Terminal.
For the installation above, the command is the following.

```sh
"$HOME/Applications/Visk.app/Contents/MacOS/visk-telegram" login
```

In the Telegram mobile app, open **Settings → Devices → Link Desktop Device**
and scan the QR code. Add `--phone` to sign in with a phone number and code.
Visk saves the new session in your desktop keyring on Linux or your Keychain on
macOS. Select **Connect** in Visk when sign-in is complete.

The login command reads the API ID and hash from an existing session or from
`BB_TELEGRAM_API_ID` and `BB_TELEGRAM_API_HASH` or `TG_API_ID` and `TG_API_HASH`.
It prompts you for any credentials it needs. Get your API ID and hash under
**API development tools**. [Telegram API setup](https://core.telegram.org/api/obtaining_api_id)

## Using Visk

On macOS, use **Command (⌘)** for shortcuts shown with **Ctrl**.

- Press **Ctrl+F** to find conversations by name. Visk uses contact names from
  BlueBubbles when available, and a dot marks chats with unread messages.
  Each conversation shows when its last message arrived, who wrote it in a
  group, and whether it came through iMessage or Telegram. One-to-one iMessage
  chats show the contact's photo from your Mac's Contacts when BlueBubbles has
  one, Telegram chats the person's or group's profile photo, and others show
  initials. Press
  **Ctrl+Shift+A** to hide or show the avatars; Visk keeps your choice.
- Use the filters above the conversation list to show **All**, **Unread**, or only
  iMessage or Telegram chats. Questions from the last three days that you have
  not answered appear first under **Needs a reply**. If one needs no answer,
  click **×** on its row or select it and press **Delete** (**Fn+Delete** on a
  Mac keyboard without a forward Delete key). It comes back with a newer message.
- To see when someone names you, press **Ctrl+K**, choose **Mention names** and
  enter your names or nicknames, such as `@nickname`, separated by commas. A
  message that names you, with or without @, is outlined, and its chat gets an
  **@** in the list until you read it.
- Press **Ctrl+K** to search conversations and the messages Visk has loaded, or
  to run a command such as **Mark all as read** or **Split view**.
- Click **Catch up** when you have unread conversations to see the newest
  message in each one. Click a card to open the chat.
- When a message names an upcoming time, such as "kl. 10 imorgon" or
  "Saturday at 5", click **Add to calendar** under it. Visk opens a one-hour
  event in your calendar app. When the newest message asks a question, suggested
  replies appear above the writing field. Click one to put it in the field.
  Visk reads these on your computer and sends nothing anywhere.
- Open a direct conversation and click the gear or press **F2** to set a
  local contact alias in **Settings**. Remove the alias there to restore the
  original name.
- Press **Ctrl+D** in a chat to choose a second conversation. The chats appear
  one above the other, or side by side when the window is wider than 720
  pixels. Click either chat, or press **Ctrl+1** or **Ctrl+2**, to write in it:
  the writing field moves to that chat and names who the message goes to.
  Drag the line between the chats to resize them, which Visk remembers, or
  double-click it to share the space evenly. **Ctrl+Shift+D** swaps the chats.
  Press **Ctrl+D** again to return to the selected conversation.
- Hover over a message and click **↩** to reply. The original appears above the
  writing field until you send the reply or close the quote. In the chat,
  replies show a short quote and who sent it. Reactions sit on the corner of
  the message they belong to, and your latest message shows when it was read.
- Hover over a message and click the copy button beside **↩** to copy its text.
  A check mark shows it was copied.
- Type a standalone smiley such as `:-)`, `;)` or `<3` to turn it into an emoji.
  Press **Ctrl+Z** to keep the original text.
- Click a link to open it in your browser. Click a photo to open it fullscreen,
  choose **100%** for original size, and press **Esc** to return to the chat.
- Videos show a still frame with a play button, and voice messages and other
  audio show as a card. Click one to play it fullscreen: **Space** plays
  and pauses, **←** / **→** skip five seconds, **M** mutes, and **Esc** returns
  to the chat. Visk keeps downloaded media in a private cache folder and
  deletes it when it quits. Videos over 64 MB show their
  name instead of a still frame, and files over 512 MB do not play in Visk.
  On macOS, playback uses the formats supported by the system player.
- Other files show their name, size and type in the chat.

## Tray, menu bar and global shortcut

Closing the window hides Visk while it keeps receiving messages. Use the Visk
icon in the Linux system tray or macOS menu bar to show the window again or
choose **Quit Visk** to exit. On Linux, click a desktop notification to open its
conversation.

On Linux, bind `visk --toggle` to a global shortcut to show or hide Visk. On
Omarchy with Lua bindings, add the following line to `~/.config/hypr/bindings.lua`.

```lua
o.bind("SUPER + SHIFT + V", "Show or hide Visk", "visk --toggle")
```

Use the full path to the binary if `~/.local/bin` is missing from your session's
`PATH`.

On macOS, use this command to show or hide Visk from Terminal or a shortcut.

```sh
"$HOME/Applications/Visk.app/Contents/MacOS/Visk" --toggle
```

## Keyboard shortcuts

On macOS, use **Command (⌘)** for **Ctrl**.

| Key | Action |
| --- | --- |
| ↑ / ↓ | Move through the conversation list |
| Enter | Open the selected conversation or send a message |
| Shift+Enter | Insert a line break |
| Ctrl+K | Search conversations and messages, or run a command |
| Ctrl+F | Find a conversation |
| F2 | Edit the current contact's alias |
| Ctrl+↑ / Ctrl+↓ on Linux, ⌘⌥↑ / ⌘⌥↓ on macOS | Grow or shrink the window |
| Ctrl+D | Open or close the split view |
| Ctrl+1 / Ctrl+2 | Write in the first or second chat of the split view |
| Ctrl+Shift+D | Swap the chats in the split view |
| Ctrl+R | Show or hide message reactions |
| Ctrl+Shift+A | Show or hide avatars, which Visk remembers |
| Ctrl+Shift+R | Reload the current view |
| Ctrl+T | Show or hide message timestamps, which start hidden |
| Esc | Close search, cancel a reply, go back, close the photo viewer or player, or hide Visk |
| Ctrl+W | Hide Visk, or close the photo viewer or player |
| Space | Play or pause in the player |
| ← / → | Skip back or forward five seconds in the player |
| M | Mute or unmute the player |
| Ctrl+Q | Quit Visk |
| F1 or Ctrl+? | Show keyboard shortcuts |

## Development

Run `bin/test` from the repository root to build Visk and run its tests. The Qt
suite uses local BlueBubbles and Telegram fixtures. It runs offscreen on Linux
and opens test windows on macOS to exercise native playback.
