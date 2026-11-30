# Running the Wayluse daemon persistently

`wayluse daemon` belongs to one user's graphical Wayland session. It is not a system-wide service: it needs the session compositor (`WAYLAND_DISPLAY`), the session runtime directory (`XDG_RUNTIME_DIR`), and usually the session D-Bus/AT-SPI bus. Do not run it as a system systemd service, and do not enable systemd lingering for it.

The recommended setup is a **systemd user service** started as part of the graphical session.

## Non-Nix Linux: `wayluse service`

On non-Nix systems, the CLI can install and manage a systemd user unit:

```sh
wayluse service install     # write and enable ~/.config/systemd/user/wayluse.service
wayluse service start       # start it in the current session
wayluse service status
wayluse service logs        # follows logs; use --no-follow for a one-shot dump
wayluse service restart
wayluse service stop
wayluse service uninstall
```

`install` uses the current `wayluse` binary and writes this unit shape:

```ini
[Unit]
Description=Wayluse session daemon
After=graphical-session-pre.target
PartOf=graphical-session.target

[Service]
Type=simple
ExecStart=/path/to/wayluse daemon -q
Restart=on-failure
RestartSec=1s

[Install]
WantedBy=graphical-session.target
```

Useful install options:

```sh
wayluse service install --print          # print the unit without installing it
wayluse service install --binary /path/to/wayluse
wayluse service install --force          # overwrite an existing unit / bypass the Nix guard
```

The service command manages the default daemon only. For a named daemon (`wayluse daemon -n NAME`), write a separate user unit manually and put `-n NAME` before `-q` in `ExecStart`.

### Graphical-session startup

The unit is wanted by `graphical-session.target`. Desktop components that integrate with systemd start that target automatically. If your compositor does not, start the service from the compositor after importing the session environment:

```sh
systemctl --user import-environment \
  WAYLAND_DISPLAY \
  XDG_RUNTIME_DIR \
  DBUS_SESSION_BUS_ADDRESS \
  PATH
systemctl --user start wayluse.service
```

For niri, for example:

```kdl
spawn-at-startup "sh" "-lc" "systemctl --user import-environment WAYLAND_DISPLAY XDG_RUNTIME_DIR DBUS_SESSION_BUS_ADDRESS PATH && systemctl --user start wayluse.service"
```

For compositor-native systemd integration (for example Home Manager's Sway or Hyprland integration), enable that integration instead; it normally imports the important session variables before reaching the graphical session target.

Verify the result from inside the graphical session:

```sh
wayluse service status
wayluse display
```

### Wayland connection troubleshooting

Both the generated service and a pairing drop-in that runs `wayluse daemon`
inherit the session environment from the user manager. The daemon uses
`-u NAME_OR_PATH` first, then `WAYLAND_DISPLAY` from its startup environment.
With neither set, it checks for a single connectable `wayland-N` socket in
`XDG_RUNTIME_DIR`. Multiple candidates require an explicit selection. The
next `wayluse screen` retries failed connections, including when the socket
appears after the daemon starts.

If screen capture fails, compare the daemon's logged upstream path, the
graphical shell's display, the user manager's environment, and the available
sockets:

```sh
journalctl --user -u wayluse.service -b
printf '%s\n' "$WAYLAND_DISPLAY"
systemctl --user show-environment | grep '^WAYLAND_DISPLAY='
ls -l "$XDG_RUNTIME_DIR"/wayland-*
```

A connection error includes the attempted path and OS error. A message about
screencopy support means the daemon connected but the compositor could not
provide screen capture. If the manager environment changed after the service
started, import it from the graphical session and restart the service to apply it.
To set the upstream explicitly, add `-u NAME_OR_PATH` to the effective
`ExecStart` command and preserve any existing pairing flags. To test a display
without interrupting the running daemon or its browser connection, use a separate
name and control socket:

```sh
wayluse daemon -n wayluse-diagnose -s "$XDG_RUNTIME_DIR/wayluse-diagnose.ctl" -u "$WAYLAND_DISPLAY" -X off
# In another terminal:
wayluse -s "$XDG_RUNTIME_DIR/wayluse-diagnose.ctl" screen /tmp/wayluse-diagnose.png
```

Use `wayluse daemon --no-wayland` for browser-only operation.

## NixOS and Home Manager

`wayluse service install` is intentionally for non-Nix systems. It writes mutable state under `~/.config/systemd/user` and can embed a `/nix/store` path that becomes stale after upgrades or garbage collection. On NixOS or Home Manager, declare the user service instead.

A Home Manager configuration can look like this:

```nix
{ pkgs, inputs, ... }:
let
  # Use the same package you added to home.packages. When your flake passes
  # inputs to Home Manager, the Wayluse package is typically:
  waylusePackage = inputs.wayluse.packages.${pkgs.stdenv.hostPlatform.system}.default;
in
{
  systemd.user.services.wayluse = {
    Unit = {
      Description = "Wayluse session daemon";
      After = [ "graphical-session-pre.target" ];
      PartOf = [ "graphical-session.target" ];
    };

    Service = {
      ExecStart = "${waylusePackage}/bin/wayluse daemon -q";
      Restart = "on-failure";
      RestartSec = "1s";
    };

    Install = {
      WantedBy = [ "graphical-session.target" ];
    };
  };
}
```

If your Home Manager compositor integration uses a compositor-specific target, use that target instead, for example `sway-session.target` or `hyprland-session.target`. Home Manager's Wayland integrations generally import `WAYLAND_DISPLAY` and related variables into systemd before starting graphical services.

A NixOS-wide `systemd.user.services.wayluse` definition is also possible, but it applies the user unit pattern across users. Because Wayluse can observe screens and inject input, prefer per-user Home Manager configuration unless every affected user is explicitly meant to have it.

## Operational notes

- Keep the daemon per graphical session. Do not use `loginctl enable-linger` for it; lingering starts services without a compositor and keeps them alive after logout.
- `Type=simple` is correct because the daemon already runs in the foreground.
- `Restart=on-failure` handles crashes. If the compositor itself is replaced, the daemon must exit nonzero for systemd to restart it against the new session.
- The control socket remains `$XDG_RUNTIME_DIR/wayluse.ctl`, so it is private to the user session rather than a machine-wide endpoint.
- Named daemons can use parallel manually written units; the built-in service command intentionally manages only the default `wayluse.service`.
