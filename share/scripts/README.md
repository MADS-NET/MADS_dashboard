# MADS Dashboard scripts

A script is a small Lua 5.4 file that computes derived data from **one field**
of the received messages. To run one, right-click a field in the dashboard's
Sources tree and choose **Run script ▸ \<script\>**. Its results become a
derived topic, `~<script>:<topic>.<field>` by default (you can edit the name).
Every view can plot it. The same script can run on several fields at once; each
run has its own state. A script can also take [several fields](#several-inputs)
of the same message.

This folder holds the example scripts. Installing the dashboard overwrites
them: to change one, copy it to a folder of your own, rename it, and add that
folder in the Scripts panel (**Add folder...**). The user manual, section 8,
has the full details.

## The contract

```lua
-- Low-pass filter of a number
accepts = "number"          -- optional: the kinds of data the script takes

local alpha, lp = 0.1, nil  -- outside process(): kept between calls
function process(x, t)      -- x: the field's value; t: its time (seconds)
  lp = lp and lp + alpha * (x - lp) or x
  return { lp = lp, raw = x }
end
```

- **`process(x, t)`** (required) is called for every message that has the
  field; for a buffered field (a chunk of samples, marked from the Sources
  tree), once per sample, each with its own `t`.
  - `x` is the field's value: a number, a boolean, a string, an array of
    numbers, or a matrix (an array of rows). Arrays are 1-based: `x[1]` is the
    element the Sources tree calls `[0]`.
  - `t` is the sample time in seconds, from the topic's time base: UTC seconds
    since the epoch for the MADS timecode.
- **`accepts`** (optional) is a kind, or a list of kinds: `"number"`,
  `"bool"`, `"string"`, `"array"`, `"matrix"`. The Run script menu offers the
  script only on fields of those kinds. Without it, on every field.
- **What `process` returns** becomes one message of the output topic, at time
  `t`:
  - a table with named fields: one keypath per field, e.g. `/~out/lp`;
  - anything else (a number, a boolean, a string, an array): `/~out/value`;
  - `nil`: nothing. Use it to decimate, or to emit only now and then.
- **State**: variables outside `process` keep their values between calls (filter
  states, counters, buffers). Each run has its own copy.
- **Settings** such as a filter constant or a window length go at the top of
  the script, as in the examples.
- **`print(...)`** shows its last line under the run in the Scripts panel
  (the dashboard's own output is discarded when it runs detached). Handy for
  debugging; a script printing on every message just shows the latest.
- **Available**: the base functions, `math`, `string`, `table`, `os.clock`,
  `os.time`, and `dash` (below). **Not available**: files (`io`, `dofile`),
  processes (`os.execute`), modules (`require`).
- **Limits**: an error in `process`, or a call longer than about a million Lua
  instructions, stops that run and shows the message in the Scripts panel.
  Tick the run again to restart it; **x** (or **Remove** on its `~` topic in
  Sources) removes the run and its data. Saving the file reloads the script and
  restarts its runs.

## Several inputs

```lua
inputs = {"a", "b"}            -- one argument of process() per name, then t
accepts = "number"             -- applies to every input

function process(a, b, t)
  if dash.input_incomplete() then return nil end
  return a - b
end
```

Right-click the field for the first input, choose **Run script ▸ \<script\>**,
and pick the other fields, of the same topic. `process` gets the values of one
message (for buffered fields: of one sample time). A field the message does not
have, or that is `null`, is `nil`, so check before computing with it: an error
stops the run. There is no call when all are missing.

## The `dash` library

| Function | Returns |
|----------|---------|
| `dash.fft(t, v)` | The amplitude spectrum of samples `v` taken at times `t`, as the Spectrum view computes it: `{ f = {...}, amp = {...} }` (frequency in Hz, amplitude). |
| `dash.acf(t, v [, maxlag])` | The normalised autocorrelation of `v` (1 at lag 0) for lags 0 to `maxlag` samples (default: half the samples, at most all but one): `{ lag = {...}, r = {...} }`, with `lag` in seconds from the mean sample period of `t`. `nil` if `v` has fewer than 2 samples or is constant. |
| `dash.window(n)` | A window of the last `n` samples (time, value): adding one drops the oldest. Methods: `w:push(t, v)` adds a sample; `w:full()` is true once it holds `n`; `w:size()` (or `#w`) is how many it holds; `w:count()` is how many were ever pushed (to act every k samples); `w:times()` and `w:values()` return them as arrays, oldest first; `w:clear()` empties it. Values can be anything, such as numbers or whole arrays. |
| `dash.quat_to_euler(q)` | `roll, pitch, yaw` in degrees (three values) from the quaternion `q = {qw, qx, qy, qz}`, normalised first. Convention: yaw about z, then pitch about y, then roll about x. |
| `dash.euler_to_quat(roll, pitch, yaw)` | The inverse: the unit quaternion `{qw, qx, qy, qz}` from angles in degrees. Use `math.deg` and `math.rad` for radians. |
| `dash.window_width` | Not a function: the timeline window, in seconds, as set in the dashboard (`0` when it is *all*). A run that reads it restarts whenever the window changes, so it can size its buffers at the top of the script, e.g. `sig.stats{n = ...}` for statistics over the window. |
| `dash.input_incomplete()` | `true` when an input of the current call is `nil` (see *Several inputs*). |
| `dash.parse_iso_date(s)` | The ISO 8601 date-time `s` (`2024-06-01T12:34:56.789Z`, `+02:00` style offsets, no zone = UTC) as UTC seconds since the epoch, or `nil` if `s` is not one. A script run on a `$date` field gets that string. |

For `dash.fft` and `dash.acf`, `t` and `v` are arrays of numbers of equal length; anything else is an error.

```lua
-- spectrum of the last 128 samples, every 16 samples
accepts = "number"
local w = dash.window(128)
function process(x, t)
  w:push(t, x)
  if not w:full() or w:count() % 16 ~= 0 then return nil end
  local s = dash.fft(w:times(), w:values())
  return { spectrum = { x = s.f, y = s.amp } }  -- plot it in an XY curve view
end
```

## The examples

| Script | Run it on | Computes | View |
|--------|-----------|----------|------|
| `smooth.lua` | a number or an array | `lp`, the low-pass filtered value, and `d`, its time derivative | Time series |
| `euler.lua` | a quaternion `[qw, qx, qy, qz]` or a pose `[x, y, z, qw, qx, qy, qz]` | `roll`, `pitch`, `yaw` in degrees; for a pose, also `pos` | Time series, XYZ |
| `quaternion.lua` | `[roll, pitch, yaw]` in degrees | the quaternion `q`, and `pose` at the origin | XYZ, Time series |
| `spectrogram.lua` | a number | `waterfall`: the last 64 spectra of 128 samples, as rows | Heatmap |
| `fft_curve.lua` | a number | `spectrum`, as `{x, y}` | XY curve |
| `autocorr.lua` | a number | `acf`, the autocorrelation against the lag in seconds, as `{x, y}` | XY curve |
| `difference.lua` | two numbers of one topic | `value`, the first minus the second | Time series |
| `state_code.lua` | a string | `code`, the state as a number, and `seconds` spent in it | Time series, Histogram |
| `window_stats.lua` | a number or an array | `mean`, `std`, `min`, `max`, `rms` over the timeline window (`sig.stats{n}`, with `n` from the measured sample rate) | Time series, Readout |
| `timestep.lua` | any field | `dt`, the time since the previous sample, and its `mean`, `stddev`, `min`, `max`, quartiles `q1` and `q3`, and the mean `rate` in Hz over the timeline window | Time series, Readout |
