# jtportal

This repository builds only the `org.freedesktop.impl.portal.desktop.jt`
desktop portal backend and its control tool:

| binary | source entry | purpose |
| --- | --- | --- |
| `jtportal` | `jtportal.c` | impl.portal backend (UI + D-Bus) |
| `jtportalctl` | `jtportalctl.c` | live accent/rainbow/quit control |

All backend code lives in `jtportal.c`; `jtportalctl.c` is separate because it
is a different executable. The D-Bus name and activation file keep their
standard `org.freedesktop.impl.portal.desktop.jt` names. No file-manager
binary or desktop entry is built or installed.

The chooser uses compact list/details views only: there is no toolbar view
button, and the medium/large icon grid is compiled out. Chooser state is kept
in its own `xdg-desktop-portal-jt.conf`. Destructive file-manager actions are
suppressed while a request is open. The process serves requests only: after
the last request is accepted or cancelled it exits, so it never falls back to
a file-manager UI.

## Build

```sh
make
make check          # D-Bus smoke test (needs a Wayland display)
make install        # PREFIX and DESTDIR are honoured
```

## Backend interfaces

* `org.freedesktop.impl.portal.FileChooser` — `OpenFile`, `SaveFile`, `SaveFiles`
  (`directory=true` on `OpenFile` selects a folder).
* `org.freedesktop.impl.portal.OpenURI` — `OpenURI`, `OpenFile`, `OpenDirectory`.
* `org.freedesktop.impl.portal.Screenshot` — uses `grim`, `scrot`, or
  ImageMagick `import` and returns a `file://` URI in Pictures.
* `org.freedesktop.impl.portal.Print` — `PreparePrint` passes through settings;
  `Print` spools the received file with `lp`.
* `org.freedesktop.impl.portal.Settings` — appearance keys from the live
  accent and no-preference defaults.

Requests export `org.freedesktop.impl.portal.Request` at the handle path, emit
`Created`, and hold the D-Bus method reply until the user accepts, cancels, or
the portal calls `Close()`.

The FileChooser backend also uses the options the app supplies: `current_name`,
`current_folder` and `current_file` (for saving over an existing file), plus
`filters`, `current_filter` and `choices`. Filters hide non-matching files in
list/details view and are selectable from the footer **Filter** chip or the
right-click **File filter** menu. The footer **Options** chip and **Options**
submenu expose the app's combo boxes; empty choice arrays are shown as boolean
true/false choices. The selected filter and all choice values are returned in
the response alongside the `uris`.

## Enabling

Install places `jt.portal`, the D-Bus activation file and optional user
systemd unit. The backend short name is `jt` (from `jt.portal`). Select it
with `src/jt-portals.conf.example` as
`~/.config/xdg-desktop-portal/portals.conf` (or a desktop-specific
`jt-portals.conf`). `xdg-desktop-portal` itself still owns
`org.freedesktop.portal.Desktop`.

`jtportalctl` uses its own runtime socket
(`$XDG_RUNTIME_DIR/xdg-desktop-portal-jt-ctl.sock`) and supports `accent`,
`rainbow`, `fonts` and `quit`.
