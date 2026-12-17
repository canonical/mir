---
myst:
  html_meta:
    description: How to integrate a Mir based compositor with the systemd user session.
---

(exp-systemd-integration)=

# Integrating with Systemd user sessions

On modern Linux systems, an instance of systemd is provided to manage
services in the user session. While in the past it has been possible
to mostly ignore this instance, some system components are starting to
make direct use of systemd. This leads to problems if a compositor
does not properly integrate with the system.

## Session startup process

When a user logs into a graphical session via the display manager, the
display manager will set up a [PAM][PAM] session, and execute the
command from the compositor's `/usr/share/wayland-sessions` desktop
file within that session. When that command exits, the PAM session
will close and the display manager will present its login prompt
again.

One of the modules in the PAM session is
[pam_systemd][pam_systemd]. Among other things, this will organise for
a user instance of systemd to be launched if one is not already
running. (as might be the case if the user has another login session
active).

The user instance of systemd will start the `default.target`, which is
enough to have it set up the D-Bus session bus and manage session
services, but is not enough for services like xdg-desktop-portal that
will only run if `graphical-session.target` has been
started. Organising for this target to be started involves some
additional work from the compositor.

## Systemd graphical session targets

Systemd provides some [standard targets][systemd.special] as
integration points where services can hook into the startup
process. These include two related to graphical user sessions:

- `graphical-session-pre.target`: for services that should run before
  the compositor is available. This might be to set up sockets or
  environment variables that should be visible for everything starting
  at a later phase.
- `graphical-session.target`: for services that should run after the
  compositor is available.

For proper integration, we want the following to occur:

1. `graphical-session-pre.target` and `graphical-session.target` to be
   started on login, with the compositor started in between.
1. Everything started after the compositor should see the environment
   variables necessary to talk to the compositor
   (i.e. `WAYLAND_DISPLAY` and `DISPLAY`).
1. The targets and compositor should all stop together.
1. The PAM session should remain active until the compositor stops.
1. The configuration should not interfere with any other desktop
   session that might be installed on the system.

To complicate matters, these standard targets can not be started
directly: they can only be started as a dependency of some other
target or service.

Instead, it is necessary to define a new target representing the
compositor's user session, along with a unit to run the compositor
itself.

## Compositor systemd units

The compositor should provide at least the following units:

1. A `$compositor-session.target` target to represent the graphical
   session.
1. A `$compositor.service` unit that runs the compositor itself.
1. A `$compositor-session-shutdown.target` target to help shut down
   the session.

The session target should bind to the generic
`graphical-session.target`, start the compositor, and ensure the
target is torn down on failure:

```
# $compositor-session.target
[Unit]
...
BindsTo=graphical-session.target
Before=graphical-session.target

# Start the compositor, and ensure the target is stopped if the
# compositor exits.
BindsTo=$compositor.service
After=$compositor.service

# Clean up on failure
OnFailure=$compositor-session-shutdown.target
OnFailureMode=replace-irreversibly
CollectMode=inactive-or-failed
```

The compositor unit should ensure that it starts before the session
target, and is stopped when the session stops, and ensure the generic
`graphical-session-pre.target` is sequenced before it:

```
# $compositor.service
[Unit]
...
# Stop the compositor if the session target stops
PartOf=$compositor-session.target
Before=$compositor-session.target

# Ensure graphical-session-pre.target has started
BindsTo=graphical-session-pre.target
After=graphical-session-pre.target
```

It should also update the environment so other services can
communicate with it. This can be done by including the
{class}`miral::SystemdIntegration` component in the compositor and
starting it with the `--systemd=1` argument:

```
# $compositor.service
[Service]
Type=notify
ExecStart=$compositor --systemd=1
# Clean up systemd environment on exit
ExecStopPost=-systemctl --user unset-environment WAYLAND_DISPLAY DISPLAY
```

This will make the compositor's display sockets available in the
Systemd environment, and ensure the service is not ready until
services can connect.

Finally, it should ensure that the session is stopped if the
compositor crashes:

```
# $compositor.service
[Unit]
...
OnFailure=$compositor-session-shutdown.target
OnFailureJobMode=replace-irreversibly
CollectMode=inactive-or-failed
```

The shutdown target's job is to make sure the main session target is
no longer running. So it will need something like this:

