#include <doctest/doctest.h>

#include "data/store.hpp"

using namespace mads_dash::data;
using nlohmann::json;

TEST_CASE("flatten builds keypaths and classifies leaves") {
  json j = {{"a", {{"b", 1.5}}},
            {"s", "x"},
            {"ok", true},
            {"acc", {1, 2, 3}},
            {"map", {{1, 2}, {3, 4}}},
            {"objs", {{{"v", 7}}}}};
  std::map<std::string, Kind> got;
  flatten("/t", j,
          [&](const std::string &p, const json &v) { got[p] = kind_of(v); });
  CHECK(got.at("/t/a/b") == Kind::Number);
  CHECK(got.at("/t/s") == Kind::String);
  CHECK(got.at("/t/ok") == Kind::Bool);
  CHECK(got.at("/t/acc") == Kind::Array);
  CHECK(got.at("/t/acc[2]") == Kind::Number);
  CHECK(got.at("/t/map") == Kind::Matrix);
  CHECK(got.count("/t/map[0]") == 0);
  CHECK(got.at("/t/objs[0]/v") == Kind::Number);
}

TEST_CASE("store keeps bounded array snapshots") {
  Store st(100, 3);
  st.set_fixed_utc_offset(0);
  for (int i = 0; i < 5; ++i)
    st.ingest({"p", {{"timecode", 1.0 * i}, {"pos", {i, 2 * i}}}, 0});
  const auto &s = st.series().at("/p/pos");
  REQUIRE(s.snaps.size() == 3);
  CHECK(s.snaps.front().first == 2.0);
  CHECK(s.snaps.back().second == std::vector<double>{4, 8});
}

TEST_CASE("store uses timecode, skips time fields, trims, records events") {
  Store st(8);
  st.set_fixed_utc_offset(0);
  for (int i = 0; i < 20; ++i)
    st.ingest({"sig",
               {{"timecode", 100.0 + i},
                {"timestamp", "x"},
                {"x", i},
                {"state", i < 10 ? "idle" : "run"}},
               0});
  const auto &s = st.series();
  CHECK(s.count("/sig/timecode") == 1); // the time axis, shown greyed
  CHECK(s.count("/sig/timestamp") == 0);
  const auto &x = s.at("/sig/x");
  CHECK(x.t.size() <= 10);
  CHECK(x.t.back() == 119.0);
  CHECK(x.v.back() == 19.0);
  CHECK(s.at("/sig/state").events.size() == 2);
  CHECK(st.latest_time() == 119.0);
  CHECK(st.messages() == 20);
}

TEST_CASE("timecode to UTC, across midnight") {
  const double day = 86400, d = 20000 * day; // some midnight
  CHECK(timecode_to_utc(3600, d + 3700) == d + 3600);
  // sent at 23:59:59, received at 00:00:01 the next day
  CHECK(timecode_to_utc(day - 1, d + 1) == d - 1);
  // receiver clock slightly behind: received at 23:59:59, stamped 00:00:01
  CHECK(timecode_to_utc(1, d - 1) == d + 1);
}

TEST_CASE("ISO 8601 parsing") {
  CHECK(parse_iso8601("1970-01-01T00:00:00Z") == 0.0);
  CHECK(parse_iso8601("2024-06-01T12:34:56.5Z") == 1717245296.5);
  CHECK(parse_iso8601("2024-06-01T14:34:56.5+02:00") == 1717245296.5);
  CHECK(parse_iso8601("2024-06-01T10:34:56.5-0200") == 1717245296.5);
  CHECK(parse_iso8601("2024-06-01 12:34:56") == 1717245296.0);
  CHECK_FALSE(parse_iso8601("yesterday"));
}

TEST_CASE("per-topic time field: numeric and $date") {
  Store st;
  st.set_fixed_utc_offset(0);
  st.ingest({"a", {{"timecode", 10.0}, {"x", 1}, {"sim", 0.5}}, 0});
  REQUIRE(st.series().count("/a/sim"));
  CHECK(Store::can_be_time("/a/sim", st.series().at("/a/sim")));
  CHECK_FALSE(Store::can_be_time("/a/timestamp", Series{Kind::String}));

  st.set_time_field("a", "/a/sim");
  CHECK(st.series().empty()); // topic cleared
  st.ingest({"a", {{"timecode", 11.0}, {"x", 2}, {"sim", 0.75}}, 0});
  st.ingest({"a", {{"timecode", 12.0}, {"x", 3}}, 0}); // no time: skipped
  const auto &x = st.series().at("/a/x");
  CHECK(x.t == std::vector<double>{0.75});
  CHECK(st.series().count("/a/timecode")); // now an ordinary field
  CHECK(st.series().count("/a/sim") == 1); // the time axis is kept
  CHECK_FALSE(st.time_base("a").clock);    // small numbers: not a clock

  st.set_time_field("a", "/a/when/$date");
  st.ingest(
      {"a", {{"x", 4}, {"when", {{"$date", "1970-01-02T00:00:00Z"}}}}, 0});
  CHECK(st.series().at("/a/x").t == std::vector<double>{86400.0});
  CHECK(st.time_base("a").clock);

  st.set_time_field("a", "");
  CHECK(st.time_base("a").field.empty());
}

