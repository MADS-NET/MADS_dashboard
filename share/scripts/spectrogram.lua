-- Spectrogram of a number: every 16 samples the spectrum of the last 128
-- samples becomes a new row of a 64-row matrix. Show waterfall in a Heatmap.
-- 
-- See https://pbosetti.github.io/siglua for SigLua library documentation.
-- See https://mads-net.github.io/guides/dashboard.html for dashboard 
-- documentation.
-- See the plugin https://github.com/mads-net/lua_plugin for how to convert the 
-- script into an agent

accepts = "number"

local N, EVERY, ROWS = 128, 16, 64
local w, rows = dash.window(N), dash.window(ROWS)

function process(x, t)
  w:push(t, x)
  if not w:full() or w:count() % EVERY ~= 0 then return nil end
  rows:push(t, dash.fft(w:times(), w:values()).amp)
  return {waterfall = rows:values()}
end
