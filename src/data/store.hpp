#pragma once

#include <nlohmann/json.hpp>

#include <cmath>
#include <cstddef>
#include <deque>
#include <functional>
#include <map>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace mads_dash::data {

/// One received MADS message, as handed from the network thread to the UI.
struct Message {
  std::string topic;
  nlohmann::json payload;
  double recv_time = 0; ///< UTC seconds since the Unix epoch, at reception
};

/// What a keypath holds, decided from the first value seen.
enum class Kind { Number, Bool, String, Array, Matrix, Other };

/// History of one keypath. Numbers and bools get a (t, v) series; strings get
/// change events; arrays keep their recent snapshots; matrices keep only their
/// latest value (`last`).
struct Series {
  Kind kind = Kind::Other;
  std::vector<double> t, v;                           ///< Number, Bool (0/1)
  std::vector<std::pair<double, std::string>> events; ///< String, on change
  std::deque<std::pair<double, std::vector<double>>>
      snaps; ///< Array, oldest 1st
  nlohmann::json last;
  double last_t = 0;
};

/// Where a topic's sample times come from.
struct TimeBase {
  std::string field; ///< keypath of the time field; empty = MADS `timecode`
  /// Times are absolute UTC (timecode, `$date`, epoch-like numbers), so they
  /// can be shown as clock time and compared across topics.
  bool clock = true;
  double scale = 1; ///< a number field's unit, in seconds (1e-3: ms)
  /// A clock since boot (a device without a wall clock): its times are moved
  /// to UTC by the smallest reception - field time seen (least delayed).
  bool uptime = false;
  double offset = NAN, last = NAN; ///< uptime: UTC - field, previous field
};

/// All received data, keyed by keypath (`/topic/a/b`, `/topic/arr[2]`).
/// Times are UTC seconds since the Unix epoch, unless a topic uses a
/// non-clock time field. Owned and touched by the UI thread only.
class Store {
public:
  /// Hard caps per keypath (0 = none); normally retention bounds memory.
  explicit Store(std::size_t max_points = 0, std::size_t max_snapshots = 0)
      : _max_points(max_points), _max_snapshots(max_snapshots) {}

  /// Returns the time given to the message's samples, or nothing when the
  /// message was skipped (not an object, no usable time field).
  std::optional<double> ingest(const Message &msg);
  /// Like ingest(), with the sample time `t` given instead of derived from the
  /// topic's time base (data computed by scripts from a sample at time `t`).
  void ingest_at(const Message &msg, double t);
  void clear();

  /// trim() drops the samples older than `seconds` before the newest sample
  /// of their topic (0 = keep everything). Per topic, so a topic on another
  /// clock (e.g. a simulation time field) is not wiped by the others.
  void set_retention(double seconds) { _retention = seconds; }
  double retention() const { return _retention; }
  void trim();

  /// Uses `keypath` (a Number, or a `.../$date` string or number) as the time
  /// of every sample of its topic; an empty `keypath`, or the topic's own
  /// `timecode` field, restores the MADS timecode. A number is in units of
  /// `scale` seconds; `uptime`: counted since boot, aligned to reception.
  /// The topic's data are cleared, as old and new times are not comparable.
  void set_time_field(const std::string &topic, const std::string &keypath,
                      double scale = 1, bool uptime = false);
  const TimeBase &time_base(const std::string &topic) const;
  /// Drops every keypath of `topic` (e.g. a script output being removed).
  void erase_topic(const std::string &topic);
  /// Whether `keypath` is the field its topic is timed by.
  bool is_time_field(const std::string &keypath) const;
  /// Every topic with a time field (not the MADS timecode).
  const std::map<std::string, TimeBase> &time_bases() const {
    return _time_bases;
  }
  /// Marks `keypath` (an array or matrix) as a chunk of samples: element i of
  /// each chunk is one sample, so an array becomes a Number series and a
  /// matrix an Array series. Sample times come from the topic's time field
  /// when it is a numeric array of the chunk's length; otherwise they are
  /// spread evenly over the time since the previous chunk, the last sample
  /// at the chunk's time (the first chunk is dropped: no spacing yet).
  /// The keypath's data are cleared, as their kind changes.
  void set_buffered(const std::string &keypath, bool on);
  bool is_buffered(const std::string &keypath) const {
    return _buffered.contains(keypath);
  }
  std::vector<std::string> buffered() const;
  /// Calls `leaf(path, value, t)` for every sample of `msg` (received at `t`):
  /// the flatten() leaves, with buffered keypaths expanded to their samples
  /// and times. Calling it again with the same message and `t` (scripts walk
  /// the message after ingest) gives the same samples.
  void
  samples(const Message &msg, double t,
          const std::function<void(const std::string &, const nlohmann::json &,
                                   double)> &leaf) const;
  /// Whether this field can be chosen with set_time_field().
  static bool can_be_time(const std::string &keypath, const Series &s);
  /// The topic of a keypath (or of `/topic` itself). Topics may hold `/`
  /// (`dev/sensors`), so this is the longest received topic the keypath
  /// starts with; for a topic not received (yet), the first component.
  std::string topic_of(const std::string &keypath) const;
  bool has_topic(const std::string &topic) const {
    return _topic_latest.contains(topic);
  }

