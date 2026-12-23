-- Low-pass filter (alpha 0.1) of a number, or of each element of an array,
-- and the time derivative of the filtered value. Run it on a field (in
-- Sources, right-click > Run script), then plot lp and d in a Time series.
-- 
-- See https://pbosetti.github.io/siglua for SigLua library documentation.
-- See https://mads-net.github.io/guides/dashboard.html for dashboard 
-- documentation.
-- See the plugin https://github.com/mads-net/lua_plugin for how to convert the 
-- script into an agent

accepts = {"number", "array"}

local alpha = 0.1 -- 0..1: smaller is smoother
local lp, prev, prev_t

function process(x, t)
  local v = type(x) == "table" and x or {x}
  if not lp or #lp ~= #v then -- first value (or the size changed): restart
    lp, prev = {table.unpack(v)}, nil
  else
    for i = 1, #v do lp[i] = lp[i] + alpha * (v[i] - lp[i]) end
  end
  local d = {}
  for i = 1, #v do
    d[i] = (prev and t > prev_t) and (lp[i] - prev[i]) / (t - prev_t) or 0
  end
  prev, prev_t = {table.unpack(lp)}, t
  if type(x) == "table" then return {lp = lp, d = d} end
  return {lp = lp[1], d = d[1]}
end
