#!/usr/bin/env python3
"""Compact GTK4 now-playing card driven by MPRIS over D-Bus.

The widget is a normal Wayland client and never plays audio. It reads the
current player, follows PropertiesChanged for immediate updates, and polls at
1 Hz for position progress and recovery when players appear or disappear.
"""

from __future__ import annotations

import argparse
import atexit
import hashlib
import json
import math
import os
import signal
import sys
import tempfile
import threading
import time
import urllib.error
import urllib.parse
import urllib.request
from pathlib import Path

# The card uses its own CSS and does not need desktop settings. Asking the
# portal on startup can add seconds when the portal/theme is cold or broken.
os.environ.setdefault("GTK_USE_PORTAL", "0")

import gi

gi.require_version("Gdk", "4.0")
gi.require_version("Gtk", "4.0")
gi.require_version("Pango", "1.0")

import dbus
from dbus.mainloop.glib import DBusGMainLoop
from gi.repository import Gdk, Gio, GLib, Gtk, Pango

APP_ID = "org.ultrabolic.SpotifyWidget"
DEFAULT_WIDTH = 320
DEFAULT_HEIGHT = 200
MIN_WIDTH = 260
MIN_HEIGHT = 170
POLL_MS = 1000
MPRIS_PREFIX = "org.mpris.MediaPlayer2."
SPOTIFY_NAME = "org.mpris.MediaPlayer2.spotify"
MPRIS_PATH = "/org/mpris/MediaPlayer2"
PLAYER_IFACE = "org.mpris.MediaPlayer2.Player"
ROOT_IFACE = "org.mpris.MediaPlayer2"
PROPS_IFACE = "org.freedesktop.DBus.Properties"
ASSETS = Path(__file__).resolve().parent / "assets"
PLACEHOLDER = ASSETS / "placeholder.png"
ICON_PLAY = ASSETS / "play.png"
ICON_PAUSE = ASSETS / "pause.png"
ICON_PREV = ASSETS / "prev.png"
ICON_NEXT = ASSETS / "next.png"
ARTWORK_LIMIT = 8 * 1024 * 1024

CSS = """
window.spotify-card {
    background-color: #101411;
    color: #e9eee9;
    border-radius: 14px;
}
.mpris-header {
    margin-bottom: 1px;
}
.status-dot {
    font-size: 9px;
}
.status-text {
    font-size: 10px;
    font-weight: 700;
    letter-spacing: 1px;
}
.identity {
    font-size: 9px;
    color: #6f7a70;
    font-weight: 700;
    letter-spacing: 1px;
}
.art-frame {
    background-color: #1a201b;
    border-radius: 8px;
}
.track-title {
    font-size: 16px;
    font-weight: 700;
    color: #f2f6f2;
}
.track-artist {
    font-size: 12px;
    color: #b6c2b7;
}
.track-album {
    font-size: 10px;
    color: #7e8b80;
}
.track-time {
    font-family: monospace;
    font-size: 9px;
    color: #7e8b80;
}
progressbar.track-progress trough {
    min-height: 3px;
    border-radius: 2px;
    background-color: #29312a;
}
progressbar.track-progress progress {
    min-height: 3px;
    border-radius: 2px;
    background-color: #1db954;
}
button.media-button {
    background: transparent;
    border: none;
    box-shadow: none;
    min-width: 30px;
    min-height: 30px;
    padding: 5px;
    border-radius: 15px;
}
button.media-button:hover {
    background-color: #232b24;
}
button.media-button:active {
    background-color: #2c352d;
}
button.media-button:disabled {
    opacity: 0.3;
}
button.play-button {
    min-width: 36px;
    min-height: 36px;
    border-radius: 18px;
    background-color: #1db954;
}
button.play-button:hover {
    background-color: #25d366;
}
button.play-button:active {
    background-color: #19a94b;
}
button.play-button:disabled {
    background-color: #2d3a2f;
}
.dot-playing { color: #1db954; }
.dot-paused { color: #fbbf24; }
.dot-stopped { color: #8a948b; }
.dot-offline { color: #6f7a70; }
.status-playing { color: #46d47c; }
.status-paused { color: #fbbf24; }
.status-stopped { color: #8a948b; }
.status-offline { color: #7c877d; }
"""

