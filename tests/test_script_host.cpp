#include <doctest/doctest.h>

#include "script/script_host.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <fstream>
#include <map>
#include <numbers>
#include <sstream>

using mads_dash::data::Kind;
using mads_dash::data::Message;
using mads_dash::script::ScriptHost;
using nlohmann::json;
namespace fs = std::filesystem;

namespace {

const char *kIdentity = "function process(x) return x end";
const char *kCounter = "local n = 0\nfunction process() n = n + 1 "
                       "return {n = n} end";

// Feeds one message of `topic` to the bindings.
std::vector<Message> run(ScriptHost &h, const json &payload,
                         const std::string &topic = "a", double t = 1) {
  std::vector<Message> out;
  h.on_message({topic, payload, 42.5}, t, out);
  return out;
}

// A host with script `name` bound to `input`, writing `~<name>`.
ScriptHost host_with(const std::string &name, const std::string &src,
                     const std::string &input = "/a/x") {
  ScriptHost h;
  h.load(name, src);
  REQUIRE(h.bind(name, input, "~" + name).empty());
  return h;
}

struct TempDir {
  fs::path p;
  TempDir() {
    p = fs::temp_directory_path() /
        ("dash_script_test_" +
         std::to_string(
             std::chrono::steady_clock::now().time_since_epoch().count()));
    fs::create_directories(p);
  }
  ~TempDir() {
    std::error_code ec;
    fs::remove_all(p, ec);
  }
};

void write(const fs::path &p, const std::string &s) {
  std::ofstream(p, std::ios::binary) << s;
}

// Makes a scan see the file as changed (mtime resolution can be coarse).
void touch_later(const fs::path &p) {
  fs::last_write_time(p, fs::last_write_time(p) + std::chrono::hours(1));
}

} // namespace

TEST_CASE("values in, JSON out") {
  auto h = host_with("id", kIdentity);
  for (const json &v : {json(3), json(0.25), json(true), json("str"),
                        json({1.5, 2.5, 3.5}), json({{1, 2}, {3, 4}})}) {
    CAPTURE(v);
    const auto out = run(h, {{"x", v}});
    REQUIRE(out.size() == 1);
    CHECK(out[0].payload == json{{"value", v}}); // not an object: `value`
  }
  CHECK(run(h, {{"x", 3}})[0].payload["value"].is_number_integer());
  CHECK(run(h, {{"x", 0.25}})[0].payload["value"].is_number_float());

  auto g = host_with("obj", "function process(x) "
                            "return {a = x, b = {c = 's', d = {x, x}}} end");
  CHECK(run(g, {{"x", 2}})[0].payload ==
        json{{"a", 2}, {"b", {{"c", "s"}, {"d", {2, 2}}}}});
}

TEST_CASE("outputs: nil, topic, time") {
  auto h = host_with("o", "function process(x, t) "
                          "if x < 0 then return nil end return x + t end");
  CHECK(run(h, {{"x", -1}}).empty());
  const auto out = run(h, {{"x", 3}}, "a", 10);
  REQUIRE(out.size() == 1);
  CHECK(out[0].topic == "~o");
  CHECK(out[0].payload == json{{"value", 13.0}});
  CHECK(out[0].recv_time == 10); // the sample time, not the reception
}

TEST_CASE("a binding runs only on its field") {
  ScriptHost h;
  h.load("id", kIdentity);
  for (const char *in : {"/a/x", "/a/arr[1]", "/a/arr", "/a/o/p", "/b/x"})
    REQUIRE(h.bind("id", in, h.default_output("id", in)).empty());
  const auto out =
      run(h, {{"x", 1}, {"y", 2}, {"arr", {5, 6, 7}}, {"o", {{"p", "q"}}}});
  std::map<std::string, json> got;
  for (const auto &m : out)
    got[m.topic] = m.payload["value"];
  CHECK(got == std::map<std::string, json>{{"~id:a.x", 1},
                                           {"~id:a.arr.1", 6},
                                           {"~id:a.arr", {5, 6, 7}},
                                           {"~id:a.o.p", "q"}});
  CHECK(run(h, {{"x", 1}}, "b").size() == 1);
  CHECK(run(h, {{"z", 1}}).empty());       // field not in this message
  CHECK(run(h, {{"x", 1}}, "~a").empty()); // derived: never an input
  CHECK(run(h, {{"x", 1}}, "c").empty());  // no binding on this topic
}

TEST_CASE("a binding on a topic with '/' (dev/sensors)") {
  ScriptHost h;
  h.load("id", kIdentity);
  const std::string in = "/Nesso-D948/sensors/acc[2]";
  CHECK(h.default_output("id", in) == "~id:Nesso-D948.sensors.acc.2");
  REQUIRE(h.bind("id", in, h.default_output("id", in)).empty());
  const auto out =
      run(h, {{"acc", {0.01, -0.004, 0.99}}}, "Nesso-D948/sensors");
  REQUIRE(out.size() == 1);
  CHECK(out[0].payload["value"] == 0.99);
  CHECK(run(h, {{"sensors", {{"acc", {1, 2, 3}}}}}, "Nesso-D").empty());
}

