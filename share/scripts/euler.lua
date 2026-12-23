-- Quaternion to roll/pitch/yaw in degrees. Run it on a 4-element array
-- {qw, qx, qy, qz}, or on a 7-element pose {x, y, z, qw, qx, qy, qz} (then
-- the position comes out as pos too). Use a Time series (roll, pitch, yaw)
-- or an XYZ view (pos).
-- 
-- See https://pbosetti.github.io/siglua for SigLua library documentation.
-- See https://mads-net.github.io/guides/dashboard.html for dashboard 
-- documentation.
-- See the plugin https://github.com/mads-net/lua_plugin for how to convert the 
-- script into an agent

accepts = "array"

function process(p)
  if #p ~= 4 and #p ~= 7 then return nil end
  local o = #p == 7 and 3 or 0 -- where the quaternion starts
  local roll, pitch, yaw =
    dash.quat_to_euler({p[o + 1], p[o + 2], p[o + 3], p[o + 4]})
  return {
    roll = roll, pitch = pitch, yaw = yaw,
    pos = o == 3 and {p[1], p[2], p[3]} or nil,
  }
end