STATUS_CLASSES = (
    "status-playing",
    "status-paused",
    "status-stopped",
    "status-offline",
)
DOT_CLASSES = ("dot-playing", "dot-paused", "dot-stopped", "dot-offline")


def cache_root():
    base = os.environ.get("XDG_CACHE_HOME") or os.path.join(
        os.path.expanduser("~"), ".cache"
    )
    return Path(base) / "ultrabolic" / "widgets"


def format_time(seconds):
    if seconds is None or not math.isfinite(seconds):
        return "--:--"
    total = max(0, int(seconds))
    hours, remainder = divmod(total, 3600)
    minutes, secs = divmod(remainder, 60)
    if hours:
        return f"{hours}:{minutes:02d}:{secs:02d}"
    return f"{minutes}:{secs:02d}"


def _clean_text(value):
    if value is None:
        return ""
    if isinstance(value, (str, bytes)):
        return str(value)
    return str(value)


def parse_metadata(raw):
    metadata = {
        "title": "",
        "artist": "",
        "album": "",
        "art_url": None,
        "duration": None,
        "track_id": None,
    }
    if not isinstance(raw, dict):
        return metadata

    metadata["title"] = _clean_text(raw.get("xesam:title")).strip()
    metadata["album"] = _clean_text(raw.get("xesam:album")).strip()

    artists = raw.get("xesam:artist")
    if isinstance(artists, (list, tuple)):
        metadata["artist"] = ", ".join(
            text for text in (_clean_text(value).strip() for value in artists) if text
        )
    else:
        metadata["artist"] = _clean_text(artists).strip()

    art_url = _clean_text(raw.get("mpris:artUrl")).strip()
    metadata["art_url"] = art_url or None

    track_id = raw.get("mpris:trackid")
    if track_id is not None:
        metadata["track_id"] = _clean_text(track_id)

    length = raw.get("mpris:length")
    try:
        duration = float(length) / 1_000_000.0
    except (TypeError, ValueError):
        duration = None
    if duration is not None and math.isfinite(duration) and duration > 0:
        metadata["duration"] = duration
    return metadata


def offline_snapshot(connected, error=None):
    if connected:
        title = "Spotify is not running"
        artist = "Start Spotify to see what's playing"
    else:
        title = "MPRIS unavailable"
        artist = "No D-Bus session bus"
    return {
        "connected": connected,
        "available": False,
        "player": None,
        "identity": "",
        "status": "offline",
        "status_text": "NOT RUNNING",
        "title": title,
        "artist": artist,
        "album": "",
        "art_url": None,
        "position": 0.0,
        "duration": None,
        "can_previous": False,
        "can_next": False,
        "can_play_pause": False,
        "track_id": None,
        "error": error,
    }


def artwork_cache_path(url, cache_dir=None):
    directory = Path(cache_dir) if cache_dir else cache_root()
    digest = hashlib.sha256(url.encode("utf-8")).hexdigest()
    extension = os.path.splitext(urllib.parse.urlparse(url).path)[1].lower()
    if extension not in (".jpg", ".jpeg", ".png", ".webp", ".gif", ".bmp", ".avif"):
        extension = ".img"
    return directory / f"art-{digest}{extension}"


