#include "script/script_host.hpp"

#include "net/receiver.hpp" // prefix_path

#include "ui/layout.hpp"
#include "ui/views/spectrum_view.hpp"

extern "C" {
#include "lauxlib.h"
#include "lua.h"
#include "lualib.h"
}
#include <siglua/siglua.h>

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <ctime>
#include <fstream>
#include <map>
#include <sstream>
#include <tuple>

namespace fs = std::filesystem;
using nlohmann::json;

namespace mads_dash::script {
namespace {

constexpr int kHookEvery = 1000;
constexpr std::intptr_t kBudget = 1000000;
constexpr int kMaxDepth = 32;

// Lua errors longjmp over C++ frames, skipping destructors: to_json() never
// raises (it holds json/string locals). push_json() holds none.
void push_json(lua_State *L, const json &j) {
  luaL_checkstack(L, 4, "JSON too deep");
  if (j.is_object()) {
    lua_createtable(L, 0, static_cast<int>(j.size()));
    for (auto it = j.begin(); it != j.end(); ++it) {
      push_json(L, it.value());
      lua_setfield(L, -2, it.key().c_str());
    }
  } else if (j.is_array()) {
    lua_createtable(L, static_cast<int>(j.size()), 0);
    lua_Integer i = 1;
    for (const auto &e : j) {
      push_json(L, e);
      lua_rawseti(L, -2, i++);
    }
  } else if (j.is_boolean()) {
    lua_pushboolean(L, j.get<bool>());
  } else if (j.is_number_integer()) {
    lua_pushinteger(L, j.get<std::int64_t>());
  } else if (j.is_number()) {
    lua_pushnumber(L, j.get<double>());
  } else if (j.is_string()) {
    const auto &s = j.get_ref<const std::string &>();
    lua_pushlstring(L, s.data(), s.size());
  } else {
    lua_pushnil(L);
  }
}

json to_json(lua_State *L, int i, int depth = 0) {
  switch (lua_type(L, i)) {
  case LUA_TBOOLEAN:
    return lua_toboolean(L, i) != 0;
  case LUA_TNUMBER:
    return lua_isinteger(L, i) ? json(lua_tointeger(L, i))
                               : json(lua_tonumber(L, i));
  case LUA_TSTRING: {
    std::size_t n;
    const char *s = lua_tolstring(L, i, &n);
    return std::string(s, n);
  }
  case LUA_TTABLE:
    break;
  default:
    return nullptr;
  }
  if (depth > kMaxDepth || !lua_checkstack(L, 5))
    return nullptr; // too deep (a cycle?): dropped, as the Store skips null
  i = lua_absindex(L, i);
  const auto n = static_cast<lua_Integer>(lua_rawlen(L, i));
  std::size_t keys = 0;
  for (lua_pushnil(L); lua_next(L, i); lua_pop(L, 1))
    ++keys;
  if (static_cast<std::size_t>(n) == keys) { // sequence (or empty)
    json a = json::array();
    for (lua_Integer k = 1; k <= n; ++k) {
      lua_rawgeti(L, i, k);
      a.push_back(to_json(L, -1, depth + 1));
      lua_pop(L, 1);
    }
    return a;
  }
  json o = json::object();
  for (lua_pushnil(L); lua_next(L, i); lua_pop(L, 1)) {
    const int kt = lua_type(L, -2);
    if (kt != LUA_TSTRING && kt != LUA_TNUMBER)
      continue;
    lua_pushvalue(L, -2); // a copy: tolstring would confuse lua_next
    std::size_t len;
    const char *s = lua_tolstring(L, -1, &len);
    const std::string key(s, len);
    lua_pop(L, 1);
    o[key] = to_json(L, -1, depth + 1);
  }
  return o;
}

// Registry flag: an argument of the current call is nil.
constexpr const char *kIncomplete = "dash.incomplete";

struct Call {
  const std::vector<json> *x; ///< one per input, null = missing
  double t;
  json *out;
  bool *has;
};

int run_process(lua_State *L) {
  auto *c = static_cast<Call *>(lua_touserdata(L, 1));
  lua_getglobal(L, "process");
  const int n = static_cast<int>(c->x->size());
  luaL_checkstack(L, n + 1, "too many inputs");
  bool incomplete = false;
  for (const json &x : *c->x) {
    incomplete = incomplete || x.is_null();
    push_json(L, x);
  }
  lua_pushboolean(L, incomplete);
  lua_setfield(L, LUA_REGISTRYINDEX, kIncomplete);
  lua_pushnumber(L, c->t);
  lua_call(L, n + 1, 1);
  if (lua_isnil(L, -1))
    return 0;
  *c->out = to_json(L, -1);
  if (!c->out->is_object()) // a value or an array: one field, `value`
    *c->out = json{{"value", std::move(*c->out)}};
  *c->has = true;
  return 0;
}

// Instruction budget: a runaway script must not freeze the UI thread.
void budget_hook(lua_State *L, lua_Debug *) {
  auto &n = *static_cast<std::intptr_t *>(lua_getextraspace(L));
  n += kHookEvery;
  if (n > kBudget)
    luaL_error(L, "instruction budget exceeded");
}

// Pops the error message of a failed pcall.
std::string pop_error(lua_State *L) {
  const char *m = lua_tostring(L, -1);
  std::string s = m ? m : "error object is not a string";
  lua_pop(L, 1);
  return s;
}

int pcall_budget(lua_State *L, int nargs) {
  *static_cast<std::intptr_t *>(lua_getextraspace(L)) = 0;
  return lua_pcall(L, nargs, 0, 0);
}

int os_clock(lua_State *L) {
  lua_pushnumber(L, static_cast<double>(std::clock()) / CLOCKS_PER_SEC);
  return 1;
}

int os_time(lua_State *L) {
  lua_pushinteger(L, static_cast<lua_Integer>(std::time(nullptr)));
  return 1;
}

// Raises unless arguments 1 and 2 are arrays of numbers of equal length.
// Call it before creating any C++ object: Lua errors skip destructors.
void check_series(lua_State *L) {
  for (int a = 1; a <= 2; ++a) {
    luaL_checktype(L, a, LUA_TTABLE);
    for (lua_Integer k = 1; k <= static_cast<lua_Integer>(lua_rawlen(L, a));
         ++k) {
      lua_rawgeti(L, a, k);
      if (lua_type(L, -1) != LUA_TNUMBER)
        luaL_argerror(L, a, "numbers expected");
      lua_pop(L, 1);
    }
  }
  if (lua_rawlen(L, 1) != lua_rawlen(L, 2))
    luaL_error(L, "t and v must have the same length");
}

// Argument `a`, already checked by check_series().
std::vector<double> numbers(lua_State *L, int a) {
  std::vector<double> v(lua_rawlen(L, a));
  for (std::size_t k = 0; k < v.size(); ++k) {
    lua_rawgeti(L, a, static_cast<lua_Integer>(k + 1));
    v[k] = lua_tonumber(L, -1);
    lua_pop(L, 1);
  }
  return v;
}

// Pushes the table {n1 = {a...}, n2 = {b...}}.
void push_columns(lua_State *L, const char *n1, const std::vector<double> &a,
                  const char *n2, const std::vector<double> &b) {
  lua_createtable(L, 0, 2);
  for (const auto *col : {&a, &b}) {
    lua_createtable(L, static_cast<int>(col->size()), 0);
    for (std::size_t k = 0; k < col->size(); ++k) {
      lua_pushnumber(L, (*col)[k]);
      lua_rawseti(L, -2, static_cast<lua_Integer>(k + 1));
    }
    lua_setfield(L, -2, col == &a ? n1 : n2);
  }
}

// dash.fft(t, v): amplitude spectrum, as the Spectrum view: {f, amp}.
int dash_fft(lua_State *L) {
  check_series(L);
  ui::Spectrum s;
  s = ui::spectrum(numbers(L, 1), numbers(L, 2));
  push_columns(L, "f", s.f, "amp", s.amp);
  return 1;
}

struct Acf {
  std::vector<double> lag, r;
};

// Normalised autocorrelation of `v` (1 at lag 0) for lags 0..maxlag samples;
// the lag in seconds uses the mean sample period of `t`. Empty when `v` is
// shorter than 2 or constant (undefined).
Acf acf(const std::vector<double> &t, const std::vector<double> &v,
        std::size_t maxlag) {
  const std::size_t n = v.size();
  if (n < 2)
    return {};
  maxlag = std::min(maxlag, n - 1);
  double mean = 0;
  for (double x : v)
    mean += x;
  mean /= static_cast<double>(n);
  std::vector<double> d(n);
  double r0 = 0;
  for (std::size_t i = 0; i < n; ++i) {
    d[i] = v[i] - mean;
    r0 += d[i] * d[i];
  }
  if (r0 == 0)
    return {};
  const double dt = (t[n - 1] - t[0]) / static_cast<double>(n - 1);
  Acf a;
  for (std::size_t k = 0; k <= maxlag; ++k) {
    double s = 0;
    for (std::size_t i = 0; i + k < n; ++i)
      s += d[i] * d[i + k];
    a.lag.push_back(static_cast<double>(k) * dt);
    a.r.push_back(s / r0);
  }
  return a;
}

// dash.acf(t, v [, maxlag]): autocorrelation, {lag, r}; nil if undefined.
int dash_acf(lua_State *L) {
  check_series(L);
  const auto n = static_cast<lua_Integer>(lua_rawlen(L, 1));
  const lua_Integer maxlag = luaL_optinteger(L, 3, n / 2);
  luaL_argcheck(L, maxlag >= 0, 3, "must not be negative");
  Acf a;
  a = acf(numbers(L, 1), numbers(L, 2), static_cast<std::size_t>(maxlag));
  if (a.r.empty())
    lua_pushnil(L);
  else
    push_columns(L, "lag", a.lag, "r", a.r);
  return 1;
}

// dash.parse_iso_date(s): ISO 8601 date-time to UTC seconds since the epoch,
// as for `$date` time fields; nil if `s` is not one.
int dash_parse_iso_date(lua_State *L) {
  std::size_t n;
  const char *s =
      luaL_checklstring(L, 1, &n); // may raise: before any C++ object
  const auto t = data::parse_iso8601(std::string(s, n));
  if (t)
    lua_pushnumber(L, *t);
  else
    lua_pushnil(L);
  return 1;
}

// dash.input_incomplete(): whether an input of this call is nil.
int dash_input_incomplete(lua_State *L) {
  lua_getfield(L, LUA_REGISTRYINDEX, kIncomplete);
  lua_pushboolean(L, lua_toboolean(L, -1));
  return 1;
}

// print(...): keeps the last line, for the Scripts panel (the GUI's stdout
// is discarded when it runs detached). Read by take_print().
constexpr const char *kPrintKey = "dash.print";
int dash_print(lua_State *L) {
  const int n = lua_gettop(L); // before buffinit, which pushes a placeholder
  luaL_Buffer b;
  luaL_buffinit(L, &b);
  for (int i = 1; i <= n; ++i) {
    if (i > 1)
      luaL_addchar(&b, '\t');
    luaL_tolstring(L, i, nullptr);
    luaL_addvalue(&b);
  }
  luaL_pushresult(&b);
  lua_setfield(L, LUA_REGISTRYINDEX, kPrintKey);
  return 0;
}

// The line printed since the last call, if any.
void take_print(lua_State *L, std::string &line) {
  lua_getfield(L, LUA_REGISTRYINDEX, kPrintKey);
  std::size_t n;
  if (const char *s = lua_tolstring(L, -1, &n)) {
    line.assign(s, std::min<std::size_t>(n, 1000));
    lua_pushnil(L);
    lua_setfield(L, LUA_REGISTRYINDEX, kPrintKey);
  }
  lua_pop(L, 1);
}

// The parts of `dash` written in Lua; the chunk gets the `dash` table.
constexpr const char *kDashLua = R"lua(
local dash = ...

-- dash.window(n): the last n samples (t, v), oldest dropped; push is O(1).
local W = {}
W.__index = W
function W:push(t, v)
  local i = self._head % self._n + 1
  self._t[i], self._v[i], self._head = t, v, i
  if self._size < self._n then self._size = self._size + 1 end
  self._count = self._count + 1
end
function W:size() return self._size end
W.__len = W.size
function W:full() return self._size == self._n end
function W:count() return self._count end
function W:clear() self._head, self._size = 0, 0 end
local function ordered(self, src) -- oldest first
  local out, n = {}, self._n
  local first = (self._head - self._size) % n
  for k = 1, self._size do out[k] = src[(first + k - 1) % n + 1] end
  return out
end
function W:times() return ordered(self, self._t) end
function W:values() return ordered(self, self._v) end
function dash.window(n)
  n = math.tointeger(n)
  if not n or n < 1 then error("dash.window: n must be a positive integer", 2) end
  return setmetatable({_n = n, _t = {}, _v = {}, _head = 0, _size = 0,
                       _count = 0}, W)
end

-- Rotations, in degrees: yaw about z, then pitch about y, then roll about x.
local deg, rad = 180 / math.pi, math.pi / 180

function dash.quat_to_euler(q)
  if type(q) ~= "table" or #q ~= 4 then
    error("dash.quat_to_euler: q must be {qw, qx, qy, qz}", 2)
  end
  local w, x, y, z = q[1], q[2], q[3], q[4]
  local n = math.sqrt(w * w + x * x + y * y + z * z)
  if n == 0 then error("dash.quat_to_euler: zero quaternion", 2) end
  w, x, y, z = w / n, x / n, y / n, z / n
  local s = math.max(-1, math.min(1, 2 * (w * y - z * x)))
  return math.atan(2 * (w * x + y * z), 1 - 2 * (x * x + y * y)) * deg,
         math.asin(s) * deg,
         math.atan(2 * (w * z + x * y), 1 - 2 * (y * y + z * z)) * deg
end

function dash.euler_to_quat(roll, pitch, yaw)
  if type(roll) ~= "number" or type(pitch) ~= "number" or
     type(yaw) ~= "number" then
    error("dash.euler_to_quat: roll, pitch and yaw must be numbers", 2)
  end
  local cr, sr = math.cos(roll * rad / 2), math.sin(roll * rad / 2)
  local cp, sp = math.cos(pitch * rad / 2), math.sin(pitch * rad / 2)
  local cy, sy = math.cos(yaw * rad / 2), math.sin(yaw * rad / 2)
  return {cr * cp * cy + sr * sp * sy, sr * cp * cy - cr * sp * sy,
          cr * sp * cy + sr * cp * sy, cr * cp * sy - sr * sp * cy}
end
)lua";

constexpr const char *kUsesWindow = "dash.uses_window"; // registry flag

// dash.window_width is served here, not stored, so that the host knows which
// runs read it: those restart when the timeline window changes.
int dash_index(lua_State *L) {
  if (lua_type(L, 2) != LUA_TSTRING ||
      std::strcmp(lua_tostring(L, 2), "window_width") != 0)
    return 0;
  lua_pushboolean(L, 1);
  lua_setfield(L, LUA_REGISTRYINDEX, kUsesWindow);
  lua_pushvalue(L, lua_upvalueindex(1));
  return 1;
}

void open_libs(lua_State *L, double window_width) {
  const luaL_Reg libs[] = {{LUA_GNAME, luaopen_base},
                           {LUA_MATHLIBNAME, luaopen_math},
                           {LUA_STRLIBNAME, luaopen_string},
                           {LUA_TABLIBNAME, luaopen_table}};
  for (const auto &l : libs) {
    luaL_requiref(L, l.name, l.func, 1);
    lua_pop(L, 1);
  }
  for (const char *f : {"dofile", "loadfile"}) {
    lua_pushnil(L);
    lua_setglobal(L, f);
  }
  lua_pushcfunction(L, dash_print);
  lua_setglobal(L, "print");
  const luaL_Reg os[] = {
      {"clock", os_clock}, {"time", os_time}, {nullptr, nullptr}};
  luaL_newlib(L, os);
  lua_setglobal(L, "os");
  const luaL_Reg dash[] = {{"fft", dash_fft},
                           {"acf", dash_acf},
                           {"parse_iso_date", dash_parse_iso_date},
                           {"input_incomplete", dash_input_incomplete},
                           {nullptr, nullptr}};
  luaL_newlib(L, dash);
  if (luaL_loadbuffer(L, kDashLua, std::strlen(kDashLua), "=dash") ||
      (lua_pushvalue(L, -2), lua_pcall(L, 1, 0, 0)))
    lua_pop(L, 1); // cannot fail (tested); without it `dash` lacks those
  lua_createtable(L, 0, 1); // metatable
  lua_pushnumber(L, window_width);
  lua_pushcclosure(L, dash_index, 1);
  lua_setfield(L, -2, "__index");
  lua_setmetatable(L, -2);
  lua_setglobal(L, "dash");
  luaL_requiref(L, "sig", luaopen_siglua, 1);
  lua_pop(L, 1);
}

// Compiles and runs the chunk, reads `accepts` and `inputs`; returns an error
// or "".
std::string init(lua_State *L, const std::string &name,
                 const std::string &source, std::vector<data::Kind> &accepts,
                 std::vector<std::string> &inputs, double window_width) {
  const std::string file = name + ".lua";
  open_libs(L, window_width);
  lua_sethook(L, budget_hook, LUA_MASKCOUNT, kHookEvery);
  if (luaL_loadbuffer(L, source.data(), source.size(), ("@" + file).c_str()) ||
      pcall_budget(L, 0))
    return pop_error(L);
  lua_getglobal(L, "topics");
  const bool old_style = !lua_isnil(L, -1);
  lua_pop(L, 1);
  if (old_style) // scripts written before bindings: say what changed
    return file + ": `topics` is no longer used. Remove it, take the value as "
                  "process(x, t), and run the script on a field from the "
                  "Sources tree (right-click > Run script)";
  lua_getglobal(L, "process");
  const bool has_process = lua_isfunction(L, -1);
  lua_pop(L, 1);
  if (!has_process)
    return file + ": no process() function";
  lua_getglobal(L, "inputs");
  if (!lua_isnil(L, -1)) {
    const lua_Integer n =
        lua_istable(L, -1) ? static_cast<lua_Integer>(lua_rawlen(L, -1)) : 0;
    for (lua_Integer k = 1; k <= n; ++k) {
      lua_rawgeti(L, -1, k);
      if (lua_type(L, -1) == LUA_TSTRING)
        inputs.emplace_back(lua_tostring(L, -1));
      lua_pop(L, 1);
    }
    if (n == 0 || static_cast<lua_Integer>(inputs.size()) != n)
      return file + ": inputs must be a list of names, such as {\"a\", \"b\"}";
  }
  lua_pop(L, 1);
  lua_getglobal(L, "accepts");
  if (lua_type(L, -1) == LUA_TSTRING) { // a single kind: wrap it
    lua_createtable(L, 1, 0);
    lua_insert(L, -2);
    lua_rawseti(L, -2, 1);
  }
  std::string err;
  if (lua_istable(L, -1)) {
    static const std::pair<const char *, data::Kind> kinds[] = {
        {"number", data::Kind::Number},
        {"bool", data::Kind::Bool},
        {"string", data::Kind::String},
        {"array", data::Kind::Array},
        {"matrix", data::Kind::Matrix}};
    for (lua_Integer k = 1; k <= static_cast<lua_Integer>(lua_rawlen(L, -1));
         ++k) {
      lua_rawgeti(L, -1, k);
      const char *s = lua_type(L, -1) == LUA_TSTRING ? lua_tostring(L, -1) : "";
      const auto it =
          std::find_if(std::begin(kinds), std::end(kinds), [&](const auto &e) {
            return e.first == std::string(s);
          });
      if (it == std::end(kinds))
        err = file + ": accepts: unknown kind '" + s +
              "' (number, bool, string, array, matrix)";
      else
        accepts.push_back(it->second);
      lua_pop(L, 1);
    }
  } else if (!lua_isnil(L, -1)) {
    err = file + ": accepts must be a kind or a list of kinds";
  }
  lua_pop(L, 1);
  return err;
}

} // namespace

