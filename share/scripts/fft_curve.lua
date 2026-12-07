-- Amplitude spectrum of a number over its last 128 samples, refreshed every
-- 16 samples. Show spectrum in an XY curve view.
accepts = "number"

local N, EVERY = 128, 16
local w = dash.window(N)

function process(x, t)
  w:push(t, x)
  if not w:full() or w:count() % EVERY ~= 0 then return nil end
  local s = dash.fft(w:times(), w:values())
  return {spectrum = {x = s.f, y = s.amp}}
end
