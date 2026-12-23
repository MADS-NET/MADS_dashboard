-- Statistics of a number, or of each element of an array, over the timeline
-- window: mean, std, min, max and rms of the last dash.window_width seconds.
-- The run restarts when the window changes. With the window set to "all",
-- the statistics are over every sample since the start.
-- Plot them in a Time series or a Readout.
-- 
-- See https://pbosetti.github.io/siglua for SigLua library documentation.
-- See https://mads-net.github.io/guides/dashboard.html for dashboard 
-- documentation.
-- See the plugin https://github.com/mads-net/lua_plugin for how to convert the 
-- script into an agent

accepts = {"number", "array"}

local probe = 20 -- samples used to measure the sample rate
local st, t0, k

function process(x, t)
  if not st then
    if dash.window_width == 0 then
      st = sig.stats() -- cumulative
    else -- sig.stats{n} wants samples: n = window * sample rate
      t0, k = t0 or t, (k or 0) + 1
      if k < probe or t <= t0 then return nil end
      local fs = (k - 1) / (t - t0)
      st = sig.stats{n = math.max(2, math.floor(dash.window_width * fs + 0.5))}
    end
  end
  st:push(x)
  return {mean = st:mean(), std = st:std(), min = st:min(), max = st:max(),
          rms = st:rms()}
end