def resolve_artwork(url, cache_dir=None):
    """Turn an MPRIS art URL into a local path, caching HTTP downloads."""
    if not url:
        return None
    try:
        parsed = urllib.parse.urlparse(url)
    except ValueError:
        return None

    if parsed.scheme == "file":
        path = urllib.request.url2pathname(urllib.parse.unquote(parsed.path))
        if parsed.netloc and parsed.netloc not in ("", "localhost"):
            path = f"//{parsed.netloc}{path}"
        return path if os.path.isfile(path) else None

    if parsed.scheme not in ("http", "https"):
        return None

    cached = artwork_cache_path(url, cache_dir)
    try:
        if cached.is_file() and cached.stat().st_size > 0:
            return str(cached)
    except OSError:
        pass

    temporary = None
    try:
        cached.parent.mkdir(parents=True, exist_ok=True)
        request = urllib.request.Request(
            url, headers={"User-Agent": "ultrabolic-widget/0.1"}
        )
        with urllib.request.urlopen(request, timeout=8) as response:
            data = response.read(ARTWORK_LIMIT + 1)
        if not data or len(data) > ARTWORK_LIMIT:
            return None
        temporary = f"{cached}.{os.getpid()}.{threading.get_ident()}.tmp"
        with open(temporary, "wb") as handle:
            handle.write(data)
        os.replace(temporary, cached)
        return str(cached)
    except (OSError, ValueError, urllib.error.URLError):
        if temporary is not None:
            try:
                os.unlink(temporary)
            except OSError:
                pass
        return None