TEST_CASE("each binding has its own state") {
  ScriptHost h;
  h.load("c", kCounter);
  REQUIRE(h.bind("c", "/a/x", "~c1").empty());
  REQUIRE(h.bind("c", "/a/y", "~c2").empty());
  run(h, {{"x", 0}});
  run(h, {{"x", 0}});
  const auto out = run(h, {{"x", 0}, {"y", 0}});
  REQUIRE(out.size() == 2);
  CHECK(out[0].payload["n"] == 3);
  CHECK(out[1].payload["n"] == 1);
  CHECK(h.bindings()[0].calls == 3);
  CHECK(h.bindings()[1].calls == 1);
}

TEST_CASE("output names") {
  ScriptHost h;
  CHECK(h.output_error("~ok:name.1").empty());
  CHECK_FALSE(h.output_error("").empty());
  CHECK_FALSE(h.output_error("~").empty());
  CHECK_FALSE(h.output_error("plain").empty());
  CHECK_FALSE(h.output_error("~a/b").empty());
  CHECK_FALSE(h.output_error("~a[0]").empty());
  CHECK(h.default_output("fft", "/testsource/accel[0]") ==
        "~fft:testsource.accel.0");
  CHECK(h.default_output("s", "/t/a/b") == "~s:t.a.b");
  CHECK_FALSE(h.bind("s", "/t/a", "bad").empty());
  CHECK(h.bindings().empty());
  REQUIRE(h.bind("s", "/t/a", "~s:t.a").empty());
  CHECK(h.output_error("~s:t.a").find("already used") != std::string::npos);
  CHECK(h.default_output("s", "/t/a") == "~s:t.a-2"); // made unique
  CHECK_FALSE(h.bind("s", "/t/b", "~s:t.a").empty());
  h.unbind("~s:t.a");
  CHECK(h.bindings().empty());
}

TEST_CASE("load errors") {
  ScriptHost h;
  const auto error = [&](const std::string &name, const std::string &src) {
    h.load(name, src);
    for (const auto &s : h.scripts())
      if (s.name == name)
        return s.error;
    return std::string("not loaded");
  };
  CHECK(error("bad", "function process(").find("bad.lua:") !=
        std::string::npos);
  CHECK(error("nop", "x = 1").find("no process()") != std::string::npos);
  CHECK(error("old", "topics = {'a'}\nfunction process(t, m) end")
            .find("no longer used") != std::string::npos);
  CHECK(error("kind", "accepts = {'number', 'vector'}\nfunction process() end")
            .find("'vector'") != std::string::npos);
  CHECK_FALSE(error("type", "accepts = 3\nfunction process() end").empty());
  // a binding to a broken script waits, stopped
  REQUIRE(h.bind("bad", "/a/x", "~b").empty());
  CHECK_FALSE(h.bindings()[0].L);
  CHECK(h.bindings()[0].error.find("does not load") != std::string::npos);
  CHECK(run(h, {{"x", 1}}).empty());
}

TEST_CASE("accepts") {
  ScriptHost h;
  h.load("any", kIdentity);
  h.load("num", "accepts = 'number'\nfunction process() end");
  h.load("two", "accepts = {'array', 'matrix'}\nfunction process() end");
  const auto &s = h.scripts();
  CHECK(s[0].accepts_kind(Kind::String));
  CHECK_FALSE(s[0].accepts_kind(Kind::Other));
  CHECK(s[1].accepts_kind(Kind::Number));
  CHECK_FALSE(s[1].accepts_kind(Kind::Bool));
  CHECK(s[2].accepts_kind(Kind::Matrix));
  CHECK_FALSE(s[2].accepts_kind(Kind::Number));
}

TEST_CASE("runtime error disables the binding, enabling restarts it") {
  auto h = host_with("r", "local n = 0\n\nfunction process(x) n = n + 1 "
                          "if x < 0 then error('boom') end return n end");
  run(h, {{"x", 1}});
  CHECK(run(h, {{"x", -1}}).empty());
  const auto &b = h.bindings()[0];
  CHECK(b.error.find("r.lua:3:") != std::string::npos);
  CHECK(b.error.find("boom") != std::string::npos);
  CHECK_FALSE(b.enabled);
  CHECK(run(h, {{"x", 1}}).empty()); // off
  h.set_enabled("~r", true);
  CHECK(h.bindings()[0].enabled);
  CHECK(h.bindings()[0].error.empty());
  CHECK(run(h, {{"x", 1}})[0].payload["value"] == 1); // fresh state
}

