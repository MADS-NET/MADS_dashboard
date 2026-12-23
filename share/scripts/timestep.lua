-- Time between consecutive samples of any field: dt, and its mean, stddev,
-- min, max, first and third quartile (q1, q3) over the timeline window, with
-- the mean rate in Hz. The run restarts when the window changes; with the
-- window at "all", the statistics cover every sample since the start, without
-- the quartiles (they need a window). Plot dt in a Time series, the rest in
-- a Readout.
-- 
-- See https://pbosetti.github.io/siglua for SigLua library documentation.
-- See https://mads-net.github.io/guides/dashboard.html for dashboard 
-- documentation.
-- See the plugin https://github.com/mads-net/lua_plugin for how to convert the 
-- script into an agent

local probe = 20        -- intervals measured before sizing the window
local all = sig.stats() -- every interval since the (re)start
local win               -- the last dash.window_width seconds, once sized
local last_t

function process(_, t)
  local dt = last_t and t - last_t
  last_t = t
  if not dt or dt <= 0 then return nil end -- first sample, or not later
  all:push(dt)
  if not win and dash.window_width > 0 and all:count() >= probe then
    -- sig.stats{n} wants samples: n = window / mean interval
    win = sig.stats{n = math.max(2,
      math.floor(dash.window_width / all:mean() + 0.5)), p = {0.25, 0.75}}
  end
  if win then win:push(dt) end
  local s = win or all
  local q = win and win:quantile() or {} -- {q1, q3}; none without a window
  return {dt = dt, mean = s:mean(), stddev = s:std(), min = s:min(),
          max = s:max(), q1 = q[1], q3 = q[2], rate = 1 / s:mean()}
end