class MPRISSource:
    def __init__(self, on_change=None):
        self.bus = None
        self.player_name = None
        self.identity = ""
        self.on_change = on_change
        self._proxy = None
        self._props = None
        self._player = None
        self._queued = False
        self._error = None
        self._connect()

    def _connect(self):
        try:
            DBusGMainLoop(set_as_default=True)
        except Exception:
            pass
        try:
            self.bus = dbus.SessionBus()
        except Exception as exc:
            self.bus = None
            self._error = str(exc)
            return
        try:
            self.bus.add_signal_receiver(
                self._on_properties_changed,
                signal_name="PropertiesChanged",
                dbus_interface=PROPS_IFACE,
                path=MPRIS_PATH,
            )
            self.bus.add_signal_receiver(
                self._on_name_owner_changed,
                signal_name="NameOwnerChanged",
                dbus_interface="org.freedesktop.DBus",
                path="/org/freedesktop/DBus",
            )
            self.bus.add_signal_receiver(
                self._on_seeked,
                signal_name="Seeked",
                dbus_interface=PLAYER_IFACE,
                path=MPRIS_PATH,
            )
        except Exception as exc:
            self._error = str(exc)

    def _schedule_change(self):
        if self._queued:
            return
        self._queued = True
        GLib.idle_add(self._run_change)

    def _run_change(self):
        self._queued = False
        if self.on_change is not None:
            self.on_change()
        return False

    def _on_properties_changed(self, interface, _changed, _invalidated):
        if interface in (PLAYER_IFACE, ROOT_IFACE):
            self._schedule_change()

    def _on_name_owner_changed(self, name, _old_owner, _new_owner):
        if name.startswith(MPRIS_PREFIX):
            self._schedule_change()

    def _on_seeked(self, _position):
        self._schedule_change()

    def _clear_player(self):
        self.player_name = None
        self.identity = ""
        self._proxy = None
        self._props = None
        self._player = None

    def _candidates(self):
        if self.bus is None:
            return []
        try:
            names = [str(name) for name in self.bus.list_names()]
        except Exception as exc:
            self._error = str(exc)
            return []
        players = [name for name in names if name.startswith(MPRIS_PREFIX)]
        players.sort(
            key=lambda name: (0 if name.startswith(SPOTIFY_NAME) else 1, name)
        )
        return players

    def _select_player(self):
        for name in self._candidates():
            try:
                proxy = self.bus.get_object(name, MPRIS_PATH)
                properties = dbus.Interface(proxy, PROPS_IFACE)
                player = dbus.Interface(proxy, PLAYER_IFACE)
                all_properties = properties.GetAll(PLAYER_IFACE, timeout=0.75)
                try:
                    identity = str(
                        properties.Get(ROOT_IFACE, "Identity", timeout=0.5)
                    )
                except Exception:
                    identity = name[len(MPRIS_PREFIX):]
            except Exception as exc:
                self._error = str(exc)
                continue
            self.player_name = name
            self.identity = identity.strip() or name[len(MPRIS_PREFIX):]
            self._proxy = proxy
            self._props = properties
            self._player = player
            self._error = None
            return all_properties
        return None

    def _position_from(self, properties):
        value = properties.get("Position")
        if value is None and self._props is not None:
            try:
                value = self._props.Get(PLAYER_IFACE, "Position", timeout=0.5)
            except Exception:
                value = 0
        try:
            position = float(value) / 1_000_000.0
        except (TypeError, ValueError):
            position = 0.0
        if not math.isfinite(position) or position < 0:
            position = 0.0
        return position

    def _snapshot_from(self, properties):
        metadata = parse_metadata(properties.get("Metadata") or {})
        status_raw = _clean_text(properties.get("PlaybackStatus", "Stopped")).lower()
        if status_raw not in ("playing", "paused", "stopped"):
            status_raw = "stopped"
        status_text = {
            "playing": "PLAYING",
            "paused": "PAUSED",
            "stopped": "STOPPED",
        }[status_raw]

        duration = metadata["duration"]
        position = self._position_from(properties)
        if duration is not None:
            position = min(position, duration)

        can_play = bool(properties.get("CanPlay", False))
        can_pause = bool(properties.get("CanPause", False))
        can_play_pause = can_pause if status_raw == "playing" else can_play

        title = metadata["title"]
        artist = metadata["artist"]
        album = metadata["album"]
        if not title:
            title = "Nothing playing"
            artist = "Spotify is open but idle"
            album = ""

        return {
            "connected": True,
            "available": True,
            "player": self.player_name,
            "identity": self.identity,
            "status": status_raw,
            "status_text": status_text,
            "title": title,
            "artist": artist,
            "album": album,
            "art_url": metadata["art_url"],
            "position": position,
            "duration": duration,
            "can_previous": bool(properties.get("CanGoPrevious", False)),
            "can_next": bool(properties.get("CanGoNext", False)),
            "can_play_pause": can_play_pause,
            "track_id": metadata["track_id"],
            "error": None,
        }

    def refresh(self):
        if self.bus is None:
            return offline_snapshot(False, self._error)

        candidates = self._candidates()
        if self.player_name is not None:
            if candidates and (
                self.player_name not in candidates
                or candidates[0] != self.player_name
            ):
                self._clear_player()

        if self.player_name is not None:
            try:
                properties = self._props.GetAll(PLAYER_IFACE, timeout=0.75)
                return self._snapshot_from(properties)
            except Exception as exc:
                self._error = str(exc)
                self._clear_player()

        properties = self._select_player()
        if properties is not None:
            try:
                return self._snapshot_from(properties)
            except Exception as exc:
                self._error = str(exc)
                self._clear_player()
        return offline_snapshot(True, self._error)

    def _invoke(self, method):
        if self._player is None:
            return False
        try:
            getattr(self._player, method)(timeout=1.0)
            self._error = None
            return True
        except Exception as exc:
            self._error = str(exc)
            return False

    def previous(self):
        return self._invoke("Previous")

    def next(self):
        return self._invoke("Next")

    def play_pause(self):
        return self._invoke("PlayPause")


DEMO_TRACKS = (
    {
        "title": "Midnight Circuit",
        "artist": "The Placeholders",
        "album": "Demo Signals",
        "duration": 214.0,
    },
    {
        "title": "Low Orbit",
        "artist": "Signal Garden",
        "album": "Stash Sessions",
        "duration": 187.0,
    },
    {
        "title": "Paper Satellites",
        "artist": "Neon Field",
        "album": "Field Notes",
        "duration": 242.0,
    },
)

