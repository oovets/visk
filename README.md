# Visk

![Visk displaying a sample conversation](share/preview.png)

A compact BlueBubbles client for reading and sending text in existing iMessage
conversations. On Hyprland it opens in the lower-right corner of the active
display. It follows Omarchy’s palette, text size, window rounding and language.

Open **Visk** from the app launcher. On first launch it can use
`BB_SERVER_URL` and `BB_PASSWORD` or the settings from an existing
`imessage-tui` installation. Enter the server address and password in Visk
to set up a separate connection. Visk stores that password in your keyring.

If the credentials are available only in your terminal, run
`visk --import-environment` once to make them available from the app launcher.

| Key | Action |
|---|---|
| Enter | Open the selected conversation or send the message |
| Shift+Enter | Insert a line break |
| Ctrl+K | Find a conversation |
| Ctrl+R | Reload the current view |
| Esc | Go back or close |
| F1 | Show keyboard shortcuts |

## Build and install

On Arch Linux, the dependencies are `base-devel`, `cmake`, `qt6-base`,
`qt6-declarative`, `qt6-wayland`, `qt6-svg`, `layer-shell-qt`, `libyaml`,
`libsecret` and `libsoup3`.

```sh
bin/test
cmake --install build --prefix ~/.local
```
