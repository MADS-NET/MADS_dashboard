# MADS Dashboard user manual

The MADS Dashboard (`mads-dashboard`) shows live data from a MADS broker in a desktop window. It subscribes to the topics you choose, receives the JSON messages that agents publish, and plots them in views that you arrange on screen. It is read-only: it never publishes to the broker and it does not change the agents.

This manual assumes you know MADS: brokers, agents, topics and `mads.ini`. It covers how to use the dashboard, not how it is built (see `README.md` for that).

## 1. The window

The window has four areas:

- **Menu bar** (top): the File menu, the connection state, the message rate, the memory used, the frame rate and the MADS version. See section 2.3.
- **Sources** (left): a tree of every keypath received so far, with the latest value of each field. Right-click a field to create a view from it. See section 3.
- **Views** (centre): the charts. Each view is its own window. Drag views to rearrange them. New views appear here as tabs.
- **Timeline** (bottom): pause and resume, the time window, the buffer size and a scrub slider. See section 5.
- **Scripts** (a tab next to Sources): Lua scripts that compute derived data from a field, run from the Sources tree. See section 8.

## 2. Start and connect

### 2.1 From the command line

```bash
mads-dashboard [options] [topic ...]
```

Each `topic` is a subscription filter. MQTT-style wildcards are allowed. Without topics, the settings decide. If the settings have no `[dashboard]` section, the dashboard subscribes to all topics.

Run `./build/mads-dashboard --help` for the list on your build. The options are:

