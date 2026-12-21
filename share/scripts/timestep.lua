-- calculate time distance with the previous sample

local last_t = 0
local s = sig.stats()

function process(x, t)
  if last_t == 0 then
    last_t = t
    return 
  end
  local dt = t - last_t
  last_t = t
  if dt == 0 then
    return
  end
  s:push(dt)
  return {dt = dt, mean = s:mean(), stddev = s:std(), min = s:min(), max = s:max()}
end
