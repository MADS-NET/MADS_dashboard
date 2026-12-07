-- A state string to a number, and the seconds spent in the current state.
-- Use a Time series, or a Histogram of code.
accepts = "string"

-- Fixed codes, if you want them (e.g. {idle = 0, run = 1, hold = 2}); other
-- states get the next free code, in order of appearance.
local codes = {}
local next_code = 0
for _, c in pairs(codes) do next_code = math.max(next_code, c + 1) end
local last, since

function process(s, t)
  if codes[s] == nil then codes[s], next_code = next_code, next_code + 1 end
  if s ~= last then last, since = s, t end
  return {code = codes[s], seconds = t - since}
end
