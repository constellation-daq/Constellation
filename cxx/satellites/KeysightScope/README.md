---
# SPDX-FileCopyrightText: 2026 DESY and the Constellation authors
# SPDX-License-Identifier: CC-BY-4.0 OR EUPL-1.2
title: "Keysight Infiniium"
description: "Satellite reading segmented waveforms from Keysight Infiniium oscilloscopes"
category: "Oscilloscopes"
---

## Description

This satellite controls a Keysight Infiniium oscilloscope via SCPI over a LAN socket connection and reads out waveforms
acquired in segmented memory mode. Each received trigger fills one segment, and once all segments of an acquisition are
filled and processed, the waveforms of all configured channels are read out and sent as a single data record, and the next
acquisition is armed. When the run is stopped, the segments already captured by the incomplete acquisition are read out
and sent as a final data record with fewer segments.

The scope is configured from the satellite configuration, setting active input channels, the time base as well as acquisition
and trigger settings. Settings not configured are left at their values set on the scope.

The satellite uses the Infiniium command set and supports the Infiniium DSO and MSO oscilloscopes.

## Parameters

| Parameter | Description | Type | Default Value |
|-----------|-------------|------|---------------|
| `address` | Host name or IP address of the oscilloscope | String | - |
| `port` | SCPI socket port | Unsigned 16-bit integer | `5025` |
| `timeout` | Timeout for each communication with the scope in milliseconds | Unsigned integer | `5000` |
| `reset` | Reset the scope to its default setup (`*RST`) before applying the configuration | Bool | `false` |
| `acquisition` | Section with the acquisition settings | Section | - |
| `timebase` | Optional section with the time base settings | Section | - |
| `channel<N>` | Individual sections for analog channel `<N>`. Channels with no section present are switched off. | Section | - |
| `digital` | Optional section for digital channel settings. Needs to be present to acquire digital channel data. | Section | - |
| `trigger` | Optional section to configure the trigger settings. | Section | - |
| `extra_commands` | Additional SCPI commands sent after the configuration. Queries are not allowed. | List of strings | `[]` |

### Acquisition

Basic settings for the acquisition of waveforms.

| Parameter | Description | Type | Default Value |
|-----------|-------------|------|---------------|
| `segments` | Number of segments (triggers) per acquisition and data record | Unsigned integer | - |
| `transmit_segments` | Send each segment in a separate data record instead of one record per acquisition cycle | Boolean | `true` |
| `points` | Number of points per segment (`:ACQuire:POINts:ANALog`) | Unsigned integer | unchanged |
| `sample_rate` | Analog sample rate in samples per second (`:ACQuire:SRATe:ANALog`) | Float | unchanged |

### Time base

| Parameter | Description | Type | Default Value |
|-----------|-------------|------|---------------|
| `scale` | Horizontal scale in seconds per division | Float | unchanged |
| `position` | Horizontal position (delay) in seconds | Float | unchanged |
| `reference` | Reference point of the position, `LEFT`, `CENTER` or `RIGHT` | String | unchanged |

### Analog channels

Each analog channel to read out is configured with a `channel<N>` section, where `N` is the channel number. The section
may be empty to keep the scope settings of the channel. All analog channels without a section are switched off.
The number of analog inputs is detected when initializing from the channel commands the scope accepts.

| Parameter | Description | Type | Default Value |
|-----------|-------------|------|---------------|
| `scale` | Vertical scale in volts per division | Float | unchanged |
| `offset` | Vertical offset in volts | Float | unchanged |
| `coupling` | Input coupling: `DC` (1 MΩ), `DC50` (50 Ω), `AC`, `LFR1` or `LFR2` | String | unchanged |

### Digital channels

Digital channels are only configured and read out if the `digital` section is present. All digital channels are enabled together.

| Parameter | Description | Type | Default Value |
|-----------|-------------|------|---------------|
| `threshold` | Logic threshold, either pre-defined value (`CMOS50`, `CMOS33`, `CMOS25`, `ECL`, `PECL`, `TTL`, `DIFF`) or floating point value in volts, applied to all digital channels | String or Float | unchanged |

The scope always transfers all 16 digital channels.

### Trigger

If the `trigger` section is present, the scope is set to the configured trigger mode. The scope is always set to triggered
acquisition, segments are only acquired on trigger events.

| Parameter | Description | Type | Default Value |
|-----------|-------------|------|---------------|
| `mode` | Trigger mode: `EDGE` or `PATTERN` | String | `EDGE` |

The interpreted configuration keys depend on the chosen trigger mode:

#### Edge trigger

| Parameter | Description | Type | Default Value |
|-----------|-------------|------|---------------|
| `source` | Trigger source: `CHANNEL<N>`, `DIGITAL<M>` or `AUX` | String | - |
| `slope` | Edge slope: `POSITIVE`, `NEGATIVE` or `EITHER` | String | unchanged |
| `level` | Trigger level in volts, not available for digital sources | Float | unchanged |

Example of an edge trigger on a digital channel:

```toml
[KeysightScope.Scope.trigger]
mode = "EDGE"
slope = "POSITIVE"
source = "DIGITAL1"
```

#### Pattern trigger

