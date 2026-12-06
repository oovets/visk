# Visk

![Visk displaying a sample conversation](share/preview.png)

A compact BlueBubbles client for reading and sending text in existing iMessage
conversations, with clickable links and inline photos. On Hyprland it opens in
the lower-right corner of the active display. It follows Omarchy’s palette, text
size, window rounding and language.

Click a photo to open it fullscreen. Switch to 100% to inspect it at its
original size, and press Esc to return to the conversation.

Open **Visk** from the app launcher. On first launch it can use
`BB_SERVER_URL` and `BB_PASSWORD` or the settings from an existing
`imessage-tui` installation. Enter the server address and password in Visk
to set up a separate connection. Visk stores that password in your keyring.

If the credentials are available only in your terminal, run
`visk --import-environment` once to make them available from the app launcher.

Closing the chat window hides Visk in the system tray while it keeps receiving
messages. Click its tray icon to show it again. A dot in the conversation list
marks unread messages.

Run `visk --toggle` from a global shortcut to show or hide the same instance.
On Omarchy, this can be added to your personal Hyprland bindings.

```lua
o.bind("SUPER + SHIFT + V", "Show or hide Visk", "visk --toggle")
```

| Key | Action |
|---|---|
| Enter | Open the selected conversation or send the message |
| Shift+Enter | Insert a line break |
| Ctrl+K | Find a conversation |
| Ctrl+R | Show or hide message reactions |
| Ctrl+Shift+R | Reload the current view |
| Ctrl+T | Show or hide message timestamps |
| Ctrl+W | Hide Visk |
| Ctrl+Q | Quit Visk |
| Esc | Go back or hide |
| F1 | Show keyboard shortcuts |

## Build and install

On Arch Linux, the dependencies are `base-devel`, `cmake`, `qt6-base`,
`qt6-declarative`, `qt6-wayland`, `qt6-svg`, `layer-shell-qt`, `libyaml`,
`libsecret` and `libsoup3`.

```sh
bin/test
cmake --install build --prefix ~/.local
```