| Option | Default | Meaning |
|--------|---------|---------|
| `-s, --settings ARG` | none | Settings file path or URI, for example `tcp://localhost:9092` (the broker's settings address). |
| `-r, --room[=NAME]` | `mads` when given without a value | Join by room discovery. Write `--room=NAME` as one word. In `--room NAME`, NAME is read as a topic filter, so nothing is received. |
| `--settings-timeout MS` | `3000` when omitted (the dashboard adds it) | Timeout for reading settings from the broker. `0` means no timeout. |
| `--transport auto\|tcp\|ipc` | MADS default when omitted | Transport to the broker. `auto` uses ipc when the broker runs on this host. |
| `--crypto` | off | Enable CURVE encryption for broker communication. |
| `--keys_dir DIR` | `<MADS prefix>/etc` | Folder where the CURVE keys are stored. |
| `--key_client NAME` | `client` | Client key file name, without `.key`. |
| `--key_broker NAME` | `broker` | Broker key file name, without `.key`. |
| `--auth_verbose` | off | Verbose authentication messages. |
| `-S, --save-settings FILE` | none | Save the settings to an INI file. |
| `-n, --name ARG` | none | Agent name. |
| `-i, --agent-id ARG` | none | Agent ID to be added to JSON frames. |
| `-v, --version` | | Print the MADS version and exit. |
| `-h, --help` | | Print usage and exit. |

Dashboard-only options:

| Option | Default | Meaning |
|--------|---------|---------|
| `--stats` | off | Print performance statistics to stderr every second (section 2.4). Implies `--verbose`. |
| `--verbose` | off | Run in the foreground, with stdout/stderr, so Ctrl+C quits. Without it the command returns at once and the GUI runs detached from the terminal, its output discarded. |
| `--layout FILE` | last session | Open this layout file at start instead of the last session (section 9). `--layout=FILE` works too. |

Examples:

```bash
./build/mads-dashboard -s tcp://localhost:9092 testsource signals
./build/mads-dashboard --room=mads testsource
./build/mads-dashboard --stats -s tcp://localhost:9092 signals
./build/mads-dashboard --layout ~/layouts/lab.json -s tcp://localhost:9092
```

### 2.2 File → Connect

Use **File → Connect...** to change the broker while the dashboard runs. Connecting replaces the current connection.

| Field | Default | Meaning |
|-------|---------|---------|
| Broker settings URI / Room (discovery) | URI | How to find the broker. |
| URI | `tcp://localhost:9092` | The broker's settings address. Used in URI mode. |
| Room | `mads` | The room to join by discovery. Used in room mode. |
| Topics | empty | Space-separated topic filters, MQTT wildcards allowed. Empty means the settings decide. |
| Encrypted (CURVE) | off | Tick it to connect to a broker started with `mads broker --crypto`. |
| Keys folder | `<MADS prefix>/etc` | Folder with the keys. *Browse...* picks a folder. |
| Client key | `client` | Client key name. |
| Broker key | `broker` | Broker key name. |

With CURVE on, the folder needs `<client>.key`, `<client>.pub` and `<broker>.pub`. The broker needs `<client>.pub`. The dialog lists any missing file in red. Keys are created with `mads --keypair=NAME`.

The File menu also has:

- **Clear data**: empties the received data. Time settings (section 4) are kept.
- **Reset saved settings...**: after a confirmation, deletes the saved session and the list of script folders (section 9.1). The window stays as it is but is not saved on exit, so the next start uses the defaults.
- **Save layout...** and **Load layout...**: see section 9.
- **Export HDF5: whole session...** and **Export HDF5: timeline window...**: see section 9.3.
- **Quit**: exits.

### 2.3 The top bar

The menu bar shows, from left to right:

- The connection state: `connecting`, `connected` (green), `failed` (red) or `disconnected`. When connected, the endpoint is shown next to it. When failed, the error text is shown.
- The message rate (messages per second).
- The memory used by the buffered data, in MB.
- `dropped N (overload)` in red when messages were lost. The dashboard holds up to 100 000 messages between two frames. If it falls behind, it drops the oldest messages and counts them.
- The frame rate and the MADS version.
- A short notice after a file action, such as a saved layout or an error.

### 2.4 Statistics (`--stats`)

With `--stats`, the dashboard prints to stderr once a second:

- frame rate and messages per second;
- end-to-end lag in ms (p50, p99 and max): from each message's `timestamp` to the frame that shows it. Only messages with a `timestamp` in `$date` form are counted;
- dropped messages, keypaths, data in MB and views.

At the first frame it also prints the start-up time, from process start to the first frame.

## 3. The Sources tree

### 3.1 Keypaths

Every value has a keypath: `/` followed by the topic, then one `/` for each field name, and `[i]` for each array index.

- `/topic/a/b` is field `b` inside object `a` of the topic. Example: `/signals/signals/temperature`.
- `/topic/arr[i]` is element `i` of an array. A numeric array of up to 16 elements also gets one keypath per element. Example: `/testsource/accel[0]`.
- Other arrays (of objects, or mixed values) get `[i]` for each element, and their fields are shown in turn.
- `null`, empty arrays and empty objects are not shown.
- A top-level `timestamp` string is not shown. A `timestamp` in extended JSON, `{"$date": ...}`, is shown as a number at `/topic/timestamp/$date`.

The tree groups keypaths by their `/` parts. Hover over a field to see its keypath and its last value.

### 3.2 Kinds of data

The first value of a keypath sets its kind. A later value of another kind is ignored.

| Kind | Example | Sources tree shows | Accepted by views |
|------|---------|--------------------|-------------------|
| Number | `temperature` | the value | Time series, Readout, XY, XYZ, Histogram, Spectrum, Boxplot |
| Bool | `alarm` | `true` or `false` | Time series, Readout |
| String | `state` | the text | Time series (as event lines), Readout |
| Array | `accel`, `position`, `pose` (numeric list) | `[n]` | Readout, XY, XYZ, XY curve |
| Matrix | `map` (equal-length numeric rows) | `[RxC]` | Heatmap |

### 3.3 Right-click menus

Right-click a field to see:

- **Use as time of <topic>**: for a number, an array of numbers (per-sample times, section 4.1), or a `$date` field. For numbers, a submenu picks the unit (seconds, milliseconds, microseconds), either as is or **since boot**; the current choice is ticked. On the field that is the time, **MADS timecode** goes back to the default. See section 4.
- **Buffered (chunks of samples)**: for an array or a matrix; ticked when set. See section 4.1.
- **New <type> view**: one entry for each view type that accepts the kind. The new view starts with this field as its source.
- **Add to <view>**: one entry for each existing view that accepts the kind.
- **No view for this kind of data**: shown when no view accepts the kind.
- **Run script ▸ <script>**: runs a script on the field, writing a derived `~` topic (section 8.1). Not on derived topics.

Right-click a topic name (the top node of its tree) to see its current time field. If it is not the MADS timecode, **Use MADS timecode as time** appears. On a derived `~` topic, **Remove** stops the script run that writes it and drops its data (section 8.1).

Right-click a node that has exactly two array fields of equal length, such as `xy` with `x` and `y`, to get **New XY curve view**, and **Add to XY curve #N** for each open XY curve view (section 7.5).

The field that gives its topic's time is greyed and marked `(time scale)`. This is `timecode` by default. Buffered fields are marked `(buffered)`.

## 4. Time

- Sample times are UTC. Time axes show clock time, and the timeline shows `HH:MM:SS.mmm UTC`.
- By default, the samples of a topic are timed by its MADS `timecode`. MADS timecode is seconds since local midnight. The dashboard converts it with the UTC offset of its own machine, so the sender and the dashboard must share a time zone. A timecode more than 12 hours from the time of reception is taken to belong to the previous or the next day. A message without a timecode is timed by its reception time.
- To time a topic by another field, right-click a number, or a `$date` field, and choose **Use as time of <topic>**. A `$date` field is an ISO 8601 string (`2024-06-01T12:34:56.789Z`; with `+02:00` style offsets; with no zone it is UTC) or a number of milliseconds since the epoch.
- Choosing a time field clears the received data of that topic. Data of other topics are kept. To go back, right-click the topic and choose **Use MADS timecode as time**.
- A numeric time field whose values are not epoch-like (below 10^8 seconds) is shown as plain seconds, labelled `t [s]`, instead of clock time. All topics share one timeline that follows the newest time, so such a topic is out of view while clock-timed topics run.
- **Since boot**: for a device without a wall clock that publishes a counter from its boot, such as Arduino `millis()`, choose **Use as time of <topic> ▸ milliseconds** under *Since boot*. The counter is aligned to the time of reception: the offset is the smallest reception time minus counter seen, which is the least delayed message. Samples keep the device's own spacing, free of network jitter, and show as clock time. A counter that goes back (a reboot) restarts the alignment.

### 4.1 Buffered fields

Some sources sample faster than they publish, and send a chunk of samples per message: `[[1,2,3],[4,5,6],...]` (one row per reading of a 3-vector) instead of `[1,2,3]`. The dashboard can't tell such a chunk from a matrix (a heatmap), so you mark it: right-click the field and tick **Buffered (chunks of samples)**.

- Each element of a buffered field is one sample. An array of numbers becomes a number field; a matrix becomes an array field (with its `[i]` elements). Every view, script and export then sees single samples. Chunks may vary in size.
- Sample times: the chunk's time is taken as the time of its **last** sample. The samples are spread evenly over the time since the previous chunk. The first chunk after marking is dropped, as that interval is not known yet.
- If the topic's time field is an array of numbers (section 4) with one time per sample, those times are used instead. Non-buffered fields of the topic are timed by its last element.
- Marking or unmarking clears the field's received data. The marks are saved in the session and in layouts.
- A chunk timed by its reception time (no `timecode` or time field) carries the network's jitter: samples of a chunk that arrived late are spread wider. Publish a `timecode`, or a per-sample time array, for regular spacing.
- Arrays of objects can't be marked buffered.

## 5. The Timeline

- **Pause / Resume** (the button, or Space when no text box has keyboard focus). While paused, the views show the time at the timeline's position. The data keep arriving and are buffered. Resume returns to the newest data.
- **window**: how many seconds of data every view shows or uses. The steps are 1, 2, 5, 10, 20, 50, 100, 200, 500 and 1000 s, and `all`. The default is 10 s. Time series show this span. XY, XYZ, Histogram, Boxplot and Spectrum use the same span as their input. `all` uses everything in the buffer.
- **buffer [s]**: data older than this are dropped. Age is counted from the newest sample of each topic. The default is 600 s. `0` keeps everything; the memory is then shown in the top bar. The buffer is saved in layouts.
- The line `(live)` or `(paused)` shows the state. It is followed by the count of messages and keypaths.
- **Scrub**: while paused, the slider moves the timeline's time through the buffered data, from the oldest to the newest sample. All views follow it.

## 6. Plot interaction

- Every plot starts with **autoscale** on. An axis grows when the data leave its range. The new range is the data range plus half of it on each side. For example, data from 0 to 10 give an axis from -5 to 15. The axis then stays put until the data leave it again.
- **Double-click** a plot to turn autoscale on and fit the data again.
- **Drag** (left button), **box-zoom** or **scroll** turns autoscale off, so you can set the axes by hand. In 2D plots, a right-button drag does the same. In XYZ, a right-button drag rotates the view and keeps autoscale on.
- Dragging the time series cursor does not turn autoscale off.

## 7. Views

Each view window has two menus:

- **Sources**: lists the keypaths of the view. Choose **Remove <keypath>** to take one out.
- **Options**: the settings of the view type, listed below.

Each view is titled by its type and number, for example `Time series #3`. Views are saved in layouts (section 9).

### 7.1 Time series

- **Accepts**: Number, Bool, String.
- **Shows**: numbers and bools as lines against time (bools as 0 and 1). Strings as vertical lines, labelled with each new value. The span is the timeline window.

| Option | Default | Meaning |
|--------|---------|---------|
| `markers` | off | Draws a marker at each drawn point. When a window holds more points than the plot has pixels, only the thinned-out points that are drawn get a marker. |
| `cursor` | off | Adds a vertical cursor that you can drag. Below the plot it shows the value of each numeric source at the cursor, and a **Copy** button. Copy puts the time and the values on the clipboard, tab-separated. |
| `snap` | on | Shown when `cursor` is on. The cursor jumps to the nearest sample of the first numeric source. |

### 7.2 Readout

- **Accepts**: Number, Bool, String, Array.
- **Shows**: a table with the keypath, the value at the timeline time and the age of that value in seconds. Arrays show up to 8 elements. `-` means no value yet.

| Option | Default | Meaning |
|--------|---------|---------|
| `big values` | on | Doubles the font size of the value column. |

### 7.3 XY

- **Accepts**: Number, Array.
- **Shows**: one or more traces (series) of X against Y over the timeline window.
- **Adding sources**: an Array with at least two elements becomes one series, using its element 0 as X and element 1 as Y. A Number fills the next free axis of the last series. So two numbers make one series: the first is X and the second is Y.
- **Pairing**: a point is drawn when X and Y have values with the same time. Values from one message share a time.

| Option | Default | Meaning |
|--------|---------|---------|
| `Series N`: X and Y | set when added | The source of each axis. For an Array source, an index input selects the element (0 or more). |
| `Remove series` | | Removes the series. |
| `fade older` | on | Older points are drawn fainter. |
| `markers` | off | Draws a marker at each point. |

### 7.4 XYZ

- **Accepts**: Number, Array.
- **Shows**: the same as XY, in 3D. An Array with at least three elements becomes one series, using elements 0, 1 and 2. Numbers fill the axes in turn, as in XY. Right-drag rotates the view.

| Option | Default | Meaning |
|--------|---------|---------|
| `Series N`: X, Y and Z | set when added | As in XY. |
| `Remove series` | | As in XY. |
| `fade older` | on | As in XY. |
| `markers` | off | As in XY. |
| `pose axes` | on | If the X source of a series is a 7-element pose array `[x, y, z, qw, qx, qy, qz]`, its latest pose is drawn as three body axes: red for x, green for y and blue for z. Each axis is 5% of the plot's widest axis span, so it keeps its size on screen while the trace moves; if the trace does not move (a pure rotation, such as the `pose` of `quaternion.lua`), it is half the span. |
| `equal scale` | on | The three axes have the same scale, so lengths and angles are true. |

### 7.5 XY curve

- **Accepts**: Array only.
- **Shows**: one or more curves, each made of two arrays of equal length, for example `/testsource/xy/x` against `/testsource/xy/y`. Each curve shows its newest pair of snapshots that have the same time, at or before the timeline time. It does not keep a history. With more than one curve, a legend names each curve by its Y field.
- **Creating it**: right-click the parent node (`xy`) and choose **New XY curve view**. The node must have exactly two array fields, of equal length. The first in name order is X, the second is Y.
- **More curves**: right-click another such node (`xy2`) and choose **Add to XY curve #N**. The sources are read in pairs: 1st X with 2nd Y, 3rd X with 4th Y, and so on. Removing a source from the **Sources** menu removes its whole curve.

| Option | Default | Meaning |
|--------|---------|---------|
| `style` | line + markers | `line`, `markers` or `line + markers`. |
| `marker size` | 4 | Size of the markers, from 1 to 10. |
| `color` | blue (RGB 0.12, 0.47, 0.71) | Colour of the first curve. The other curves take the colours of the plot colormap. |

### 7.6 Histogram

- **Accepts**: Number.
- **Shows**: the values in the timeline window. All sources share the same bins, so they can be compared. Each source is drawn at 50% fill.

| Option | Default | Meaning |
|--------|---------|---------|
| `bins` | 30 | Number of bins, from 5 to 200. |
| `density` | off | Off: counts per bin. On: density. |

### 7.7 Spectrum

- **Accepts**: Number.
- **Shows**: the amplitude spectrum of each source over the timeline window. At least four samples are needed.
- **Method**: the samples are resampled to a uniform grid, at the mean sample rate of the window. The mean is removed, a Hann window is applied, and the data are zero-padded to a power of two. A radix-2 FFT gives the spectrum. The frequency axis runs from 0 Hz to half the sample rate, and the axis unit is Hz.

| Option | Default | Meaning |
|--------|---------|---------|
| `log Y` | off | Logarithmic amplitude axis. Zero amplitudes are not drawn. |

### 7.8 Boxplot

- **Accepts**: Number.
- **Shows**: one box per source, from the values in the timeline window. The box runs from the first to the third quartile, with a line at the median. The whiskers reach the most extreme values within 1.5 times the interquartile range. Values beyond the whiskers are drawn as circles. Each box is labelled with the last part of its keypath.
- **Options**: none.

### 7.9 Heatmap

- **Accepts**: Matrix.
- **Shows**: the latest matrix of the last source added. Other sources are not drawn. It always shows the newest matrix, so it does not follow the timeline when paused. A colour bar is drawn at the right.

| Option | Default | Meaning |
|--------|---------|---------|
| `auto range` | on | The colour scale runs from the smallest to the largest value of the matrix. |
| `min`, `max` | 0 and 1 | The colour scale when `auto range` is off. |
| `colormap` | Viridis | `Viridis`, `Plasma` or `Hot`. |

## 8. Scripts (derived data)

A script is a small Lua 5.4 file that computes new data from one field: a filtered signal, Euler angles from a quaternion, a spectrum. You run a script *on a field* from the Sources tree, much as you open a view on it. Its results are published *inside the dashboard* as a derived topic, whose name starts with `~`. The derived topic appears in the Sources tree like any other topic, so every view can plot it, and layouts and HDF5 export include it. Nothing is sent to the broker.

The same script can run on several fields at once. Each run has its own output topic and its own state.

### 8.1 Running a script

- Right-click a field in the Sources tree and choose **Run script ▸ <script>**. The menu lists the scripts that accept the field's kind of data (section 8.3, `accepts`).
- The submenu shows the **output topic**. By default it is `~<script>:<topic>.<field>`: for example `~smooth:testsource.accel`, or `~fft_curve:testsource.accel.0` for `accel[0]`. You can edit it. It must start with `~`, cannot hold `/`, `[` or `]`, and must not be used by another run. Click **Run**, or press Enter.
- For a script with several inputs (section 8.3), the submenu also has one list per further input, with the fields of the same topic that the script accepts. **Run** is enabled once all are picked. The default output name follows the first field.
- The run starts at once and is listed in the Scripts panel under its script, with:
  - a checkbox to pause and resume it (resuming restarts its state);
  - the number of calls and the mean time per call;
  - **x** to stop and remove it, with its output topic and data.
- To remove a run from the Sources tree, right-click its `~` topic and choose **Remove**.
- Runs are saved in the session and in layout files (section 9).
- Derived `~` topics cannot be the input of a script, so scripts cannot feed each other in a loop.

### 8.2 Script folders

The **Scripts** panel lists folders of scripts. Each folder is one line that expands to show the `.lua` files it holds, each with its runs; subfolders are not searched. A long path is shortened to its last two folders: hover over it to see it in full.

- The list always starts with `<MADS prefix>/share/mads-dashboard/scripts` (`<MADS prefix>` is the output of `mads -p`). Installing the dashboard puts the example scripts there. This folder cannot be removed.
- **Add folder...** adds a folder to the list.
- Right-click a folder for **Open folder** (in the file manager) and **Remove folder** (from the list; no file is deleted; not available for the default folder).
- The list is kept between runs, in `mads-dashboard/script_folders.json` in the per-user config folder (next to `session.json`, see section 9.1).

Edit the scripts in any text editor. The dashboard reloads a file about a second after it changes, and its runs restart with a fresh state. It also picks up new and deleted files: the runs of a script whose file is gone stay in the panel, stopped, until the file comes back. A script's name is its file name without `.lua`, and runs refer to it by name, so two folders cannot both hold a script of the same name: the second one shows an error until the first is renamed or its folder removed.

### 8.3 Writing a script

```lua
-- low-pass filter of a number
accepts = "number"              -- optional: the kinds of data it takes

local alpha, lp = 0.1, nil
function process(x, t)          -- x: the field's value; t: its time
  lp = lp and lp + alpha * (x - lp) or x
  return { lp = lp, raw = x }
end
```

- `process(x, t)` is called for every message that has the field. `x` is the field's value: a number, a bool, a string, an array of numbers, or a matrix (an array of rows). Arrays are 1-based: `x[1]` is the element `[0]` of the Sources tree. `t` is the sample time in seconds, from the topic's time base (section 4).
- `accepts` (optional) is a kind, or a list of kinds, among `"number"`, `"bool"`, `"string"`, `"array"` and `"matrix"` (section 3.2). The menu offers the script only on fields of those kinds. Without `accepts`, it is offered on every field.
- What `process` returns becomes one message of the output topic, timed at `t`, so it lines up with its input on the timeline:
  - a table with named fields: each field becomes a keypath, `/~smooth:testsource.accel/lp`, `/~smooth:testsource.accel/lp[0]`, and so on;
  - anything else (a number, a bool, a string, an array): the keypath `/<output topic>/value`;
  - `nil`: nothing. Use it to decimate or to emit only now and then.
- `print(...)` shows its last line under the run in the Scripts panel, for debugging. (The dashboard's own output is discarded when it runs detached, section 2.)
- Variables outside `process` keep their values between calls, so a script can hold filter states, counters and ring buffers. Each run has its own copy of them.
- Settings such as a filter constant or a window length go at the top of the script, as in the examples.
- The kind of data each result has decides which views accept it (section 3.2):

| Return | Kind | Views |
|--------|------|-------|
| a number or a bool | Number, Bool | Time series, Readout, XY, XYZ, Histogram, Spectrum, Boxplot |
| an array of numbers | Array | XY, XYZ, Readout; with a second array of equal length under the same table, XY curve |
| `{ x = {...}, y = {...} }` | two Arrays | XY curve (for example a spectrum: frequency against amplitude) |
| an array of equal-length number arrays | Matrix | Heatmap (for example a waterfall of spectra) |
| a string | String | Time series (event lines), Readout |

- Available: the Lua `string`, `math` and `table` libraries, the base functions, `os.clock` and `os.time`. Not available: files (`io`, `dofile`), processes (`os.execute`) and modules (`require`).
- `dash.fft(t, v)`: amplitude spectrum of samples `v` taken at times `t` (two arrays of equal length). It works like the Spectrum view and returns `{ f = {...}, amp = {...} }`.
- `dash.acf(t, v [, maxlag])`: normalised autocorrelation of `v` (1 at lag 0) for lags 0 to `maxlag` samples (default: half the samples). Returns `{ lag = {...}, r = {...} }`, with `lag` in seconds from the mean sample period of `t`, or `nil` when `v` has fewer than 2 samples or is constant.
- `dash.window(n)`: a window of the last `n` samples, for spectra and other computations over recent data. `w:push(t, v)` adds one and drops the oldest when full; `w:full()`, `w:size()` (or `#w`), `w:count()` (samples ever pushed, to act every k samples), `w:times()` and `w:values()` (arrays, oldest first), `w:clear()`.
- `dash.quat_to_euler(q)`: `roll, pitch, yaw` in degrees from a quaternion `{qw, qx, qy, qz}` (normalised first); yaw about z, then pitch about y, then roll about x. `dash.euler_to_quat(roll, pitch, yaw)` is the inverse and returns `{qw, qx, qy, qz}`.
- `dash.window_width`: the timeline window (section 5), in seconds; `0` when it is `all`. A run that reads it is restarted whenever the window changes, so a script can size its buffers to the window at its top level. For example, `sig.stats{n = n}` (siglua) gives statistics over the last `n` samples; `window_stats.lua` derives `n` from the window and the measured sample rate. Runs that never read it keep their state when the window changes.
- `dash.parse_iso_date(s)`: an ISO 8601 date-time string (`2024-06-01T12:34:56.789Z`, with a `+02:00` style offset, or with no zone for UTC) to UTC seconds since the epoch, as for `$date` time fields (section 4); `nil` if `s` is not one. A script run on a `$date` field gets the string itself, so use this to compute with it.

**Several inputs.** A script that sets `inputs`, a list of names, takes that many fields of one topic: `process` gets one argument per name, then `t`.

```lua
inputs = {"a", "b"}
accepts = "number"              -- applies to every input

function process(a, b, t)
  if dash.input_incomplete() then return nil end
  return a - b
end
```

- The values come from the same message. A field the message does not have, or that is `null`, is `nil`; `dash.input_incomplete()` is `true` when any is. There is no call when all are missing. Using `nil` in arithmetic is an error, which stops the run (section 8.4).
- Buffered fields are paired by sample time: chunks of the same length that arrive in the same messages match element by element; otherwise the calls see `nil` for the other inputs.
- If the number of `inputs` of a script changes, remove its runs and run it again.

### 8.4 Errors

- A script that does not load shows *error* and the message (with the file name and line) in the panel, and is not offered in the menu. Its runs stop until the file is fixed. Causes: a syntax error, no `process` function, an unknown kind in `accepts`, or a `topics` variable. Scripts written for earlier versions of the dashboard set `topics` and read whole messages, `process(topic, msg, t)`: remove `topics`, take the value from `x`, and run the script on the field.
- An error while running `process` (for example arithmetic on a string) stops that run and shows the message under it. Tick it again to retry with a fresh state, or fix the file: saving reloads it and restarts its runs.
- A call that runs too long (more than about a million Lua instructions, for example an endless loop) is stopped in the same way, so a script cannot freeze the dashboard.
- Scripts run in the dashboard's drawing loop. The time per call in the panel tells you what a run costs: at 1000 messages per second, 100 µs per call takes a tenth of the time.

### 8.5 The example scripts

`testsource` (section 10.1) has a field for each of them, except `quaternion.lua`, which needs angles:

| Script | Run it on | Computes | View |
|--------|-----------|----------|------|
| `smooth.lua` | a number or an array, e.g. `accel` | `lp`, the low-pass filtered value, and `d`, its time derivative | Time series |
| `euler.lua` | a quaternion `[qw, qx, qy, qz]` or a pose `[x, y, z, qw, qx, qy, qz]`, e.g. `pose` | `roll`, `pitch` and `yaw` in degrees; for a pose, also the position `pos` | Time series, XYZ |
| `quaternion.lua` | `[roll, pitch, yaw]` in degrees | the inverse of `euler.lua`: the quaternion `q`, and `pose` at the origin | XYZ (pose axes), Time series |
| `spectrogram.lua` | a number, e.g. `accel[0]` | `waterfall`: spectra of the last 128 samples, the last 64 of them as rows | Heatmap |
| `fft_curve.lua` | a number | `spectrum`, as `{x, y}` | XY curve |
| `autocorr.lua` | a number | `acf`: the normalised autocorrelation over the last 128 samples, against the lag in seconds, as `{x, y}` | XY curve |
| `difference.lua` | two numbers of one topic, e.g. `accel[0]` and `accel[1]` | the first minus the second | Time series |
| `state_code.lua` | a string, e.g. `state` | `code`: the state as a number (in order of appearance, or fixed in the script), and `seconds` spent in it | Time series, Histogram |
| `window_stats.lua` | a number or an array, e.g. `accel` | `mean`, `std`, `min`, `max` and `rms` over the timeline window; restarted when the window changes | Time series, Readout |
| `timestep.lua` | any field, e.g. `counter` | `dt`: the time since the previous sample, in seconds, and its `mean`, `stddev`, `min`, `max`, first and third quartile `q1` and `q3`, and the mean `rate` in Hz over the timeline window (when it is `all`: all samples, without the quartiles); restarted when the window changes | Time series, Readout |

The examples are installed in `<MADS prefix>/share/mads-dashboard/scripts`, with a `README.md` that sums up the script contract and the `dash` functions (**Open folder** on that folder shows it). They are also in the repository under `share/scripts/`. To change one, copy it to a folder of your own and rename it, as installing again overwrites them.

### 8.6 Heavier processing

For work that needs NumPy or SciPy, machine learning, or should also feed other agents, write a MADS **filter** agent (any language MADS supports). It subscribes to the input topics and publishes its results on a new topic, and the dashboard plots that topic like any other. Scripts are for quick, light preprocessing inside the dashboard.

## 9. Layouts, session and export

### 9.1 Session

- At start-up the dashboard restores the last session: the views and their options, the docking, the timeline window and the buffer, the time and buffered fields, and the script runs. Data are not restored.
- On exit (closing the window, File → Quit, Ctrl+C with `--verbose`, SIGINT or SIGTERM) the session is saved to `mads-dashboard/session.json` in the per-user config folder:
  - macOS: `~/Library/Application Support`;
  - Linux: `$XDG_CONFIG_HOME` or `~/.config`;
  - Windows: `%APPDATA%`.
- `--layout FILE` opens that file instead of the last session. The session file is still written on exit.
- The same folder holds `script_folders.json`, the folders listed in the Scripts panel (section 8.2).
- **File → Reset saved settings...** deletes both files (section 2.2).

### 9.2 Layout files

- **File → Save layout...** writes a JSON file, `layout.json` by default.
- **File → Load layout...** opens a JSON file. It replaces the current views, the timeline window and the buffer, and sets the time fields and buffered fields it lists.
- A layout file has `format` (1), `window` (seconds), `buffer` (seconds), `imgui_ini` (the docking state), `scripts` (the scripts running, each with `script`, `input` field, `output` topic, `enabled` and, for several inputs, `more_inputs`, section 8.1), `time_fields` (topic → `{field, scale, uptime}`: the time field's keypath, its unit in seconds, and whether it counts since boot, section 4), `buffered` (the buffered fields' keypaths, section 4.1) and `views`. Each view has `type`, `id`, `sources` and `options`. Views of unknown type, or with missing fields, are skipped with a message on stderr.

### 9.3 HDF5 export

**File → Export HDF5** has two items:

- **whole session**: from the first to the latest received time;
- **timeline window**: from the start of the timeline window to the current time.

The items are enabled once messages have arrived. The default file name is `mads_dashboard.h5`. Only keypaths with samples in the range are written.

The file layout is:

| Location | Content |
|----------|---------|
| `/` (root) | Attributes `t0` and `t1`: the start and end of the export, in UTC seconds. `created_by`: `mads-dashboard`. |
| `/<keypath>` | One group per keypath, named after it, for example `/signals/signals/temperature`. Attribute `kind`: `number`, `bool`, `string`, `array` or `matrix`. |
| `.../t` | Times, in seconds, one per sample: UTC seconds, or the values of the time field if you chose one (section 4). Not present for `matrix`. |
| `.../value` | The samples. Numbers and bools (0 or 1) are 1D. Strings are text. Arrays are 2D, one row per sample. A matrix is 2D, holding its latest value only. |
| `.../t` of a matrix | Attribute `t` (a scalar) on the group: the time of the latest matrix. Written only if that time is in the range. |

Here is how to read the file with Python and `h5py` (`pip install h5py`). It uses the keypaths of the sample setup in section 10:

```python
import h5py
from datetime import datetime, timezone

with h5py.File("mads_dashboard.h5", "r") as f:
    print(f.attrs["t0"], f.attrs["t1"])        # export range, UTC seconds
    temp = f["/signals/signals/temperature"]   # a number keypath
    print(temp.attrs["kind"])                  # "number"
    t = temp["t"][:]                           # times, UTC seconds
    value = temp["value"][:]
    print(datetime.fromtimestamp(t[0], tz=timezone.utc), value[0])

    def show(name, obj):                       # list every keypath
        if "kind" in obj.attrs:
            print(name, obj.attrs["kind"])
    f.visititems(show)
```

## 10. Local test setup

The repository root has a local setup for trying the dashboard.

- **`mads.ini`**:
  - `[broker]`: frontend on `tcp://*:9090`, backend on `tcp://*:9091`, settings on `tcp://*:9092`.
  - `[signals]`: a source with `period = 100` (ms, so 10 Hz), publishing on topic `signals` and nested under `signals`. Its fields are `temperature` (a sine) and `pressure` (a square wave with a little noise).
  - `[testsource]`: `period = 10` (ms) and the settings in the table below.
- **`director.toml`** starts `mads broker -d`, then `mads source signals.plugin`, then `mads source build/testsource/testsource.plugin` (the path the build produces). `signals.plugin` is not part of this repository. It must be installed where `mads` can find it.

Start the setup with `mads director` from the repository root, or with three commands in three terminals:

```bash
mads broker -d
mads source signals.plugin
mads source build/testsource/testsource.plugin
```

Then start the dashboard:

```bash
./build/mads-dashboard -s tcp://localhost:9092 testsource signals
```

### 10.1 What `testsource` publishes

`testsource` publishes one message per tick on topic `testsource`. Each message has these fields:

- `accel`: `[ax, ay, az]`, three sines at 1, 2 and 3 Hz, with a little noise.
- `position`: `[x, y, z]`, a 3D Lissajous curve.
- `pose`: `[x, y, z, qw, qx, qy, qz]`, the same position with a rotation about z.
- `xy`: `{"x": [...], "y": [...]}`, a sine that moves in time.
- `map`: a 2D Gaussian whose centre moves on a circle. It is omitted when either size is 0.
- `state`: a string that cycles through `idle`, `run` and `hold`, changing every `state_period` seconds.
- `alarm`: a bool, true when `accel[0] > 0.9`.
- `counter`: an integer tick count.

Its settings, in `[testsource]`, are all optional:

| Key | Default | Meaning |
|-----|---------|---------|
| `period` | none in the plugin; `10` in `mads.ini` | Loop period in ms. The MADS host consumes it. The host sleeps the full period after each tick, so `period = 10` gives about 83 Hz (measured on an Apple-silicon Mac), not 100 Hz. |
| `xy_points` | 64 | Samples in `xy`. |
| `matrix_rows`, `matrix_cols` | 32, 32 | Size of `map`. |
| `state_period` | 2.0 | Seconds per `state` value. A value of zero or less gives 2.0. |

## 11. Troubleshooting

| Symptom | Cause and fix |
|---------|---------------|
| Connected by room on the command line, but the Sources tree stays empty. | `--room NAME` with a space reads NAME as a topic filter, so nothing matches. Write `--room=NAME`. (The Connect dialog does this for you.) |
| Plots empty right after switching the time field. | Switching clears that topic's data: plots fill again as new messages arrive. If they stay empty, the topic's time field may not be a clock (section 4) while other topics are: the timeline follows the newest time of all topics, so pause and scrub, or drag the time axis, to find the data. |
| `missing: ...` in red in the Connect dialog. | A CURVE key file is not in the keys folder. Add the file, or change the folder or the key names. See section 2.2. |
| File dialogs do not open on Linux. | The file dialogs (layouts, export, *Browse...*) use `zenity` or `kdialog`. Install one of them. |
| `dropped N (overload)` in the top bar. | The dashboard is falling behind. Subscribe to fewer topics, or reduce the message rate or size. |
| `failed` in the top bar. | The error text is shown next to it. Check the URI, and that the broker is running. Settings are read with the settings timeout (3 s by default). |
| `Waiting for a numeric matrix...` in a Heatmap. | The last source added is not a matrix (equal-length rows of numbers). Check its kind in the Sources tree. |
| `XY: pick X and Y per series in Options`. | No series is complete. Pick the sources of each axis in the view's Options. |
| No pose axes in an XYZ view. | The X source of the series is not a 7-element array. |
| Time axis shows `t [s]`, not clock time. | The time field is plain seconds (section 4). This is expected. |
| `No view for this kind of data` in the right-click menu. | No view type accepts that kind (section 3.2). Pick a field of another kind. |