bool Script::accepts_kind(data::Kind k) const {
  if (k == data::Kind::Other)
    return false;
  return accepts.empty() || std::ranges::find(accepts, k) != accepts.end();
}

const Script *ScriptHost::find(const std::string &name) const {
  const Script *found = nullptr;
  for (const auto &s : _scripts)
    if (s.name == name && (!found || (s.ok() && !found->ok())))
      found = &s;
  return found;
}

Script *ScriptHost::find_path(const fs::path &path) {
  auto it = std::find_if(_scripts.begin(), _scripts.end(),
                         [&](const Script &s) { return s.path == path; });
  return it == _scripts.end() ? nullptr : &*it;
}

void ScriptHost::load(const std::string &name, const std::string &source,
                      const fs::path &path) {
  Script s;
  s.name = name;
  s.path = path;
  s.source = source;
  const auto clash =
      std::find_if(_scripts.begin(), _scripts.end(), [&](const Script &o) {
        return o.name == name && o.path != path && o.ok();
      });
  if (clash != _scripts.end()) {
    s.error = name + ".lua: name already used by " + clash->path.string();
  } else {
    std::unique_ptr<lua_State, decltype(&lua_close)> L(luaL_newstate(),
                                                       lua_close);
    s.error = init(L.get(), name, source, s.accepts, // a probe: checks only
                   s.inputs, _window_width);
  }
  Script *old = path.empty() ? nullptr : find_path(path);
  if (path.empty()) // loaded from a string: replaces the one of that name
    for (auto &o : _scripts)
      if (o.name == name && o.path.empty())
        old = &o;
  const Script *loaded;
  if (old) {
    *old = std::move(s);
    loaded = old;
  } else {
    _scripts.push_back(std::move(s));
    std::sort(_scripts.begin(), _scripts.end(),
              [](const Script &a, const Script &b) {
                return std::tie(a.path, a.name) < std::tie(b.path, b.name);
              });
    loaded = path.empty() ? find(name) : find_path(path);
  }
  // restart the bindings that run this script (not when it lost a clash)
  if (find(name) == loaded)
    for (auto &b : _bindings)
      if (b.script == name)
        start(b);
}