TEST_CASE("instruction budget") {
  auto h = host_with("loop", "function process() while true do end end");
  const auto t0 = std::chrono::steady_clock::now();
  run(h, {{"x", 1}});
  CHECK(std::chrono::steady_clock::now() - t0 < std::chrono::seconds(2));
  CHECK(h.bindings()[0].error.find("instruction budget") != std::string::npos);
  CHECK_FALSE(h.bindings()[0].enabled);
  ScriptHost g;
  g.load("top", "while true do end function process() end");
  CHECK(g.scripts()[0].error.find("instruction budget") != std::string::npos);
}

TEST_CASE("a cyclic table is cut at the depth limit, without an error") {
  auto h = host_with("cyc", "function process() "
                            "local t = {x = 1} t.t = t return t end");
  const auto out = run(h, {{"x", 1}});
  REQUIRE(out.size() == 1);
  CHECK(out[0].payload["x"] == 1);
  CHECK(out[0].payload["t"]["t"]["x"] == 1);
  CHECK(h.bindings()[0].error.empty());
  CHECK(h.bindings()[0].enabled);
}

TEST_CASE("sandbox") {
  auto h = host_with(
      "sb", "function process() return {ok = io == nil and "
            "os.execute == nil and require == nil and dofile == nil and "
            "type(os.clock()) == 'number'} end");
  const auto out = run(h, {{"x", 1}});
  REQUIRE(out.size() == 1);
  CHECK(out[0].payload["ok"] == true);
}

TEST_CASE("reload restarts the bindings, keeping enabled") {
  ScriptHost h;
  h.load("k", kCounter);
  REQUIRE(h.bind("k", "/a/x", "~on").empty());
  REQUIRE(h.bind("k", "/a/x", "~off", false).empty());
  run(h, {{"x", 1}});
  run(h, {{"x", 1}});
  h.load("k", "local n = 10\nfunction process() n = n + 1 "
              "return {n = n} end");
  const auto out = run(h, {{"x", 1}});
  REQUIRE(out.size() == 1);
  CHECK(out[0].topic == "~on");
  CHECK(out[0].payload["n"] == 11);
  CHECK(h.bindings()[0].calls == 1);
  CHECK_FALSE(h.bindings()[1].enabled);
}

TEST_CASE("scan: load, reload on change, script gone and back") {
  TempDir d;
  ScriptHost h;
  h.scan({d.p / "missing"});
  CHECK(h.scripts().empty());
  const auto file = d.p / "one.lua";
  write(file, "function process() return 1 end");
  write(d.p / "note.txt", "x");
  h.scan({d.p});
  REQUIRE(h.scripts().size() == 1);
  CHECK(h.scripts()[0].name == "one");
  CHECK(h.scripts()[0].ok());
  REQUIRE(h.bind("one", "/a/x", "~one").empty());
  CHECK(run(h, {{"x", 0}})[0].payload["value"] == 1);

  write(file, "function process(");
  touch_later(file);
  h.scan({d.p});
  CHECK_FALSE(h.scripts()[0].ok());
  CHECK(run(h, {{"x", 0}}).empty()); // stopped with its script

  fs::remove(file);
  h.scan({d.p});
  CHECK(h.scripts().empty());
  REQUIRE(h.bindings().size() == 1); // kept, waiting
  CHECK(h.bindings()[0].error.find("not found") != std::string::npos);

  write(file, "function process() return 2 end");
  h.scan({d.p});
  CHECK(run(h, {{"x", 0}})[0].payload["value"] == 2);
}

TEST_CASE("scan: several folders, name clash, removed folder") {
  TempDir d;
  const auto a = d.p / "a", b = d.p / "b";
  fs::create_directories(a);
  fs::create_directories(b);
  write(a / "s.lua", kCounter);
  write(b / "s.lua", "function process() return 2 end");
  write(b / "t.lua", "function process() return 3 end");
  ScriptHost h;
  h.scan({a, b});
  REQUIRE(h.scripts().size() == 3); // sorted by path: a/s, b/s, b/t
  CHECK(h.scripts()[0].ok());
  CHECK(h.scripts()[1].error.find("already used") != std::string::npos);
  REQUIRE(h.bind("s", "/a/x", "~s").empty());
  run(h, {{"x", 0}});
  h.scan({a, b}); // the losing b/s is retried: the binding keeps its state
  CHECK(run(h, {{"x", 0}})[0].payload["n"] == 2);

  h.scan({b}); // folder a removed: binding stopped, b/s loads next scan
  REQUIRE(h.scripts().size() == 2);
  h.scan({b});
  CHECK(h.scripts()[0].ok());
  CHECK(run(h, {{"x", 0}})[0].payload["value"] == 2);
}