DEMO_PALETTES = (
    ((34, 116, 79), (9, 22, 18)),
    ((92, 57, 145), (20, 14, 34)),
    ((150, 78, 40), (32, 18, 12)),
)


def generate_demo_art(directory, index):
    path = os.path.join(directory, f"demo-art-{index}.png")
    try:
        import cairo
    except Exception:
        return str(PLACEHOLDER)

    light, dark = DEMO_PALETTES[index % len(DEMO_PALETTES)]
    surface = cairo.ImageSurface(cairo.FORMAT_RGB24, 320, 320)
    context = cairo.Context(surface)
    gradient = cairo.LinearGradient(0, 0, 320, 320)
    gradient.add_color_stop_rgb(0, *(channel / 255 for channel in light))
    gradient.add_color_stop_rgb(1, *(channel / 255 for channel in dark))
    context.set_source(gradient)
    context.paint()

    context.set_line_width(1.5)
    for radius in range(46, 150, 18):
        context.set_source_rgba(1, 1, 1, 0.10)
        context.arc(160, 160, radius, 0, math.pi * 2)
        context.stroke()

    context.set_source_rgba(1, 1, 1, 0.93)
    context.rectangle(178, 82, 13, 132)
    context.fill()
    context.arc(154, 213, 28, 0, math.pi * 2)
    context.fill()
    context.move_to(178, 82)
    context.curve_to(214, 92, 236, 108, 232, 132)
    context.curve_to(222, 116, 204, 104, 178, 100)
    context.close_path()
    context.fill()

    try:
        surface.write_to_png(path)
    except Exception:
        return str(PLACEHOLDER)
    return path


class DemoSource:
    def __init__(self):
        self.directory = tempfile.mkdtemp(prefix="ultrabolic-spotify-demo-")
        self.art = [
            generate_demo_art(self.directory, index)
            for index in range(len(DEMO_TRACKS))
        ]
        self.index = 0
        self.position = 47.0
        self.playing = True
        self.last = time.monotonic()
        atexit.register(self.cleanup)

    def _advance(self):
        now = time.monotonic()
        if not self.playing:
            self.last = now
            return
        self.position += now - self.last
        self.last = now
        while True:
            duration = DEMO_TRACKS[self.index]["duration"]
            if self.position < duration:
                break
            self.position -= duration
            self.index = (self.index + 1) % len(DEMO_TRACKS)

    def refresh(self):
        self._advance()
        track = DEMO_TRACKS[self.index]
        return {
            "connected": True,
            "available": True,
            "player": "demo",
            "identity": "Spotify demo",
            "status": "playing" if self.playing else "paused",
            "status_text": "PLAYING" if self.playing else "PAUSED",
            "title": track["title"],
            "artist": track["artist"],
            "album": track["album"],
            "art_url": Path(self.art[self.index]).as_uri(),
            "position": min(self.position, track["duration"]),
            "duration": track["duration"],
            "can_previous": True,
            "can_next": True,
            "can_play_pause": True,
            "track_id": f"demo:{self.index}",
            "error": None,
        }

    def play_pause(self):
        self._advance()
        self.playing = not self.playing
        self.last = time.monotonic()
        return True

    def next(self):
        self._advance()
        self.index = (self.index + 1) % len(DEMO_TRACKS)
        self.position = 0.0
        self.last = time.monotonic()
        return True

    def previous(self):
        self._advance()
        if self.position > 3.0:
            self.position = 0.0
        else:
            self.index = (self.index - 1) % len(DEMO_TRACKS)
            self.position = 0.0
        self.last = time.monotonic()
        return True

    def cleanup(self):
        if getattr(self, "_cleaned", False):
            return
        self._cleaned = True
        for path in self.art:
            if path.startswith(self.directory):
                try:
                    os.unlink(path)
                except OSError:
                    pass
        try:
            os.rmdir(self.directory)
        except OSError:
            pass


def _replace_class(widget, candidates, chosen):
    for name in candidates:
        widget.remove_css_class(name)
    widget.add_css_class(chosen)