void ScriptHost::start(Binding &b) {
  b.L.reset();
  b.calls = 0;
  b.total_us = 0;
  b.printed.clear();
  const Script *s = find(b.script);
  if (!s) {
    b.error = b.script + ".lua not found in the script folders";
    return;
  }
  if (!s->ok()) {
    b.error = b.script + ".lua does not load (see its error)";
    return;
  }
  const std::size_t takes = std::max<std::size_t>(s->inputs.size(), 1);
  if (takes != 1 + b.more_inputs.size()) { // the script changed
    b.error = b.script + ".lua takes " + std::to_string(takes) +
              " input(s), this run has " +
              std::to_string(1 + b.more_inputs.size()) +
              ": remove it and run the script again";
    return;
  }
  std::shared_ptr<lua_State> L(luaL_newstate(), lua_close);
  std::vector<data::Kind> accepts;
  std::vector<std::string> inputs;
  b.error =
      init(L.get(), s->name, s->source, accepts, inputs, _window_width);
  take_print(L.get(), b.printed); // from the script's top level
  if (b.error.empty())
    b.L = std::move(L);
}

void ScriptHost::scan(const std::vector<fs::path> &dirs) {
  std::vector<fs::path> seen;
  for (const auto &dir : dirs) {
    std::error_code ec;
    if (!fs::is_directory(dir, ec))
      continue;
    for (fs::directory_iterator it(dir, ec), end; !ec && it != end;
         it.increment(ec)) {
      std::error_code e;
      const fs::path p = it->path();
      if (p.extension() != ".lua" || !it->is_regular_file(e))
        continue;
      seen.push_back(p);
      const auto mtime = fs::last_write_time(p, e);
      if (e)
        continue;
      const Script *s = find_path(p);
      if (s && s->mtime == mtime && s->ok())
        continue;
      std::ifstream in(p, std::ios::binary);
      std::ostringstream src;
      src << in.rdbuf();
      load(p.stem().string(), src.str(), p);
      find_path(p)->mtime = mtime;
    }
  }
  const auto gone = std::erase_if(_scripts, [&](const Script &s) {
    return !s.path.empty() &&
           std::find(seen.begin(), seen.end(), s.path) == seen.end();
  });
  if (gone) // stop the bindings whose script went away
    for (auto &b : _bindings)
      if (!find(b.script))
        start(b);
}