TEST_CASE("dash.parse_iso_date") {
  auto h =
      host_with("d", "function process(x) return {t = dash.parse_iso_date(x), "
                     "bad = dash.parse_iso_date('yesterday') == nil} end");
  for (const char *s : {"2024-06-01T12:34:56.5Z", "2024-06-01T14:34:56.5+02:00",
                        "2024-06-01 12:34:56.5"}) {
    CAPTURE(s);
    const auto out = run(h, {{"x", s}});
    REQUIRE(out.size() == 1);
    CHECK(out[0].payload["t"].get<double>() == 1717245296.5);
    CHECK(out[0].payload["bad"] == true);
  }
  auto g = host_with("e", "function process() dash.parse_iso_date() end");
  run(g, {{"x", 0}});
  CHECK(g.bindings()[0].error.find("bad argument #1") != std::string::npos);
}

TEST_CASE("dash.acf") {
  auto h = host_with(
      "a",
      "function process()\n"
      "local t, v, c = {}, {}, {}\n"
      "for i = 0, 9 do t[#t+1] = i / 10 v[#v+1] = (-1)^i c[#c+1] = 2 end\n"
      "local a, b = dash.acf(t, v), dash.acf(t, v, 100)\n"
      "return {lag = a.lag, r = a.r, n_clamped = #b.r, "
      "constant = dash.acf(t, c) == nil, short = dash.acf({1}, {1}) == nil}\n"
      "end");
  const auto out = run(h, {{"x", 0}});
  REQUIRE(out.size() == 1);
  const auto &p = out[0].payload;
  REQUIRE(p["r"].size() == 6); // default maxlag: half the samples
  CHECK(p["r"][0].get<double>() == doctest::Approx(1));
  CHECK(p["r"][1].get<double>() == doctest::Approx(-0.9)); // alternating
  CHECK(p["lag"][5].get<double>() == doctest::Approx(0.5));
  CHECK(p["n_clamped"] == 10); // at most n - 1 lags
  CHECK(p["constant"] == true);
  CHECK(p["short"] == true);
  for (const char *bad : {"dash.acf({1,2},{1})", "dash.acf({1,2},{1,2},-1)",
                          "dash.acf({1,'x'},{1,2})"}) {
    CAPTURE(bad);
    auto g = host_with("g", std::string("function process() ") + bad + " end");
    run(g, {{"x", 0}});
    CHECK_FALSE(g.bindings()[0].error.empty());
  }
}

TEST_CASE("dash.window") {
  auto h = host_with(
      "w", "local w = dash.window(3)\n"
           "function process(x, t)\n"
           "w:push(t, x)\n"
           "return {t = w:times(), v = w:values(), n = #w, size = w:size(), "
           "full = w:full(), count = w:count()}\nend");
  const auto at = [&](int i) {
    return run(h, {{"x", i * 10}}, "a", i)[0].payload;
  };
  auto p = at(1);
  CHECK(p["v"] == json({10}));
  CHECK(p["full"] == false);
  at(2);
  p = at(3);
  CHECK(p["v"] == json({10, 20, 30}));
  CHECK(p["full"] == true);
  p = at(4); // wraps: oldest dropped, still oldest first
  CHECK(p["t"] == json({2.0, 3.0, 4.0}));
  CHECK(p["v"] == json({20, 30, 40}));
  p = at(5);
  CHECK(p["v"] == json({30, 40, 50}));
  CHECK(p["n"] == 3);
  CHECK(p["size"] == 3);
  CHECK(p["count"] == 5);

  auto c = host_with("c", "function process() local w = dash.window(2) "
                          "w:push(1, 1) w:push(2, 2) w:clear() "
                          "return {n = #w, v = #w:values()} end");
  CHECK(run(c, {{"x", 0}})[0].payload == json{{"n", 0}, {"v", 0}});
  for (const char *bad :
       {"dash.window(0)", "dash.window(1.5)", "dash.window()"}) {
    CAPTURE(bad);
    auto g = host_with("g", std::string("function process() ") + bad + " end");
    run(g, {{"x", 0}});
    CHECK(g.bindings()[0].error.find("positive integer") != std::string::npos);
  }
}

TEST_CASE("dash rotations") {
  auto h = host_with(
      "r",
      "function process()\n"
      "local q = dash.euler_to_quat(0, 0, 90)\n"
      "local r, p, y = dash.quat_to_euler({2, 0, 0, 0})\n" // not unit
      "local a, b, c = dash.quat_to_euler(dash.euler_to_quat(10, -20, 30))\n"
      "return {q = q, e = {r, p, y}, back = {a, b, c}}\nend");
  const auto out = run(h, {{"x", 0}});
  REQUIRE(out.size() == 1);
  const auto &p = out[0].payload;
  const double s = std::sqrt(0.5);
  CHECK(p["q"][0].get<double>() == doctest::Approx(s));
  CHECK(p["q"][3].get<double>() == doctest::Approx(s));
  CHECK(p["q"][1].get<double>() == doctest::Approx(0));
  for (int i = 0; i < 3; ++i)
    CHECK(p["e"][i].get<double>() == doctest::Approx(0));
  CHECK(p["back"][0].get<double>() == doctest::Approx(10));
  CHECK(p["back"][1].get<double>() == doctest::Approx(-20));
  CHECK(p["back"][2].get<double>() == doctest::Approx(30));
  for (const char *bad :
       {"dash.quat_to_euler({1, 0, 0})", "dash.quat_to_euler({0, 0, 0, 0})",
        "dash.euler_to_quat(1, 2)"}) {
    CAPTURE(bad);
    auto g = host_with("g", std::string("function process() ") + bad + " end");
    run(g, {{"x", 0}});
    CHECK(g.bindings()[0].error.find("dash.") != std::string::npos);
  }
}

