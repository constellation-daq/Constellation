"""
SPDX-FileCopyrightText: 2026 DESY and the Constellation authors
SPDX-License-Identifier: EUPL-1.2

Provides configurable audio cues at FSM transitions
"""

import base64
import tempfile
import threading
import time
import urllib.request
from enum import Enum
from pathlib import Path
from urllib.parse import urlparse

import pygame

from constellation.core.configuration import Configuration
from constellation.core.fsm import SatelliteState
from constellation.core.satellite import Satellite


class AudioSource(Enum):
    """Identifies source of the audio"""

    URL = 0x0
    BASE64 = 0x1
    PATH = 0x2


class AudioCues(Satellite):
    """Plays configurable audio snippets on FSM state changes."""

    def __init__(self, *args, **kwargs) -> None:
        super().__init__(*args, **kwargs)

        pygame.mixer.init()
        self.log.debug(f"Mixer initialized, version {pygame.version.ver}")

        # Temp directory for caching audio files.
        self._cache_dir: Path = Path(tempfile.mkdtemp(prefix="audiocues_"))
        self.log.debug(f"Audio cues cache directory: {self._cache_dir}")

        # Transition cues
        self._cues: dict[SatelliteState, Path | None] = {}
        self._cue_any: Path | None = None

        self._volume: float = 1.0
        self._max_duration: float = 0.0
        self._fade_out: float = 1.0

        # Lock for prevent overlapping playback
        self._play_lock = threading.Lock()

        # Register state callback for playback
        self.register_state_callback("audiocues", self._cue_state_change)

    def do_initializing(self, config: Configuration) -> str:
        """Read configuration and resolve audio sources."""

        self._volume = config.get_float("volume", default_value=1.0, min_val=0.0, max_val=1.0)
        self._max_duration = config.get_float("max_duration", 0.0, min_val=0.0)
        self._fade_out = config.get_float("fade_out", 1.0, min_val=0.0)
        if self._max_duration > 0.0:
            self.log.info(f"Limiting cue duration to {self._max_duration} s, fade out {self._fade_out} s")

        # Get transition cues
        self._cues.clear()
        self._cue_any = None
        cues_section = config.get_section("cues", default_value={})

        if cues_section.has("any"):
            self._cue_any = self._resolve_audio(cues_section.get_str("any"))

        # Match satellite states to keys
        for state in SatelliteState:
            if cues_section.has(state.name):
                self._cues[state] = self._resolve_audio(cues_section.get_str(state.name))

        n = sum(1 for p in self._cues.values() if p is not None)
        extra = " + catch-all" if self._cue_any else ""
        return f"Loaded {n} state cue(s){extra}, volume {self._volume:.2f}"

    def fail_gracefully(self) -> str:
        try:
            pygame.mixer.stop()
        except Exception:
            pass
        return "Stopped playback"

    def _detect_source(self, value: str) -> AudioSource:
        """Check where to load the audio from"""
        if value.startswith("http://") or value.startswith("https://"):
            return AudioSource.URL
        if value.startswith("data:audio/"):
            return AudioSource.BASE64
        return AudioSource.PATH

    def _resolve_audio(self, value: str) -> Path | None:
        """Resolve a raw config string to a concrete Path ready for pygame.

        Returns ``None`` when *value* is empty (meaning "no cue").
        """
        value = value.strip()
        if not value:
            return None

        cue_type = self._detect_source(value)

        # Audio from path
        if cue_type == AudioSource.PATH:
            p = Path(value)
            if not p.exists():
                raise FileNotFoundError(f"Audio file not found: {p}")
            self.log.debug(f"Local file, {p}")
            return p

        # Audio from URL
        if cue_type == AudioSource.URL:
            parsed = urlparse(value)
            stem = Path(parsed.path).name or "audio"
            cached = self._cache_dir / stem
            if cached.exists():
                self.log.debug(f"Cache hit, {cached}")
                return cached
            self.log.info(f"Downloading {value}")
            urllib.request.urlretrieve(value, cached)  # noqa: S310
            return cached

        # Audio from base64
        try:
            header, encoded = value.split(",", 1)
            subtype = header.split("/", 1)[1].split(";", 1)[0]
        except (ValueError, IndexError) as exc:
            raise ValueError(f"Malformed base64 audio URI: {value!r}") from exc
        decoded = base64.b64decode(encoded)
        out = self._cache_dir / f"blob.{subtype}"
        out.write_bytes(decoded)
        self.log.debug(f"Base64 blob, {out} ({len(decoded)} bytes)")
        return out

    def _cue_state_change(self, new_state: SatelliteState) -> None:
        """Registered via ``register_state_callback``; called by the FSM on every transition."""

        to_play: list[Path] = []
        state_cue = self._cues.get(new_state)
        if state_cue is not None:
            to_play.append(state_cue)
        elif self._cue_any is not None:
            to_play.append(self._cue_any)

        # No cue to play
        if not to_play:
            return

        self.log.debug(f"State changed to {new_state.name}, playing cue")
        threading.Thread(
            target=self._play_sequence,
            args=(to_play,),
            daemon=True,
            name=f"audiocues-{new_state.name}",
        ).start()

    def _play_sequence(self, paths: list[Path]) -> None:
        with self._play_lock:
            for path in paths:
                self._play_file(path)

    def _play_file(self, path: Path) -> None:
        try:
            self.log.debug(f"Playing {path}")
            sound = pygame.mixer.Sound(str(path))
            sound.set_volume(self._volume)
            channel = sound.play()
            if channel is None:
                return

            if self._max_duration > 0.0:
                # Wait until max_duration seconds, then trigger fade-out
                deadline = time.monotonic() + self._max_duration
                while channel.get_busy():
                    if time.monotonic() >= deadline:
                        fade_ms = max(1, int(self._fade_out * 1000))
                        self.log.debug(f"Maximum duration reached, fading out over {fade_ms} ms")
                        channel.fadeout(fade_ms)
                        # Wait for fade to complete
                        while channel.get_busy():
                            time.sleep(0.02)
                        break
                    time.sleep(0.02)
            else:
                # No limit, play to the end
                while channel.get_busy():
                    time.sleep(0.02)
        except Exception as e:
            self.log.error(f"Playback error for {path}: {e}")
