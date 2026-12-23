-- Amplitude spectrum of a number over its last 128 samples, refreshed every
-- 16 samples. Show spectrum in an XY curve view.
-- 
-- See https://pbosetti.github.io/siglua for SigLua library documentation.
-- See https://mads-net.github.io/guides/dashboard.html for dashboard 
-- documentation.
-- See the plugin https://github.com/mads-net/lua_plugin for how to convert the 
-- script into an agent

accepts = "number"

local N, EVERY = 128, 16
local w = dash.window(N)

function process(x, t)
  w:push(t, x)
  if not w:full() or w:count() % EVERY ~= 0 then return nil end
  local s = dash.fft(w:times(), w:values())
  return {spectrum = {x = s.f, y = s.amp}}
end