TEST_CASE("print keeps the last line for the Scripts panel") {
  auto h = host_with("p", "print('loaded')\n"
                          "function process(x) if x > 0 then "
                          "print('x is', x, true, nil) end end");
  CHECK(h.bindings()[0].printed == "loaded"); // top level
  run(h, {{"x", 0}});
  CHECK(h.bindings()[0].printed == "loaded"); // no print: kept
  run(h, {{"x", 2}});
  CHECK(h.bindings()[0].printed == "x is\t2\ttrue\tnil");
  h.set_enabled("~p", false);
  h.set_enabled("~p", true); // restart: the top level prints again
  CHECK(h.bindings()[0].printed == "loaded");
}

TEST_CASE("dash.fft finds a sine") {
  auto h = host_with(
      "f", "function process()\n"
           "local t, v = {}, {}\n"
           "for i = 0, 255 do t[#t+1] = i / 100 "
           "v[#v+1] = math.sin(2 * math.pi * 5 * i / 100) end\n"
           "local s = dash.fft(t, v)\n"
           "local k = 1\n"
           "for i = 1, #s.amp do if s.amp[i] > s.amp[k] then k = i end end\n"
           "return {peak = s.f[k], n = #s.f, same = #s.f == #s.amp}\nend");
  const auto out = run(h, {{"x", 0}});
  REQUIRE(out.size() == 1);
  CHECK(out[0].payload["peak"].get<double>() ==
        doctest::Approx(5).epsilon(0.1));
  CHECK(out[0].payload["same"] == true);

  auto g = host_with("g", "function process() dash.fft({1,2,3,4},{1}) end");
  run(g, {{"x", 0}});
  CHECK(g.bindings()[0].error.find("same length") != std::string::npos);
}

namespace {
/// The example scripts of share/scripts: {file name, source}.
std::vector<std::pair<std::string, std::string>> examples() {
  std::vector<std::pair<std::string, std::string>> v;
  for (const auto &e : fs::directory_iterator(MADS_DASH_EXAMPLES_DIR)) {
    if (e.path().extension() != ".lua")
      continue;
    std::ifstream in(e.path());
    std::ostringstream src;
    src << in.rdbuf();
    v.emplace_back(e.path().filename().string(), src.str());
  }
  return v;
}

std::string example(const std::string &file) {
  for (const auto &[f, code] : examples())
    if (f == file)
      return code;
  FAIL("missing example " << file);
  return {};
}

json testsource_msg(int i, double t) {
  const double w = 2 * std::numbers::pi * t;
  const char *states[] = {"idle", "run", "hold"};
  return {{"accel", {std::sin(w), std::sin(2 * w), std::sin(3 * w)}},
          {"pose", {std::cos(w), std::sin(w), 0.5, 0.9, 0.0, 0.0, 0.43}},
          {"angles", {30 * std::sin(w), 20, -45}},
          {"state", states[(i / 50) % 3]},
          {"counter", i}};
}
} // namespace

TEST_CASE("example scripts run on the fields they are meant for") {
  // every example, with the testsource-like field(s) it is run on
  const std::map<std::string, std::vector<std::string>> inputs = {
      {"smooth.lua", {"/testsource/accel", "/testsource/accel[0]"}},
      {"euler.lua", {"/testsource/pose"}},
      {"quaternion.lua", {"/testsource/angles"}},
      {"fft_curve.lua", {"/testsource/accel[0]"}},
      {"spectrogram.lua", {"/testsource/accel[0]"}},
      {"autocorr.lua", {"/testsource/accel[0]"}},
      {"difference.lua", {"/testsource/accel[0]"}},
      {"state_code.lua", {"/testsource/state"}},
      {"timestep.lua", {"/testsource/counter"}},
      {"window_stats.lua", {"/testsource/accel[0]", "/testsource/accel"}}};
  const auto ex = examples();
  REQUIRE(ex.size() == inputs.size());
  for (const auto &[file, code] : ex) {
    CAPTURE(file);
    REQUIRE(inputs.contains(file));
    std::string name = file;
    name.erase(name.size() - 4);
    for (const auto &in : inputs.at(file)) {
      CAPTURE(in);
      ScriptHost h;
      h.load(name, code);
      REQUIRE(h.scripts()[0].error.empty());
      // the menu offers it for this field's kind
      mads_dash::data::flatten(
          "/testsource", testsource_msg(0, 0),
          [&](const std::string &path, const json &v) {
            if (path == in)
              CHECK(h.scripts()[0].accepts_kind(mads_dash::data::kind_of(v)));
          });
      std::vector<std::string> more;
      if (file == "difference.lua")
        more = {"/testsource/accel[1]"};
      REQUIRE(h.bind(name, in, "~out", true, more).empty());
      std::size_t outputs = 0;
      for (int i = 0; i < 200; ++i) {
        const double t = 1000 + i * 0.01;
        std::vector<Message> out;
        h.on_message({"testsource", testsource_msg(i, t), t}, t, out);
        CAPTURE(i);
        REQUIRE(h.bindings()[0].error.empty());
        outputs += out.size();
      }
      CHECK(outputs > 0);
    }
  }
}