class SpotifyWindow(Gtk.ApplicationWindow):
    def __init__(self, app, source):
        super().__init__(application=app, title="Ultrabolic Spotify")
        self.source = source
        self.set_default_size(DEFAULT_WIDTH, DEFAULT_HEIGHT)
        # Request the card size for the first frame; some compositors map a new
        # toplevel at its minimum size. The map handler relaxes the minimum so
        # the slot can still be resized after it is placed.
        self.set_size_request(DEFAULT_WIDTH, DEFAULT_HEIGHT)
        self.set_resizable(True)
        self.set_decorated(False)
        self.add_css_class("spotify-card")
        self.connect("map", self._on_map)
        self.cache_dir = cache_root()
        self._art_url = None
        self._art_path = None
        self._build_ui()
        self._show_art(PLACEHOLDER)
        self._refresh()

        key = Gtk.EventControllerKey()
        key.connect("key-pressed", self._on_key)
        self.add_controller(key)
        GLib.timeout_add(POLL_MS, self._tick)

    def _build_ui(self):
        root = Gtk.Box(orientation=Gtk.Orientation.VERTICAL, spacing=6)
        root.set_margin_top(12)
        root.set_margin_bottom(12)
        root.set_margin_start(14)
        root.set_margin_end(14)
        self.set_child(root)

        header = Gtk.Box(orientation=Gtk.Orientation.HORIZONTAL, spacing=6)
        header.add_css_class("mpris-header")
        self.status_dot = Gtk.Label(label="●")
        self.status_dot.add_css_class("status-dot")
        self.status_dot.set_valign(Gtk.Align.CENTER)
        self.status_text = Gtk.Label(label="NOT RUNNING")
        self.status_text.add_css_class("status-text")
        self.status_text.set_xalign(0.0)
        self.identity = Gtk.Label(label="SPOTIFY")
        self.identity.add_css_class("identity")
        self.identity.set_xalign(1.0)
        self.identity.set_hexpand(True)
        self.identity.set_ellipsize(Pango.EllipsizeMode.END)
        self.identity.set_single_line_mode(True)
        header.append(self.status_dot)
        header.append(self.status_text)
        header.append(self.identity)
        root.append(header)

        body = Gtk.Box(orientation=Gtk.Orientation.HORIZONTAL, spacing=12)
        body.set_vexpand(True)
        art_frame = Gtk.Box()
        art_frame.add_css_class("art-frame")
        art_frame.set_size_request(76, 76)
        art_frame.set_valign(Gtk.Align.CENTER)
        self.art = Gtk.Picture()
        self.art.set_size_request(76, 76)
        self.art.set_can_shrink(True)
        self.art.set_content_fit(Gtk.ContentFit.COVER)
        art_frame.append(self.art)
        body.append(art_frame)

        info = Gtk.Box(orientation=Gtk.Orientation.VERTICAL, spacing=2)
        info.set_valign(Gtk.Align.CENTER)
        info.set_hexpand(True)
        self.title = Gtk.Label(label="Spotify is not running")
        self.title.add_css_class("track-title")
        self.title.set_xalign(0.0)
        self.title.set_hexpand(True)
        self.title.set_ellipsize(Pango.EllipsizeMode.END)
        self.title.set_single_line_mode(True)
        self.title.set_max_width_chars(24)
        self.artist = Gtk.Label(label=" ")
        self.artist.add_css_class("track-artist")
        self.artist.set_xalign(0.0)
        self.artist.set_hexpand(True)
        self.artist.set_ellipsize(Pango.EllipsizeMode.END)
        self.artist.set_single_line_mode(True)
        self.artist.set_max_width_chars(28)
        self.album = Gtk.Label(label=" ")
        self.album.add_css_class("track-album")
        self.album.set_xalign(0.0)
        self.album.set_hexpand(True)
        self.album.set_ellipsize(Pango.EllipsizeMode.END)
        self.album.set_single_line_mode(True)
        self.album.set_max_width_chars(30)
        info.append(self.title)
        info.append(self.artist)
        info.append(self.album)
        body.append(info)
        root.append(body)

        progress_area = Gtk.Box(orientation=Gtk.Orientation.VERTICAL, spacing=3)
        self.progress = Gtk.ProgressBar()
        self.progress.add_css_class("track-progress")
        self.progress.set_show_text(False)
        times = Gtk.Box(orientation=Gtk.Orientation.HORIZONTAL, spacing=6)
        self.elapsed = Gtk.Label(label="0:00")
        self.elapsed.add_css_class("track-time")
        self.elapsed.set_xalign(0.0)
        self.total = Gtk.Label(label="--:--")
        self.total.add_css_class("track-time")
        self.total.set_xalign(1.0)
        self.total.set_hexpand(True)
        times.append(self.elapsed)
        times.append(self.total)
        progress_area.append(self.progress)
        progress_area.append(times)
        root.append(progress_area)

        controls = Gtk.Box(orientation=Gtk.Orientation.HORIZONTAL, spacing=10)
        controls.set_halign(Gtk.Align.CENTER)
        self.previous_button = self._button(ICON_PREV, "Previous", "media-button")
        self.play_button = self._button(ICON_PLAY, "Play", "media-button play-button")
        self.next_button = self._button(ICON_NEXT, "Next", "media-button")
        self.previous_button.connect("clicked", self._on_previous)
        self.play_button.connect("clicked", self._on_play_pause)
        self.next_button.connect("clicked", self._on_next)
        controls.append(self.previous_button)
        controls.append(self.play_button)
        controls.append(self.next_button)
        root.append(controls)

    def _button(self, icon_path, tooltip, css_class):
        image = Gtk.Image.new_from_file(str(icon_path))
        image.set_pixel_size(18)
        button = Gtk.Button()
        button.set_child(image)
        button.set_tooltip_text(tooltip)
        for name in css_class.split():
            button.add_css_class(name)
        return button

    def _on_map(self, _widget):
        GLib.timeout_add(250, self._relax_minimum_size)
        return False

    def _relax_minimum_size(self):
        self.set_size_request(MIN_WIDTH, MIN_HEIGHT)
        return False

    def _on_key(self, _controller, keyval, _keycode, _state):
        if keyval == Gdk.KEY_Escape:
            self.close()
            return True
        return False

    def _tick(self):
        self._refresh()
        return True

    def _refresh(self):
        self._apply(self.source.refresh())

    def _on_previous(self, _button):
        self.source.previous()
        self._refresh()

    def _on_play_pause(self, _button):
        self.source.play_pause()
        self._refresh()

    def _on_next(self, _button):
        self.source.next()
        self._refresh()

    def _apply(self, snapshot):
        status = snapshot["status"]
        self.status_text.set_text(snapshot["status_text"])
        self.status_dot.set_text("●")
        _replace_class(self.status_text, STATUS_CLASSES, f"status-{status}")
        _replace_class(self.status_dot, DOT_CLASSES, f"dot-{status}")
        identity = snapshot["identity"] if snapshot["available"] else "MPRIS"
        self.identity.set_text((identity or "SPOTIFY").upper())

        self.title.set_text(snapshot["title"] or "Nothing playing")
        self.artist.set_text(snapshot["artist"] or " ")
        self.album.set_text(snapshot["album"] or " ")
        self.title.set_tooltip_text(snapshot["title"] or None)
        self.artist.set_tooltip_text(snapshot["artist"] or None)
        self.album.set_tooltip_text(snapshot["album"] or None)

        duration = snapshot["duration"]
        position = snapshot["position"]
        if duration and duration > 0:
            self.progress.set_fraction(min(1.0, max(0.0, position / duration)))
        else:
            self.progress.set_fraction(0.0)
        self.elapsed.set_text(format_time(position))
        self.total.set_text(format_time(duration))

        self.previous_button.set_sensitive(bool(snapshot["can_previous"]))
        self.next_button.set_sensitive(bool(snapshot["can_next"]))
        self.play_button.set_sensitive(bool(snapshot["can_play_pause"]))
        if status == "playing":
            self._set_button_icon(self.play_button, ICON_PAUSE)
            self.play_button.set_tooltip_text("Pause")
        else:
            self._set_button_icon(self.play_button, ICON_PLAY)
            self.play_button.set_tooltip_text("Play")

        art_url = snapshot["art_url"]
        if art_url != self._art_url:
            self._set_art(art_url)

    def _set_button_icon(self, button, path):
        current = getattr(button, "_ultrabolic_icon", None)
        if current == path:
            return
        image = Gtk.Image.new_from_file(str(path))
        image.set_pixel_size(18)
        button.set_child(image)
        button._ultrabolic_icon = path

    def _set_art(self, url):
        self._art_url = url
        self._show_art(PLACEHOLDER)
        if not url:
            return
        thread = threading.Thread(
            target=self._load_art, args=(url,), daemon=True
        )
        thread.start()

    def _load_art(self, url):
        path = resolve_artwork(url, self.cache_dir)
        GLib.idle_add(self._art_loaded, url, path)

    def _art_loaded(self, url, path):
        if url == self._art_url:
            self._show_art(path or PLACEHOLDER)
        return False

    def _show_art(self, path):
        path = str(path)
        if path == self._art_path:
            return
        try:
            texture = Gdk.Texture.new_from_filename(path)
        except Exception:
            if path != str(PLACEHOLDER):
                try:
                    texture = Gdk.Texture.new_from_filename(str(PLACEHOLDER))
                    path = str(PLACEHOLDER)
                except Exception:
                    texture = None
            else:
                texture = None
        self.art.set_paintable(texture)
        self._art_path = path if texture is not None else None