  /// Use a fixed local - UTC offset for timecodes instead of this machine's
  /// time zone (tests; a sender in another zone).
  void set_fixed_utc_offset(std::optional<double> seconds) {
    _fixed_offset = seconds;
  }

  /// Approximate memory held by the samples, in bytes.
  std::size_t memory_bytes() const;

  const std::map<std::string, Series> &series() const { return _series; }
  double latest_time() const { return _latest_t; }
  double first_time() const { return _first_t; } ///< 0 when empty
  std::size_t messages() const { return _messages; }

private:
  /// Times of the previous and current chunk of a buffered keypath.
  struct Chunk {
    double prev = NAN, cur = NAN;
  };
  void add(const std::string &path, const nlohmann::json &value, double t);
  std::vector<double> chunk_times(const Message &msg, double t, std::size_t n,
                                  Chunk &c) const;

  std::map<std::string, Series> _series;
  std::size_t _max_points;
  std::size_t _max_snapshots;
  double _retention = 0;
  std::map<std::string, TimeBase> _time_bases; ///< non-default topics only
  /// buffered keypaths; chunk times advance while walking (see samples())
  mutable std::map<std::string, Chunk> _buffered;
  void recompute_times(); ///< first/latest time from what's buffered
  std::size_t _messages = 0;
  bool _has_time = false; ///< _first_t/_latest_t are set
  std::optional<double> _fixed_offset;
  std::map<std::string, double> _topic_latest; ///< newest time per topic
  double _latest_t = 0;
  double _first_t = 0;
};

/// Keypath of a field: `/topic` + `/key` per object level + `[i]` per index.
/// Calls `leaf(path, value)` for every leaf (numbers, bools, strings, numeric
/// arrays and numeric matrices are leaves; objects and other arrays recurse).
/// Numeric arrays of at most `max_elements` also yield one leaf per element.
void flatten(const std::string &prefix, const nlohmann::json &j,
             const std::function<void(const std::string &,
                                      const nlohmann::json &)> &leaf,
             std::size_t max_elements = 16);

Kind kind_of(const nlohmann::json &j);

/// MADS timecode (seconds since *local* midnight: MADS uses localtime(),
/// see Mads::timecode()) to UTC epoch seconds. The date and the local UTC
/// offset come from the receiver (`recv_utc`, `utc_offset` = local - UTC in
/// seconds); a timecode more than 12 h away belongs to the previous or next
/// day (messages sent around midnight).
// shortcut: assumes sender and dashboard share a time zone; use the message's
// timestamp ($date, with its offset) as time field when they don't
double timecode_to_utc(double timecode, double recv_utc, double utc_offset = 0);

/// Local - UTC offset in seconds at `utc` (time zone of this machine).
double local_utc_offset(double utc);

/// ISO 8601 date-time (`2024-06-01T12:34:56.789Z`, `...+02:00`, no zone = UTC)
/// to UTC epoch seconds.
std::optional<double> parse_iso8601(const std::string &s);

} // namespace mads_dash::data