TEST_CASE("retention trims old samples; memory estimate") {
  Store st;
  st.set_fixed_utc_offset(0);
  for (int i = 0; i < 100; ++i)
    st.ingest({"r",
               {{"timecode", 1000.0 + i},
                {"x", i},
                {"s", i % 10 ? "a" : "b"},
                {"arr", {i, i}}},
               0});
  const std::size_t before = st.memory_bytes();
  CHECK(before > 100 * 2 * sizeof(double));
  st.set_retention(10);
  st.trim();
  const auto &x = st.series().at("/r/x");
  CHECK(x.t.front() >= 1099.0 - 10);
  CHECK(x.t.size() == 11);
  CHECK(st.series().at("/r/arr").snaps.size() == 11);
  CHECK(st.first_time() == 1089.0);
  st.set_retention(0); // unlimited: trim() keeps everything
  st.trim();
  CHECK(x.t.size() == 11);
}

TEST_CASE("MADS v3 timestamp {$date: ...} is a number and can be the time") {
  Store st;
  st.set_fixed_utc_offset(0);
  const json ts = {{"$date", "1970-01-02T01:00:00.500+0100"}};
  st.ingest({"a", {{"timecode", 5.0}, {"timestamp", ts}, {"x", 1}}, 0});
  const auto &d = st.series().at("/a/timestamp/$date");
  CHECK(d.kind == Kind::Number);
  CHECK(d.v == std::vector<double>{86400.5});
  CHECK(d.events.empty()); // not one string event per message
  CHECK(Store::can_be_time("/a/timestamp/$date", d));
  st.set_time_field("a", "/a/timestamp/$date");
  st.ingest({"a", {{"timecode", 6.0}, {"timestamp", ts}, {"x", 2}}, 0});
  CHECK(st.series().at("/a/x").t == std::vector<double>{86400.5});
  CHECK(st.series().count("/a/timestamp/$date") == 1); // kept as a field
  CHECK(st.time_base("a").clock);
}

TEST_CASE("timecode is local time of day; offset and day wrap") {
  const double d = 20000 * 86400.0;                 // a UTC midnight
  CHECK(timecode_to_utc(3600, d + 100, 3600) == d); // 01:00 local = 00:00 UTC
  CHECK(timecode_to_utc(0.5, d - 3600 + 1, 3600) == d - 3600 + 0.5); // local
                                                                     // midnight
  // local 23:30 at UTC+2 is 21:30 UTC of the same UTC day
  CHECK(timecode_to_utc(84600, d + 77400 + 5, 7200) == d + 77400);
  CHECK(std::abs(local_utc_offset(d)) <= 14 * 3600); // some real zone
}

TEST_CASE("switching the time field re-derives first and latest time") {
  Store st;
  st.set_fixed_utc_offset(0);
  st.ingest({"a", {{"timecode", 100.0}, {"x", 1}, {"sim", 1.0}}, 0});
  st.ingest({"b", {{"timecode", 50.0}, {"y", 1}}, 0});
  CHECK(st.latest_time() == 100.0);
  st.set_time_field("a", "/a/sim"); // topic a cleared: only b's data remain
  CHECK(st.latest_time() == 50.0);
  CHECK(st.first_time() == 50.0);
  st.ingest({"a", {{"timecode", 101.0}, {"x", 2}, {"sim", 2.0}}, 0});
  CHECK(st.first_time() == 2.0);
}

TEST_CASE("timecode and timestamp of one live MADS message agree") {
  // captured from testsource: timecode is local time of day (UTC+1 here)
  const double ts = *parse_iso8601("2026-11-21T10:17:57.399+0100");
  const double tc = timecode_to_utc(37077.36, ts + 0.002, 3600);
  CHECK(std::abs(tc - ts) < 0.04); // timecode is quantised to 1/25 s
}