The advanced pattern trigger combines the logic states of several channels. Each channel in the pattern is configured in a
`channel<N>` or `digital<M>` section of the `trigger` section. All other channels are automatically set to `DONTCARE`.
Digital channels require the `digital` configuration section to be present and use its threshold.

| Parameter | Description | Type | Default Value |
|-----------|-------------|------|---------------|
| `condition` | `ENTERED` triggers when the pattern becomes true, `EXITED` when it becomes false, `OR` when any channel matches its state | String | `ENTERED` |
| `channel<N>` | Individual sections for the trigger configuration of analog channel `<N>`. | Section | - |
| `digital<N>` | Individual sections for the trigger configuration of digital channel `<N>`. | Section | - |

Parameters of the `channel<N>` and `digital<M>` sections:

| Parameter | Description | Type | Default Value |
|-----------|-------------|------|---------------|
| `logic` | State of the channel in the pattern: `HIGH`, `LOW`, `DONTCARE`, `RISING` or `FALLING` | String | - |
| `level` | Threshold in volts above which the channel is high, only for analog channels. | Float | unchanged |

A channel counts as high above its level and as low below it. To trigger on negative pulses, set the level below the
baseline and the logic to `LOW`.

Example of a trigger on any of four channels exceeding its threshold:

```toml
[KeysightScope.Scope.trigger]
mode = "PATTERN"
condition = "OR"

[KeysightScope.Scope.trigger.channel1]
logic = "HIGH"
level = 0.478

[KeysightScope.Scope.trigger.channel2]
logic = "HIGH"
level = 0.445

[KeysightScope.Scope.trigger.channel3]
logic = "HIGH"
level = 0.454

[KeysightScope.Scope.trigger.channel4]
logic = "HIGH"
level = 0.481
```

### Configuration Example

```toml
[KeysightScope.Scope]
address = "192.168.1.20"

[KeysightScope.Scope.acquisition]
segments = 100
points = 1000
sample_rate = 20e9

[KeysightScope.Scope.timebase]
scale = 5e-9
position = 0.0
reference = "CENTER"

[KeysightScope.Scope.channel1]
scale = 0.05
offset = -0.1
coupling = "DC50"

[KeysightScope.Scope.channel2]

[KeysightScope.Scope.digital]
channels = [0, 1]
threshold = 1.65

[KeysightScope.Scope.trigger]
source = "CHANNEL1"
slope = "NEGATIVE"
level = -0.02
```

## Metrics

| Metric | Description | Value Type | Interval |
|--------|-------------|------------|----------|
| `TRG` | Number of triggers (segments) read out in the current run | Integer | on every readout |
| `TRIGGER_RATE` | Segments of the last acquisition divided by its acquisition time, in Hz | Float | on every complete acquisition |
| `ACQ_TIME` | Time from arming the scope until all segments were filled, in seconds | Float | on every complete acquisition |
| `DEAD_TIME` | Share of the acquisition cycle spent reading out, during which the scope cannot trigger, in percent | Float | on every complete acquisition |

The acquisition time, and therefore `TRIGGER_RATE` and `DEAD_TIME`, has the resolution of the 50 ms interval in which
the oscilloscope is polled for a completed acquisition.

## Custom Commands

| Command | Description | Arguments | Return Value | Allowed States |
|---------|-------------|-----------|--------------|----------------|
| `query` | Send a SCPI query to the scope and return the response. The query needs to end with `?`. `:ADER?` and `:PDER?` are not allowed. | Query, `string` | Response, `string` | all except `NEW`, `initializing` and `ERROR` |

## Output data format

Each data record contains the waveforms of one acquisition, with one block per source in the order given by the `sources`
begin-of-run tag: the enabled analog channels in ascending order, followed by `PODALL` if digital channels are
configured. A block contains `points` × `segments` 16-bit little-endian words, segment after segment:

- for analog channels signed ADC counts,
- for `PODALL` the state of the 16 digital channels, bit `n` corresponding to digital channel `n`.

If the scope reports no segments for a source, an empty block is sent.

With `transmit_segments = true`, each segment is sent in a separate data record instead. The blocks are in the same order,
each holding the `points` 16-bit words of that one segment.

The data record holds the following tags:

| Tag | Description | Type |
|-----|-------------|------|
| `points` | Number of points per segment | Integer |
| `segments` | Number of segments in this record | Integer |
| `preambles` | `:WAVeform:PREamble?` response for each block, in block order | List of strings |

With `transmit_segments = true`, these tags are only attached to the first segment of each acquisition cycle that is sent.

The preamble is a comma-separated list described in the Infiniium user guide. It starts with
`<format>, <type>, <points>, <count>, <X increment>, <X origin>, <X reference>, <Y increment>, <Y origin>, <Y reference>`,
and the voltage of a sample is `(counts − <Y reference>) × <Y increment> + <Y origin>`, its time relative to the trigger
`(index − <X reference>) × <X increment> + <X origin>` with the index within the segment.

The begin-of-run message holds the following tags:

| Tag | Description | Type |
|-----|-------------|------|
| `sources` | Waveform sources in block order, e.g. `CHANNEL1`, `CHANNEL3`, `PODALL` | List of strings |
| `idn` | Identification string of the scope (`*IDN?`) | String |