TEST_CASE("a buffered input runs process() once per sample, at its time") {
  auto h = host_with("id", kIdentity, "/a/x");
  mads_dash::data::Store st;
  st.set_buffered("/a/x", true);
  std::vector<Message> out;
  for (const double t : {1.0, 2.0}) { // as the app does: ingest, then scripts
    const Message m{"a", {{"x", {t, t + 0.5}}}, 0};
    st.ingest_at(m, t);
    h.on_message(m, t, out, st);
  }
  REQUIRE(out.size() == 2); // the first chunk is dropped
  CHECK(out[0].payload == json{{"value", 2.0}});
  CHECK(out[0].recv_time == 1.5);
  CHECK(out[1].payload == json{{"value", 2.5}});
  CHECK(out[1].recv_time == 2.0);
}

TEST_CASE("several inputs of one message; a missing one is nil") {
  const char *src = "inputs = {'a', 'b'}\n"
                    "function process(a, b, t)\n"
                    "  if dash.input_incomplete() then\n"
                    "    return {only = a or b, t = t}\n"
                    "  end\n"
                    "  return a - b\n"
                    "end";
  ScriptHost h;
  h.load("d", src);
  REQUIRE(h.scripts()[0].inputs == std::vector<std::string>{"a", "b"});
  REQUIRE(h.bind("d", "/a/x", "~d", true, {"/a/y/z"}).empty());
  auto out = run(h, {{"x", 5}, {"y", {{"z", 2}}}});
  REQUIRE(out.size() == 1);
  CHECK(out[0].payload == json{{"value", 3}});
  CHECK(run(h, {{"x", 5}})[0].payload == json{{"only", 5}, {"t", 1.0}});
  CHECK(run(h, {{"y", {{"z", 2}}}})[0].payload == json{{"only", 2}, {"t", 1.0}});
  CHECK(run(h, {{"other", 1}}).empty()); // no input at all: no call
  CHECK(h.bindings()[0].calls == 3);

  // a run whose number of fields no longer matches the script does not start
  REQUIRE(h.bind("d", "/a/x", "~short").empty());
  CHECK(h.bindings()[1].error.find("takes 2 input") != std::string::npos);

  h.load("bad", "inputs = 'a'\nfunction process() end");
  CHECK(std::ranges::any_of(h.scripts(), [](auto &s) {
    return s.name == "bad" && s.error.find("inputs must be") != std::string::npos;
  }));
}

TEST_CASE("buffered inputs are paired by sample time") {
  ScriptHost h;
  h.load("s", "inputs = {'a', 'b'}\nfunction process(a, b) "
              "return a and b and a + b end");
  REQUIRE(h.bind("s", "/a/x", "~s", true, {"/a/y"}).empty());
  mads_dash::data::Store st;
  st.set_buffered("/a/x", true);
  st.set_buffered("/a/y", true);
  std::vector<Message> out;
  for (const double t : {1.0, 2.0}) {
    const Message m{"a", {{"x", {1, 2}}, {"y", {10, 20}}}, 0};
    st.ingest_at(m, t);
    h.on_message(m, t, out, st);
  }
  REQUIRE(out.size() == 2);
  CHECK(out[0].payload == json{{"value", 11}});
  CHECK(out[0].recv_time == 1.5);
  CHECK(out[1].payload == json{{"value", 22}});
}

TEST_CASE("dash.window_width: the timeline window; runs reading it restart") {
  ScriptHost h;
  h.set_window_width(10);
  h.load("w", "local w = dash.window_width\nlocal n = 0\n"
              "function process() n = n + 1 return {w = w, n = n} end");
  h.load("c", kCounter); // never reads it
  REQUIRE(h.bind("w", "/a/x", "~w").empty());
  REQUIRE(h.bind("c", "/a/x", "~c").empty());
  auto out = run(h, {{"x", 1}});
  run(h, {{"x", 1}});
  out = run(h, {{"x", 1}});
  REQUIRE(out.size() == 2);
  CHECK(out[0].payload == json{{"w", 10.0}, {"n", 3}});
  CHECK(out[1].payload == json{{"n", 3}});
  h.set_window_width(2);
  out = run(h, {{"x", 1}});
  CHECK(out[0].payload == json{{"w", 2.0}, {"n", 1}}); // restarted
  CHECK(out[1].payload == json{{"n", 4}});             // kept its state
  h.set_window_width(2);                               // no change: no restart
  CHECK(run(h, {{"x", 1}})[0].payload["n"] == 2);
}

