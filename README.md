# decaf - Prevent System Sleep

A lightweight utility to prevent system and display sleep on Linux systems.

## Features

- Prevent idle sleep (`-i`)
- Prevent system suspend/sleep (`-s`)
- Prevent display blanking/sleep (`-d`)
- Auto-detect desktop environment (GNOME, KDE, XFCE, MATE, Cinnamon, etc.)
- Proper GNOME SessionManager support (fixed signature!)
- Run for a specific timeout or indefinitely
- Execute commands while holding inhibitors
- Watch a specific PID

## Building

```bash
cd decaf
make
```

Requirements:
- libdbus-1-dev (or dbus-1-devel on openSUSE)
- libsystemd-dev (or systemd-devel on openSUSE)

## Usage

```bash
# Keep system awake for 60 seconds
./decaf -i -s -d -t 60

# Keep system awake while running a command
./decaf -i -s -d rsync -av /source /dest

# Just prevent display sleep
./decaf -d -t 300

# Keep awake until a specific process exits
./decaf -i -s -w 12345

# Verbose mode to see what's happening
./decaf -v -i -s -d -t 10
```

## How It Works

### System/Idle Sleep Prevention
Uses systemd-logind's `Manager.Inhibit()` interface to acquire inhibitor locks.
These are held via file descriptors and automatically released when the process exits.

### Display Sleep Prevention
Tries multiple DBus services in order of preference:
1. **GNOME/Cinnamon**: `org.gnome.SessionManager` with proper `(susu)` signature
2. **KDE**: `org.freedesktop.PowerManagement.Inhibit`
3. **Generic**: `org.freedesktop.ScreenSaver` interface
4. **XFCE/MATE**: Desktop-specific power managers

Automatically detects your desktop environment and uses the appropriate interface.

## Installation

```bash
sudo make install
```

This installs to `/usr/local/bin/decaf`.

## Changelog

### v1.1 - GNOME Fix
- Fixed GNOME SessionManager signature (now uses correct `(susu)` instead of `(ss)`)
- Display inhibitor now works natively on GNOME desktops
- No more fallback warnings on GNOME!

## License

MIT