TEST_CASE("is_time_field follows the time base") {
  Store st;
  st.set_fixed_utc_offset(0);
  st.ingest({"a", {{"timecode", 1.0}, {"sim", 2.0}}, 0});
  CHECK(st.is_time_field("/a/timecode"));
  CHECK_FALSE(st.is_time_field("/a/sim"));
  st.set_time_field("a", "/a/sim");
  CHECK(st.is_time_field("/a/sim"));
  CHECK_FALSE(st.is_time_field("/a/timecode"));
}

TEST_CASE("choosing the timecode field restores the MADS timecode") {
  Store st;
  st.set_fixed_utc_offset(0);
  st.set_time_field("a", "/a/timestamp/$date");
  st.set_time_field("a", "/a/timecode"); // the user's "use as time" on it
  CHECK(st.time_base("a").field.empty());
  st.ingest({"a", {{"timecode", 10.0}, {"x", 1}}, 86400.0 * 20000});
  CHECK(st.series().at("/a/x").t.front() == 86400.0 * 20000 + 10);
}

TEST_CASE("retention is per topic: a topic on another clock survives") {
  Store st;
  st.set_fixed_utc_offset(0);
  st.set_time_field("sim", "/sim/t");
  for (int i = 0; i < 5; ++i) {
    st.ingest({"sim", {{"t", 1.0 * i}, {"x", i}}, 0}); // seconds from 0
    st.ingest({"wall", {{"timecode", 1000.0 + i}, {"y", i}}, 0});
  }
  st.set_retention(2);
  st.trim();
  CHECK(st.series().at("/sim/x").t == std::vector<double>{2, 3, 4});
  CHECK(st.series().at("/wall/y").t == std::vector<double>{1002, 1003, 1004});
  CHECK(st.first_time() == 2.0);
}

TEST_CASE("ingest returns the sample time; ingest_at uses the given time") {
  Store st;
  st.set_fixed_utc_offset(0);
  st.set_time_field("sim", "/sim/step");
  const double day = 86400 * 20000.0; // receive date, so timecode is absolute
  CHECK(st.ingest({"p", {{"timecode", 10.0}, {"x", 1}}, day + 5}) == day + 10);
  CHECK(st.ingest({"sim", {{"step", 3.0}, {"y", 2}}, day}) == 3.0);
  CHECK_FALSE(st.ingest({"sim", {{"y", 2}}, day})); // no time field: skipped
  CHECK_FALSE(st.ingest({"p", json::array({1}), day}));
  st.ingest_at({"~d", {{"z", 4}, {"timecode", 99.0}}, day}, 3.0);
  const auto &z = st.series().at("/~d/z");
  REQUIRE(z.t.size() == 1);
  CHECK(z.t[0] == 3.0); // not derived from the timecode
  CHECK(st.time_base("sim").field == "/sim/step");
  CHECK(st.series().at("/sim/y").t.size() == 1);
}

TEST_CASE("topics with '/': topic_of, time field, retention") {
  Store st;
  st.set_fixed_utc_offset(0);
  CHECK(st.topic_of("/dev/sensors/acc") == "dev"); // not received yet
  for (int i = 0; i < 5; ++i) {
    st.ingest(
        {"dev/sensors", {{"timecode", 1000.0 + i}, {"acc", {i, 0, 1}}}, 0});
    st.ingest({"dev", {{"timecode", 1000.0 + i}, {"x", i}}, 0});
  }
  CHECK(st.topic_of("/dev/sensors/acc") == "dev/sensors");
  CHECK(st.topic_of("/dev/sensors") == "dev/sensors"); // the topic's node
  CHECK(st.topic_of("/dev") == "dev");
  CHECK(st.topic_of("/dev/sensors/acc[0]") == "dev/sensors");
  CHECK(st.topic_of("/dev/x") == "dev");
  CHECK(st.is_time_field("/dev/sensors/timecode"));
  st.set_retention(2);
  st.trim(); // used to skip such topics: their data were never dropped
  CHECK(st.series().at("/dev/sensors/acc[0]").t ==
        std::vector<double>{1002, 1003, 1004});
  CHECK(st.series().at("/dev/x").t == std::vector<double>{1002, 1003, 1004});
}

TEST_CASE("erase_topic drops one topic only") {
  Store st;
  st.set_fixed_utc_offset(0);
  st.ingest({"a", {{"timecode", 10.0}, {"x", 1}}, 0});
  st.ingest_at({"~s:a.x", {{"lp", 1}}, 0}, 20.0);
  st.ingest_at({"~s:a.x2", {{"lp", 1}}, 0}, 30.0);
  st.erase_topic("~s:a.x");
  CHECK_FALSE(st.series().contains("/~s:a.x/lp"));
  CHECK(st.series().contains("/~s:a.x2/lp")); // same prefix, other topic
  CHECK(st.series().contains("/a/x"));
  st.erase_topic("~s:a.x2");
  CHECK(st.latest_time() == 10.0); // times re-derived
}