```
# $compositor-session-shutdown.target
[Unit]
...
# Make sure the generic graphical-session targets have stopped
Conflicts=graphical-session.target graphical-session-pre.target
After=graphical-session.target graphical-session-pre.target

# Make sure the compositor specific session target has stopped
Conflicts=$compositor-session.target
After=$compositor-session.target

# Don't hang around afterwards
StopWhenUnneeded=true
```

## Compositor session startup script

The compositor will still need to provide a command to execute in its
`/usr/share/wayland-sessions` desktop file. But this script should be
relatively simple now: transfer the environment configured by the PAM
session to systemd, start the session target, and then wait for the
target to stop.

Below is a simple version that implements the above:

```
#!/bin/sh

# Used by other components to identify the desktop session
export XDG_CURRENT_DESKTOP=compositor_name

# Transfer the environment to systemd
systemctl --user import-environment

# Start the session target and wait for it to stop
exec systemctl --user start --wait $compositor-session.target
```

To quit the desktop session, ask systemd to start the
`$compositor-session-shutdown.target` target, which will tear
everything else down and cause the startup script to complete.

## Putting it all together

We can put this all together using the demo `miral-shell` compositor.

First we have the main session target
`/lib/systemd/user/miral-session.target`:

```
# miral-session.target
[Unit]
Description=miral session

BindsTo=graphical-session.target
Before=graphical-session.target

BindsTo=miral-shell.service
After=miral-shell.service

OnFailure=miral-session-shutdown.target
OnFailureMode=replace-irreversibly
CollectMode=inactive-or-failed
```

And the `/lib/systemd/user/miral-session-shutdown.target` for session
cleanup:

```
# miral-session-shutdown.target
[Unit]
Description=shutdown miral-session

Conflicts=graphical-session.target graphical-session-pre.target
After=graphical-session.target graphical-session-pre.target

Conflicts=miral-session.target
After=miral-session.target

StopWhenUnneeded=true
```

And a `/lib/systemd/user/miral-shell.service` unit to run the
compositor:

```
# miral-shell.service
[Unit]
Description=miral-shell Wayland compositor
PartOf=miral-session.target
Before=miral-session.target

BindsTo=graphical-session-pre.target
After=graphical-session-pre.target

OnFailure=miral-session-shutdown.target
OnFailureMode=replace-irreversibly
CollectMode=inactive-or-failed

[Service]
Slice=session.slice
Type=notify
Environment=MIR_SERVER_ENABLE_X11=1
ExecStart=miral-shell --systemd=1
ExecStopPost=-systemctl --user unset-environment WAYLAND_DISPLAY DISPLAY
```

Finally we have our `/usr/share/wayland-sessions/miral-session.desktop`
file defining the session:

```
# miral-session.desktop
[Desktop Entry]
Name=Miral
Comment=This session logs you into Miral
Exec=miral-session
Type=Application
DesktopNames=miral;mir
```

And a launch script `/usr/bin/miral-session` shell script in the path
to start the session:

```sh
#!/bin/sh

export XDG_CURRENT_DESKTOP=miral
systemctl --user import-environment
exec systemctl --user start --wait miral-session.target
```

With these files in place, it should be possible to start the session
from a display manager like GDM. The session can be ended by either
quitting the compositor or manually starting the
`miral-session-shutdown.target` systemd unit.


## Adding other desktop components

Now that we have a systemd target representing the compositor's
session, we have a convenient way to start other components of desktop
session such as docks and session services: simply run then as their
own systemd units.

The unit for a basic service might look like this:

```
[Unit]
Description=...
# Tie service's lifetime to the generic graphical-session target.
# This is useful if the service is used by multiple desktop
# session targets.
PartOf=graphical-session.target
After=graphical-session.target

[Service]
Slice=session.slice
ExecStart=...

[Install]
# When enabled, the service will start with the compositor's
# session target. The service could be enabled for multiple
# desktop sessions here, or it could be added via Wants=
# directives in the session target itself.
WantedBy=$compositor-session.target
```

By running desktop components and services as systemd units, we can
take advantage of systemd's service supervision. For example, services
can be configured to restart on failure to improve resilience.


[PAM]: https://github.com/linux-pam/linux-pam
[pam_systemd]: https://www.freedesktop.org/software/systemd/man/latest/pam_systemd.html
[systemd.special]: https://www.freedesktop.org/software/systemd/man/latest/systemd.special.html
