---
# SPDX-FileCopyrightText: 2026 DESY and the Constellation authors
# SPDX-License-Identifier: CC-BY-4.0 OR EUPL-1.2
title: "AudioCues"
description: "Satellite to play audio cues upon finite state machine transitions"
category: "Monitoring"
---

## Description

This satellite plays configurable audio snippets whenever the finite state machine transitions between states. Useful for
audible feedback in the lab or the counting room of the testbeam.

## Requirements

The AudioCues satellite requires the `[audio]` component, which can be installed with:

::::{tab-set}
:::{tab-item} PyPI
:sync: pypi

```sh
pip install "ConstellationDAQ[audio]"
```

:::
:::{tab-item} Source
:sync: source

```sh
pip install --no-build-isolation -e ".[audio]"
```

:::
::::

This requires the SDL2 mixer development libraries to be installed, which can be installed with:

::::{tab-set}
:::{tab-item} Debian/Ubuntu

```sh
sudo apt install libsdl2-mixer-dev
```

:::
:::{tab-item} ALMA/Fedora

```sh
sudo dnf install SDL2_mixer-devel
```

:::
:::{tab-item} macOS

```sh
brew install sdl2_mixer
```

:::
::::

## Features

The satellite directly reacts to any finite state machine transition, independent of whether the state change was triggered
by a command from a controller or is an autonomous transition triggered by other satellites. Audio cues are configured via
the `cues` section for each state individually.

### Audio Sources

Three audio sources are supported and detected from the configuration parameter directly:

* Local files, e.g. `/opt/sounds/alarm.wav`
* URLs, e.g. `https://example.com/chime.ogg`
* Binary base64-encoded audio, such as `data:audio/wav;base64,UklGRi…`.

The value of each key in the `cues` is interpreted at configuration time, and the corresponding audio is resolved into a
local file path. Parameters starting with `http://` or `https://` trigger a download once, the corresponding file is cached
in a temporary directory. If the parameter starts with `data:audio/`, the key is interpreted as `base46`-encoded audio and is
decoded and written to a file.

Such encoded audio sequences can be generated using:

```python
import base64, sys

data = open("myfile.wav", "rb").read()
sys.stdout.write("data:audio/wav;base64," + base64.b64encode(data).decode())
```

### Playback Duration Limit

The playback of sounds runs non-blocking in a separate thread, and additional transition audio cues are added top the
playback list. The total play time per cue can be configured with the `max_duration` parameter. Setting it to `0.0` will
prompt the satellite to play the entire provided audio snippet. If a maximum duration is configured and reached, a fade-out
length can be set via `fade_out`.

Cues can be set for every transition, and the `any` key can be used to set a default cue used for any transition without
explicitly configured clue.


## Parameters

| Parameter | Type | Description | Default Value |
|-----------|------|-------------|---------------|
| `volume` | Float | Master volume, 0.0 – 1.0 | `1.0` |
| `max_duration` | Float | Maximum duration a cue may play, `0.0` corresponds to unlimited | `0.0` |
| `fade_out` | Float | Fade-out duration in seconds when `max_duration` is exceeded | `1.0` |
| `cues` | Section | Section with keys for the individual state transitions | - |

The `cues` section hols key-value pairs for each desired state, where the state name is used as parameter key and
the target audio as parameter value. Cues are played when transitioning *into* the corresponding state.

The special key `any` configures a catch-all cue played on every transition that does not have an individual cue.

### Example Configuration

```toml
[AudioCues.Ping]
volume = 0.85
max_duration = 5.0
fade_out = 1.0

[AudioCues.Ping.cues]
init = "https://assets.mixkit.co/active_storage/sfx/2626/2626.wav"
launching = "https://assets.mixkit.co/active_storage/sfx/2602/2602.wav"
interrupting = "https://assets.mixkit.co/active_storage/sfx/471/471.wav"
starting = "https://assets.mixkit.co/active_storage/sfx/2290/2290.wav"
stopping = "https://assets.mixkit.co/active_storage/sfx/714/714.wav"
any = "https://assets.mixkit.co/active_storage/sfx/498/498.wav"
```