TEST_CASE("window_stats example: statistics over the timeline window") {
  ScriptHost h;
  h.set_window_width(1); // 1 s at 100 Hz: the last 100 samples
  for (const auto &[file, code] : examples())
    if (file == "window_stats.lua")
      h.load("window_stats", code);
  REQUIRE(h.bind("window_stats", "/a/x", "~s").empty());
  std::vector<Message> out;
  for (int i = 0; i < 500; ++i)
    out = run(h, {{"x", double(i)}}, "a", i * 0.01);
  REQUIRE(out.size() == 1);
  CHECK(out[0].payload["min"].get<double>() == doctest::Approx(400));
  CHECK(out[0].payload["max"].get<double>() == doctest::Approx(499));
  CHECK(out[0].payload["mean"].get<double>() == doctest::Approx(449.5));
  h.set_window_width(0); // "all": cumulative, from the restart on
  for (int i = 500; i < 510; ++i)
    out = run(h, {{"x", double(i)}}, "a", i * 0.01);
  CHECK(out[0].payload["min"].get<double>() == doctest::Approx(500));
  CHECK(out[0].payload["mean"].get<double>() == doctest::Approx(504.5));
}

TEST_CASE("timestep example: intervals over the timeline window") {
  ScriptHost h;
  h.set_window_width(1); // 1 s at 100 Hz: the last 100 intervals
  for (const auto &[file, code] : examples())
    if (file == "timestep.lua")
      h.load("timestep", code);
  REQUIRE(h.bind("timestep", "/a/x", "~s").empty());
  REQUIRE(h.bind("timestep", "/b/x", "~b").empty());
  CHECK(run(h, {{"x", 1}}, "b", 0).empty());        // a time base starting at 0
  const auto first = run(h, {{"x", 1}}, "b", 0.01); // its 1st interval counts
  REQUIRE(first.size() == 1);
  CHECK_FALSE(first[0].payload.contains("q1")); // window not sized yet
  std::vector<Message> out;
  double t = 0;
  for (int i = 0; i < 300; ++i, t += i % 2 ? 0.009 : 0.011) // 100 Hz, jitter
    out = run(h, {{"x", 1}}, "a", t);
  REQUIRE(out.size() == 1);
  CHECK(out[0].payload["mean"].get<double>() == doctest::Approx(0.01));
  CHECK(out[0].payload["rate"].get<double>() == doctest::Approx(100));
  CHECK(out[0].payload["min"].get<double>() == doctest::Approx(0.009));
  CHECK(out[0].payload["max"].get<double>() == doctest::Approx(0.011));
  CHECK(out[0].payload["q1"].get<double>() == doctest::Approx(0.009));
  CHECK(out[0].payload["q3"].get<double>() == doctest::Approx(0.011));
  CHECK(run(h, {{"x", 1}}, "a", t - 1).empty()); // went back: skipped
  CHECK(run(h, {{"x", 1}}, "a", t - 0.99).size() == 1);
}

TEST_CASE("autocorr example: a sine's autocorrelation is a cosine") {
  auto h = host_with("autocorr", example("autocorr.lua"), "/t/v");
  std::vector<Message> out;
  const double f = 2.0, dt = 0.01; // 2 Hz sampled at 100 Hz: period 50 samples
  for (int i = 0; i < 128; ++i) {
    const double t = 1000 + i * dt;
    h.on_message({"t", {{"v", std::sin(2 * std::numbers::pi * f * t)}}, t}, t,
                 out);
  }
  REQUIRE(h.bindings()[0].error.empty());
  REQUIRE(out.size() == 1);
  const auto &x = out[0].payload["acf"]["x"], &y = out[0].payload["acf"]["y"];
  REQUIRE(x.size() == 65);
  REQUIRE(y.size() == 65);
  CHECK(y[0].get<double>() == doctest::Approx(1));
  CHECK(x[25].get<double>() == doctest::Approx(0.25)); // half a period
  CHECK(y[25].get<double>() < -0.7);                   // anti-correlated
  CHECK(y[50].get<double>() > 0.4); // one period (biased: shrinks with lag)
}

