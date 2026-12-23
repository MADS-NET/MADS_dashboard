-- Roll/pitch/yaw in degrees to a quaternion, the inverse of euler.lua. Run it
-- on a 3-element array {roll, pitch, yaw}. Returns q = {qw, qx, qy, qz} and
-- pose = {0, 0, 0, qw, qx, qy, qz}: add pose to an XYZ view to see the
-- rotation as body axes.
-- 
-- See https://pbosetti.github.io/siglua for SigLua library documentation.
-- See https://mads-net.github.io/guides/dashboard.html for dashboard 
-- documentation.
-- See the plugin https://github.com/mads-net/lua_plugin for how to convert the 
-- script into an agent

accepts = "array"

function process(a)
  if #a ~= 3 then return nil end
  local q = dash.euler_to_quat(a[1], a[2], a[3])
  return {q = q, pose = {0, 0, 0, q[1], q[2], q[3], q[4]}}
end
