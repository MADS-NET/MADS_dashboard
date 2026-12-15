#include "data/store.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <ctime>
#include <functional>

using nlohmann::json;

namespace mads_dash::data {

namespace {
bool numeric_array(const json &j) {
  return j.is_array() && !j.empty() &&
         std::all_of(j.begin(), j.end(),
                     [](const json &e) { return e.is_number(); });
}
} // namespace

Kind kind_of(const json &j) {
  if (j.is_boolean())
    return Kind::Bool;
  if (j.is_number())
    return Kind::Number;
  if (j.is_string())
    return Kind::String;
  if (numeric_array(j))
    return Kind::Array;
  if (j.is_array() && !j.empty() &&
      std::all_of(j.begin(), j.end(), [&](const json &r) {
        return numeric_array(r) && r.size() == j.front().size();
      }))
    return Kind::Matrix;
  return Kind::Other;
}

void flatten(const std::string &prefix, const json &j,
             const std::function<void(const std::string &, const json &)> &leaf,
             std::size_t max_elements) {
  if (j.is_object()) {
    for (auto &[k, v] : j.items())
      flatten(prefix + "/" + k, v, leaf, max_elements);
    return;
  }
  const Kind k = kind_of(j);
  if (k == Kind::Other && j.is_array()) {
    for (std::size_t i = 0; i < j.size(); ++i)
      flatten(prefix + "[" + std::to_string(i) + "]", j[i], leaf, max_elements);
    return;
  }
  if (k == Kind::Other)
    return; // null, empty array/object
  leaf(prefix, j);
  if (k == Kind::Array && j.size() <= max_elements)
    for (std::size_t i = 0; i < j.size(); ++i)
      leaf(prefix + "[" + std::to_string(i) + "]", j[i]);
}

double timecode_to_utc(double timecode, double recv_utc, double utc_offset) {
  constexpr double day = 86400, half = 43200;
  const double local = recv_utc + utc_offset;
  double t = std::floor(local / day) * day + timecode - utc_offset;
  if (t - recv_utc > half)
    t -= day;
  else if (recv_utc - t > half)
    t += day;
  return t;
}

double local_utc_offset(double utc) {
  const std::time_t tt = (std::time_t)std::floor(utc);
  std::tm l{}, g{};
#if defined(_WIN32)
  localtime_s(&l, &tt);
  gmtime_s(&g, &tt);
#else
  localtime_r(&tt, &l);
  gmtime_r(&tt, &g);
#endif
  // difference of the two broken-down times, as seconds (days may differ)
  const auto secs = [](const std::tm &x) {
    return ((x.tm_yday + 366.0 * x.tm_year) * 24 + x.tm_hour) * 3600 +
           x.tm_min * 60.0 + x.tm_sec;
  };
  double d = secs(l) - secs(g);
  if (l.tm_year != g.tm_year) // across New Year: yday wraps
    d = (l.tm_year > g.tm_year ? 1 : -1) * 86400.0 +
        ((l.tm_hour - g.tm_hour) * 3600.0 + (l.tm_min - g.tm_min) * 60.0);
  return d;
}

std::optional<double> parse_iso8601(const std::string &s) {
  int Y, M, D, h, m;
  double sec;
  char sep;
  int n = 0;
  if (std::sscanf(s.c_str(), "%4d-%2d-%2d%c%2d:%2d:%lf%n", &Y, &M, &D, &sep, &h,
                  &m, &sec, &n) != 7 ||
      (sep != 'T' && sep != 't' && sep != ' '))
    return std::nullopt;
  // days from civil (H. Hinnant), proleptic Gregorian calendar
  const int y = Y - (M <= 2);
  const int era = (y >= 0 ? y : y - 399) / 400;
  const unsigned yoe = unsigned(y - era * 400);
  const unsigned doy = (153 * (M + (M > 2 ? -3 : 9)) + 2) / 5 + D - 1;
  const unsigned doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
  const double days = double(era) * 146097 + double(doe) - 719468;
  double t = days * 86400 + h * 3600 + m * 60 + sec;
  const char *zone = s.c_str() + n;
  if (*zone == '+' || *zone == '-') {
    int zh = 0, zm = 0;
    if (std::sscanf(zone + 1, "%2d:%2d", &zh, &zm) < 1 &&
        std::sscanf(zone + 1, "%2d%2d", &zh, &zm) < 1)
      return std::nullopt;
    t -= (*zone == '+' ? 1 : -1) * (zh * 3600 + zm * 60);
  }
  return t;
}

namespace {
const TimeBase kDefaultTimeBase{};

/// Value at `keypath` (`/topic/a/b`) inside a message of that topic.
const json *lookup(const json &payload, const std::string &topic,
                   const std::string &keypath) {
  const json *j = &payload;
  for (std::size_t a = topic.size() + 2, b; a <= keypath.size(); a = b + 1) {
    b = std::min(keypath.find('/', a), keypath.size());
    if (!j->is_object())
      return nullptr;
    auto it = j->find(keypath.substr(a, b - a));
    if (it == j->end())
      return nullptr;
    j = &*it;
  }
  return j;
}

std::optional<double> time_value(const json &v, bool is_date) {
  if (is_date && v.is_string())
    return parse_iso8601(v.get<std::string>());
  if (is_date && v.is_number())
    return v.get<double>() / 1000; // extended JSON: ms since the epoch
  if (!is_date && v.is_number())
    return v.get<double>();
  if (!is_date && numeric_array(v)) // per-sample times: the chunk's is the last
    return v.back().get<double>();
  return std::nullopt;
}

bool is_date_key(const std::string &keypath) {
  return keypath.size() > 6 && keypath.ends_with("/$date");
}
} // namespace

std::string Store::topic_of(const std::string &keypath) const {
  const std::string *best = nullptr;
  for (const auto &[topic, latest] : _topic_latest) {
    const std::size_t n = topic.size() + 1; // "/" + topic
    if (keypath.size() >= n && keypath[0] == '/' &&
        keypath.compare(1, topic.size(), topic) == 0 &&
        (keypath.size() == n || keypath[n] == '/' || keypath[n] == '[') &&
        (!best || topic.size() > best->size()))
      best = &topic;
  }
  return best ? *best : keypath.substr(1, keypath.find('/', 1) - 1);
}

bool Store::can_be_time(const std::string &keypath, const Series &s) {
  return s.kind == Kind::Number || s.kind == Kind::Array ||
         (is_date_key(keypath) && (s.kind == Kind::String));
}

const TimeBase &Store::time_base(const std::string &topic) const {
  auto it = _time_bases.find(topic);
  return it == _time_bases.end() ? kDefaultTimeBase : it->second;
}

bool Store::is_time_field(const std::string &keypath) const {
  const std::string topic = topic_of(keypath);
  const auto &f = time_base(topic).field;
  return f.empty() ? keypath == "/" + topic + "/timecode" : keypath == f;
}

void Store::set_time_field(const std::string &topic, const std::string &keypath,
                           double scale, bool uptime) {
  if (keypath.empty() || keypath == "/" + topic + "/timecode")
    _time_bases.erase(topic);
  else
    _time_bases[topic] = {keypath, true, scale, uptime};
  erase_topic(topic);
}

void Store::erase_topic(const std::string &topic) {
  _topic_latest.erase(topic);
  const std::string prefix = "/" + topic;
  std::erase_if(_series, [&](const auto &kv) {
    const std::string &k = kv.first;
    return k.starts_with(prefix) &&
           (k.size() == prefix.size() || k[prefix.size()] == '/' ||
            k[prefix.size()] == '[');
  });
  for (auto &[k, c] : _buffered) // its chunk times may be on another clock
    if (k.starts_with(prefix + "/") || k.starts_with(prefix + "["))
      c = {};
  recompute_times(); // the cleared topic may have held the latest time
}

void Store::set_buffered(const std::string &keypath, bool on) {
  if (on)
    _buffered[keypath] = {};
  else
    _buffered.erase(keypath);
  std::erase_if(_series, [&](const auto &kv) {
    const std::string &k = kv.first;
    return k == keypath || (k.starts_with(keypath) && k[keypath.size()] == '[');
  });
  recompute_times();
}

std::vector<std::string> Store::buffered() const {
  std::vector<std::string> out;
  for (const auto &[k, c] : _buffered)
    out.push_back(k);
  return out;
}

std::vector<double> Store::chunk_times(const Message &msg, double t,
                                       std::size_t n, Chunk &c) const {
  if (t != c.cur) { // a new chunk; the same one again leaves c as it is
    c.prev = c.cur;
    c.cur = t;
  }
  if (const auto tb = _time_bases.find(msg.topic); tb != _time_bases.end())
    if (const json *ts = lookup(msg.payload, msg.topic, tb->second.field);
        ts && ts->size() == n && numeric_array(*ts)) {
      auto out = ts->get<std::vector<double>>();
      for (double &x : out) // as ingest() does for the chunk's time
        x = x * tb->second.scale + (tb->second.uptime ? tb->second.offset : 0);
      return out;
    }
  const double dt = c.cur - c.prev;
  if (!(dt > 0))
    return {}; // first chunk (or out of order): spacing unknown
  std::vector<double> out(n);
  for (std::size_t i = 0; i < n; ++i)
    out[i] = t - double(n - 1 - i) * dt / double(n);
  return out;
}

void Store::samples(const Message &msg, double t,
                    const std::function<void(const std::string &, const json &,
                                             double)> &leaf) const {
  std::string skip; // a buffered array: its element leaves are not samples
  flatten("/" + msg.topic, msg.payload,
          [&](const std::string &path, const json &v) {
            if (!skip.empty() && path.starts_with(skip) &&
                path[skip.size()] == '[')
              return;
            const auto b = _buffered.find(path);
            if (b == _buffered.end() || !v.is_array()) {
              leaf(path, v, t);
              return;
            }
            skip = path;
            const auto times = chunk_times(msg, t, v.size(), b->second);
            for (std::size_t i = 0; i < times.size(); ++i)
              flatten(path, v[i], [&](const std::string &p, const json &x) {
                leaf(p, x, times[i]);
              });
          });
}

void Store::recompute_times() {
  _has_time = false;
  auto see = [&](double a, double b) {
    _first_t = _has_time ? std::min(_first_t, a) : a;
    _latest_t = _has_time ? std::max(_latest_t, b) : b;
    _has_time = true;
  };
  for (const auto &[key, s] : _series) {
    if (!s.t.empty())
      see(s.t.front(), s.t.back());
    if (!s.events.empty())
      see(s.events.front().first, s.events.back().first);
    if (!s.snaps.empty())
      see(s.snaps.front().first, s.snaps.back().first);
    if (s.kind == Kind::Matrix && !s.last.is_null())
      see(s.last_t, s.last_t);
  }
}

std::optional<double> Store::ingest(const Message &msg) {
  if (!msg.payload.is_object())
    return std::nullopt;
  auto tb_it = _time_bases.find(msg.topic);
  double t;
  if (tb_it == _time_bases.end()) {
    const auto tc = msg.payload.find("timecode");
    t = (tc != msg.payload.end() && tc->is_number())
            ? timecode_to_utc(tc->get<double>(), msg.recv_time,
                              _fixed_offset ? *_fixed_offset
                                            : local_utc_offset(msg.recv_time))
            : msg.recv_time;
  } else {
    TimeBase &tb = tb_it->second;
    const json *v = lookup(msg.payload, msg.topic, tb.field);
    const bool date = is_date_key(tb.field);
    const auto tv = v ? time_value(*v, date) : std::nullopt;
    if (!tv)
      return std::nullopt; // no usable time in this message
    t = date ? *tv : *tv * tb.scale;
    if (tb.uptime) {
      // shortcut: the min reception delay is the offset, let creep up 100 ppm
      // of elapsed time to follow a slow device clock; a fast one is followed
      // by the min. Use a fit (NTP-like) if the drift or jitter shows.
      const double off = msg.recv_time - t;
      if (std::isnan(tb.offset) || t < tb.last) // first message, or a reboot
        tb.offset = off;
      else
        tb.offset = std::min(off, tb.offset + 1e-4 * (t - tb.last));
      tb.last = t;
      t += tb.offset;
    }
    tb.clock = tb.uptime || date || t > 1e8; // epoch-like: after 1973
  }
  ingest_at(msg, t);
  return t;
}

void Store::ingest_at(const Message &msg, double t) {
  if (!msg.payload.is_object())
    return;
  const std::string prefix = "/" + msg.topic;
  auto [tl, fresh] = _topic_latest.try_emplace(msg.topic, t);
  if (!fresh)
    tl->second = std::max(tl->second, t);
  _latest_t = _has_time ? std::max(_latest_t, t) : t;
  _first_t = _has_time ? std::min(_first_t, t) : t;
  _has_time = true;
  ++_messages;
  samples(msg, t, [&](const std::string &path, const json &v, double ts) {
    // timestamp duplicates the timecode as an ISO string
    if (path == prefix + "/timestamp") // pre-v3 ISO string form
      return;
    if (is_date_key(path)) { // a date is a time value, not a state: number
      if (const auto d = time_value(v, true))
        add(path, json(*d), ts);
      return;
    }
    add(path, v, ts);
  });
}

void Store::trim() {
  if (_retention <= 0 || !_has_time)
    return;
  for (auto &[key, s] : _series) {
    const auto tl = _topic_latest.find(topic_of(key));
    if (tl == _topic_latest.end())
      continue;
    const double cutoff = tl->second - _retention;
    const auto n =
        std::lower_bound(s.t.begin(), s.t.end(), cutoff) - s.t.begin();
    s.t.erase(s.t.begin(), s.t.begin() + n);
    s.v.erase(s.v.begin(), s.v.begin() + n);
    std::erase_if(s.events, [&](const auto &e) { return e.first < cutoff; });
    while (!s.snaps.empty() && s.snaps.front().first < cutoff)
      s.snaps.pop_front();
  }
  recompute_times();
}

std::size_t Store::memory_bytes() const {
  std::size_t n = 0;
  for (const auto &[key, s] : _series) {
    n += sizeof(Series) + key.capacity() + 64; // map node
    n += (s.t.capacity() + s.v.capacity()) * sizeof(double);
    for (const auto &e : s.events)
      n += sizeof(e) + e.second.capacity();
    for (const auto &[t, a] : s.snaps)
      n += sizeof(t) + sizeof(a) + a.capacity() * sizeof(double);
    if (s.kind == Kind::Matrix && s.last.is_array() && !s.last.empty())
      n += s.last.size() * s.last.front().size() * 16; // json numbers
  }
  return n;
}

void Store::add(const std::string &path, const json &value, double t) {
  Series &s = _series[path];
  if (s.last.is_null())
    s.kind = kind_of(value);
  const Kind k = kind_of(value);
  if (k == Kind::Number || k == Kind::Bool) {
    if (s.kind != Kind::Number && s.kind != Kind::Bool)
      return; // type changed under the same keypath: ignore
    s.t.push_back(t);
    s.v.push_back(k == Kind::Bool ? (value.get<bool>() ? 1.0 : 0.0)
                                  : value.get<double>());
    // amortized cap: drop the oldest quarter once over capacity
    if (_max_points > 0 && s.t.size() > _max_points + _max_points / 4) {
      const auto n = static_cast<std::ptrdiff_t>(s.t.size() - _max_points);
      s.t.erase(s.t.begin(), s.t.begin() + n);
      s.v.erase(s.v.begin(), s.v.begin() + n);
    }
  } else if (k == Kind::Array && s.kind == Kind::Array) {
    s.snaps.emplace_back(t, value.get<std::vector<double>>());
    if (_max_snapshots > 0 && s.snaps.size() > _max_snapshots)
      s.snaps.pop_front();
  } else if (k == Kind::String && s.kind == Kind::String) {
    if (s.events.empty() || s.events.back().second != value.get<std::string>())
      s.events.emplace_back(t, value.get<std::string>());
  }
  s.last = value;
  s.last_t = t;
}

void Store::clear() {
  _series.clear(); // time bases and buffered marks are settings: kept
  for (auto &[k, c] : _buffered)
    c = {};
  _messages = 0;
  _has_time = false;
  _topic_latest.clear();
  _latest_t = 0;
  _first_t = 0;
}

} // namespace mads_dash::data