def _install_signal_handlers(app, cleanup):
    def handle(_signum, _frame):
        cleanup()
        GLib.idle_add(app.quit)

    for signum in (signal.SIGTERM, signal.SIGINT):
        try:
            signal.signal(signum, handle)
        except (OSError, ValueError):
            pass


def build_parser():
    parser = argparse.ArgumentParser(
        description="Show the current MPRIS player as a compact GTK4 card."
    )
    parser.add_argument(
        "--demo",
        action="store_true",
        help="use built-in fake metadata and generated album art",
    )
    parser.add_argument(
        "--dump",
        action="store_true",
        help="print the current MPRIS state as JSON and exit without a GUI",
    )
    return parser


def main(argv=None):
    args = build_parser().parse_args(argv)

    if args.dump:
        if args.demo:
            source = DemoSource()
            snapshot = source.refresh()
            source.cleanup()
        else:
            snapshot = MPRISSource().refresh()
        print(json.dumps(snapshot, indent=2, default=str))
        return 0

    source = DemoSource() if args.demo else MPRISSource()
    app = Gtk.Application(application_id=APP_ID, flags=Gio.ApplicationFlags.NON_UNIQUE)
    GLib.set_application_name("Ultrabolic Spotify widget")

    window_holder = {}

    def activate(application):
        provider = Gtk.CssProvider()
        provider.load_from_data(CSS)
        display = Gdk.Display.get_default()
        Gtk.StyleContext.add_provider_for_display(
            display, provider, Gtk.STYLE_PROVIDER_PRIORITY_APPLICATION
        )
        window = SpotifyWindow(application, source)
        window_holder["window"] = window
        if hasattr(source, "on_change"):
            source.on_change = window._refresh
        window.set_visible(True)

    app.connect("activate", activate)
    if isinstance(source, DemoSource):
        _install_signal_handlers(app, source.cleanup)
        app.connect("shutdown", lambda _app: source.cleanup())

    return app.run([sys.argv[0]])


if __name__ == "__main__":
    raise SystemExit(main())
