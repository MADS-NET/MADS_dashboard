-- Autocorrelation of a number over its last 128 samples, for lags 0..64
-- samples, refreshed every 16 samples. x is the lag in seconds, y the
-- normalised autocorrelation (1 at lag 0). Show acf in an XY curve view.
-- 
-- See https://pbosetti.github.io/siglua for SigLua library documentation.
-- See https://mads-net.github.io/guides/dashboard.html for dashboard 
-- documentation.
-- See the plugin https://github.com/mads-net/lua_plugin for how to convert the 
-- script into an agent

accepts = "number"

local N, MAXLAG, EVERY = 128, 64, 16
local w = dash.window(N)

function process(x, t)
  w:push(t, x)
  if not w:full() or w:count() % EVERY ~= 0 then return nil end
  local a = dash.acf(w:times(), w:values(), MAXLAG)
  if not a then return nil end -- constant signal: undefined
  return {acf = {x = a.lag, y = a.r}}
end