TEST_CASE("buffered arrays and matrices: one sample per element") {
  Store st;
  st.set_fixed_utc_offset(0);
  auto msg = [](double tc, const json &a, const json &m) {
    return Message{"b", {{"timecode", tc}, {"a", a}, {"m", m}, {"x", 1}}, 0};
  };
  st.ingest(msg(10, {1, 2}, {{1, 2}, {3, 4}}));
  CHECK(st.series().at("/b/a").kind == Kind::Array);
  st.set_buffered("/b/a", true);
  st.set_buffered("/b/m", true);
  CHECK_FALSE(st.series().contains("/b/a"));    // cleared: its kind changes
  CHECK_FALSE(st.series().contains("/b/a[0]")); // with its elements
  CHECK(st.series().contains("/b/x"));
  st.ingest(msg(11, {1, 2}, {{1, 2}}));
  CHECK_FALSE(st.series().contains("/b/a")); // 1st chunk: spacing unknown
  CHECK(st.series().at("/b/x").t.size() == 2);
  st.ingest(msg(12, {3, 4, 5, 6}, {{5, 6}, {7, 8}})); // sizes may vary
  const auto &a = st.series().at("/b/a");
  CHECK(a.kind == Kind::Number);
  CHECK(a.t == std::vector<double>{11.25, 11.5, 11.75, 12});
  CHECK(a.v == std::vector<double>{3, 4, 5, 6});
  CHECK_FALSE(st.series().contains("/b/a[0]"));
  const auto &m = st.series().at("/b/m");
  CHECK(m.kind == Kind::Array);
  REQUIRE(m.snaps.size() == 2);
  CHECK(m.snaps[0] == std::pair{11.5, std::vector<double>{5, 6}});
  CHECK(m.snaps[1] == std::pair{12.0, std::vector<double>{7, 8}});
  CHECK(st.series().at("/b/m[1]").v == std::vector<double>{6, 8});
  CHECK(st.buffered() == std::vector<std::string>{"/b/a", "/b/m"});
  st.set_buffered("/b/a", false);
  st.ingest(msg(13, {1, 2}, {{1, 2}}));
  CHECK(st.series().at("/b/a").kind == Kind::Array);
}

TEST_CASE("buffered: an array time field times each sample") {
  Store st;
  st.set_buffered("/c/v", true);
  st.set_time_field("c", "/c/t");
  CHECK(st.ingest(
            {"c", {{"t", {1.0, 1.5, 2.0}}, {"v", {7, 8, 9}}, {"x", 1}}, 0}) ==
        2.0); // chunk time: its last sample's
  CHECK(st.series().at("/c/v").t == std::vector<double>{1, 1.5, 2}); // no drop
  CHECK(st.series().at("/c/x").t == std::vector<double>{2});
  // a chunk of another length than the times: spread since the last chunk
  st.ingest({"c", {{"t", {2.5, 3.0}}, {"v", {1, 2, 3, 4}}}, 0});
  CHECK(st.series().at("/c/v").t ==
        std::vector<double>{1, 1.5, 2, 2.25, 2.5, 2.75, 3});
}

TEST_CASE("a time field in ms since boot is aligned to reception") {
  Store st;
  st.set_time_field("dev", "/dev/millis", 1e-3, true);
  auto at = [&](double millis, double recv) {
    return *st.ingest({"dev", {{"millis", millis}, {"x", 1}}, recv});
  };
  CHECK(at(1000, 100.05) == doctest::Approx(100.05));
  CHECK(at(2000, 101.02) == doctest::Approx(101.02));   // less delayed: new min
  CHECK(at(3000, 102.10) == doctest::Approx(102.0201)); // late: device spacing
  CHECK(st.time_base("dev").clock);
  CHECK(at(500, 200) == doctest::Approx(200)); // went back: rebooted
  // a buffered chunk with per-sample uptimes
  st.set_buffered("/dev/v", true);
  st.ingest({"dev", {{"millis", {1500, 1510}}, {"v", {1, 2}}}, 200.0});
  const auto &v = st.series().at("/dev/v").t; // last sample at reception
  REQUIRE(v.size() == 2);
  CHECK(v[0] == doctest::Approx(199.99));
  CHECK(v[1] == doctest::Approx(200));
}