std::string ScriptHost::output_error(const std::string &output) const {
  if (output.size() < 2 || output[0] != '~')
    return "the name must start with ~ and have more after it";
  if (output.find_first_of("/[]") != std::string::npos)
    return "the name cannot hold /, [ or ]";
  if (std::ranges::any_of(_bindings,
                          [&](const Binding &b) { return b.output == output; }))
    return output + " is already used";
  return {};
}

std::string ScriptHost::default_output(const std::string &script,
                                       const std::string &input) const {
  std::string base = "~" + script + ":";
  for (char c : input.substr(1)) // "/topic/a[0]" -> "topic.a.0"
    if (c == '/' || c == '[')
      base += '.';
    else if (c != ']')
      base += c;
  std::string name = base;
  for (int n = 2; !output_error(name).empty(); ++n)
    name = base + "-" + std::to_string(n);
  return name;
}

std::string ScriptHost::bind(const std::string &script,
                             const std::string &input,
                             const std::string &output, bool enabled,
                             const std::vector<std::string> &more_inputs) {
  if (auto err = output_error(output); !err.empty())
    return err;
  Binding b;
  b.script = script;
  b.input = input;
  b.more_inputs = more_inputs;
  b.output = output;
  b.enabled = enabled;
  start(b);
  _bindings.push_back(std::move(b));
  return {};
}

