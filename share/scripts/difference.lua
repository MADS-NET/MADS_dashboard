-- Difference of two numbers of the same message, a - b. Run it on a, then pick
-- b. Show value in a Time series view.
--
-- See https://mads-net.github.io/guides/dashboard.html for dashboard
-- documentation.

inputs = {"a", "b"}
accepts = "number"

function process(a, b, t)
  if dash.input_incomplete() then return nil end -- a or b not in this message
  return a - b
end