TEST_CASE("quaternion example inverts euler example") {
  auto q = host_with("quaternion", example("quaternion.lua"), "/t/angles");
  auto e = host_with("euler", example("euler.lua"), "/t/q");
  auto p = host_with("euler", example("euler.lua"), "/t/pose");
  const double a[][3] = {{27, -22.5, 144}, {-81, 40.5, -36}, {0, 0, 0}};
  for (const auto &v : a) {
    std::vector<Message> qo, eo, po;
    q.on_message({"t", {{"angles", {v[0], v[1], v[2]}}}, 0}, 0, qo);
    REQUIRE(qo.size() == 1);
    const auto &qv = qo[0].payload["q"];
    REQUIRE(qv.size() == 4);
    double n = 0;
    for (const auto &c : qv)
      n += c.get<double>() * c.get<double>();
    CHECK(n == doctest::Approx(1)); // unit quaternion
    e.on_message({"t", {{"q", qv}}, 0}, 0, eo);
    REQUIRE(eo.size() == 1);
    CHECK(eo[0].payload["roll"].get<double>() == doctest::Approx(v[0]));
    CHECK(eo[0].payload["pitch"].get<double>() == doctest::Approx(v[1]));
    CHECK(eo[0].payload["yaw"].get<double>() == doctest::Approx(v[2]));
    CHECK_FALSE(eo[0].payload.contains("pos"));
    // the same quaternion in a pose, with a position
    json pose = {1, 2, 3};
    for (const auto &c : qv)
      pose.push_back(c);
    p.on_message({"t", {{"pose", pose}}, 0}, 0, po);
    REQUIRE(po.size() == 1);
    CHECK(po[0].payload["pos"] == json({1, 2, 3}));
    CHECK(po[0].payload["yaw"].get<double>() == doctest::Approx(v[2]));
  }
}

TEST_CASE("the scripts README documents every dash function and example") {
  std::ifstream in(fs::path(MADS_DASH_EXAMPLES_DIR) / "README.md");
  std::ostringstream readme;
  readme << in.rdbuf();
  REQUIRE_FALSE(readme.str().empty());
  auto h = host_with("names", "function process() local n = {} "
                              "for k in pairs(dash) do n[#n+1] = k end "
                              "return {n = n} end");
  const auto out = run(h, {{"x", 0}});
  REQUIRE(out.size() == 1);
  REQUIRE(out[0].payload["n"].size() >= 3);
  for (const auto &name : out[0].payload["n"]) {
    CAPTURE(name);
    CHECK(readme.str().find("`dash." + name.get<std::string>() + "(") !=
          std::string::npos);
  }
  for (const auto &[file, code] : examples()) {
    CAPTURE(file);
    CHECK(readme.str().find("`" + file + "`") != std::string::npos);
  }
}

TEST_CASE("load_script_folders always lists the default folder first") {
  // redirect the per-user config folder to a temp dir for this test
#if defined(_WIN32)
  const char *var = "APPDATA";
#elif defined(__APPLE__)
  const char *var = "HOME";
#else
  const char *var = "XDG_CONFIG_HOME";
#endif
  const char *old = std::getenv(var);
  const std::string saved = old ? old : "";
  const fs::path tmp = fs::temp_directory_path() / "mads_dash_folders_test";
  fs::remove_all(tmp);
  auto set = [&](const std::string &v) {
#if defined(_WIN32)
    _putenv_s(var, v.c_str());
#else
    setenv(var, v.c_str(), 1);
#endif
  };
  set(tmp.string());

  const auto def = mads_dash::script::load_script_folders(); // no file yet
  REQUIRE(def.size() == 1);
  // a saved list without the default (e.g. removed before it was locked)
  mads_dash::script::save_script_folders({"/some/where"});
  auto dirs = mads_dash::script::load_script_folders();
  CHECK(dirs == std::vector<fs::path>{def[0], "/some/where"});
  // with the default already saved, it is not listed twice
  mads_dash::script::save_script_folders(dirs);
  CHECK(mads_dash::script::load_script_folders() == dirs);

  set(saved);
  fs::remove_all(tmp);
}

TEST_CASE("sig library (siglua)") {
  auto h = host_with("s", "local f = sig.butter{fc = 1, fs = 100, order = 4}\n"
                          "local st = sig.stats()\n"
                          "function process(x, t)\n"
                          "  st:push(x)\n"
                          "  return {lp = f:push(x), mean = st:mean(), "
                          "v = f:push({x, x})}\n"
                          "end");
  std::vector<Message> out;
  for (int i = 0; i < 5; ++i)
    out = run(h, {{"x", 3.0}});
  REQUIRE(out.size() == 1);
  CHECK(out[0].payload["lp"].get<double>() == doctest::Approx(3.0));
  CHECK(out[0].payload["mean"].get<double>() == doctest::Approx(3.0));
  CHECK(out[0].payload["v"].size() == 2);
  auto bad = host_with("b", "function process(x) sig.butter{fs = 100} end");
  run(bad, {{"x", 1}});
  CHECK(bad.bindings()[0].error.find("fc") != std::string::npos);
}