void ScriptHost::unbind(const std::string &output) {
  std::erase_if(_bindings,
                [&](const Binding &b) { return b.output == output; });
}

void ScriptHost::set_window_width(double seconds) {
  if (seconds == _window_width)
    return;
  _window_width = seconds;
  for (auto &b : _bindings) {
    if (!b.L)
      continue;
    lua_getfield(b.L.get(), LUA_REGISTRYINDEX, kUsesWindow);
    const bool uses = lua_toboolean(b.L.get(), -1);
    lua_pop(b.L.get(), 1);
    if (uses)
      start(b);
  }
}

void ScriptHost::set_enabled(const std::string &output, bool on) {
  for (auto &b : _bindings)
    if (b.output == output) {
      if (on && !b.enabled)
        start(b); // fresh state, error cleared (if the script loads)
      b.enabled = on;
    }
}

void ScriptHost::on_message(const data::Message &msg, double t,
                            std::vector<data::Message> &out,
                            const data::Store &store) {
  // topics may hold '/': match the keypath prefix, not its first component
  const std::string prefix = "/" + msg.topic;
  const auto in_topic = [&](const std::string &k) {
    return k.size() > prefix.size() && k.starts_with(prefix) &&
           (k[prefix.size()] == '/' || k[prefix.size()] == '[');
  };
  // The values of one binding, by sample time (and its repetition, as a time
  // field may repeat a time).
  struct Rows {
    Binding *b;
    std::vector<std::string> paths;
    std::vector<std::map<double, int>> seen;
    std::map<std::pair<double, int>, std::vector<json>> x;
  };
  std::vector<Rows> runs;
  if (!msg.topic.starts_with('~'))
    for (auto &b : _bindings) {
      if (!b.enabled || !b.L)
        continue;
      std::vector<std::string> paths{b.input};
      paths.insert(paths.end(), b.more_inputs.begin(), b.more_inputs.end());
      if (std::ranges::none_of(paths, in_topic))
        continue;
      const std::size_t n = paths.size();
      runs.push_back(
          {&b, std::move(paths), std::vector<std::map<double, int>>(n), {}});
    }
  if (runs.empty())
    return;
  // keypaths exactly as the Store (and so the Sources tree) names them
  store.samples(msg, t,
                [&](const std::string &path, const json &x, double ts) {
                  for (auto &r : runs)
                    for (std::size_t i = 0; i < r.paths.size(); ++i) {
                      if (r.paths[i] != path)
                        continue;
                      auto &row = r.x[{ts, r.seen[i][ts]++}];
                      row.resize(r.paths.size());
                      row[i] = x;
                    }
                });
  for (auto &r : runs) {
    Binding &b = *r.b;
    lua_State *L = b.L.get();
    for (const auto &[key, values] : r.x) {
      json payload;
      bool has = false;
      Call call{&values, key.first, &payload, &has};
      const auto t0 = std::chrono::steady_clock::now();
      lua_pushcfunction(L, run_process);
      lua_pushlightuserdata(L, &call);
      const int rc = pcall_budget(L, 1);
      ++b.calls;
      b.total_us += std::chrono::duration<double, std::micro>(
                        std::chrono::steady_clock::now() - t0)
                        .count();
      take_print(L, b.printed);
      if (rc) {
        b.error = pop_error(L);
        b.enabled = false;
        break;
      }
      if (has)
        out.push_back({b.output, std::move(payload), key.first});
    }
  }
}

fs::path folders_file() {
  return ui::session_file().parent_path() / "script_folders.json";
}

fs::path default_scripts_dir() {
  return net::prefix_path("share/mads-dashboard/scripts",
                          MADS_DASH_DEFAULT_SCRIPTS_DIR);
}

std::vector<fs::path> load_script_folders() {
  const fs::path def = default_scripts_dir();
  std::vector<fs::path> dirs{def}; // always listed, first
  try {
    for (const auto &d : ui::load_layout_file(folders_file()))
      if (d.is_string() && fs::path(d.get<std::string>()) != def)
        dirs.emplace_back(d.get<std::string>());
  } catch (const std::exception &) { // missing or broken: the default only
  }
  return dirs;
}

void save_script_folders(const std::vector<fs::path> &dirs) {
  json j = json::array();
  const fs::path def = default_scripts_dir();
  for (const auto &d : dirs)
    if (d != def) // implied: storing it would pin today's install prefix
      j.push_back(d.string());
  ui::save_layout_file(folders_file(), j); // throws on I/O errors
}

} // namespace mads_dash::script
