#pragma once

#include "data/store.hpp"

#include <filesystem>
#include <memory>
#include <string>
#include <vector>

struct lua_State;

namespace mads_dash::script {

/// One user script: a Lua file whose `process(x, t)` computes derived data
/// from the value `x` of one field (or, with `inputs`, `process(a, b, ..., t)`
/// from several fields of one message). It runs only through a Binding.
struct Script {
  std::string name;           ///< file stem
  std::filesystem::path path; ///< empty for scripts loaded from a string
  std::filesystem::file_time_type mtime{};
  std::string source;
  std::vector<data::Kind> accepts; ///< from `accepts`; empty = any kind
  std::vector<std::string> inputs; ///< names from `inputs`; empty = one, `x`
  std::string error;               ///< load error (empty = ok)

  bool ok() const { return error.empty(); }
  bool accepts_kind(data::Kind k) const;
};

/// A script bound to its input fields: it runs on their values and writes the
/// derived topic `output`. Each binding has its own Lua state, so the
/// same script bound to two fields keeps two separate states.
struct Binding {
  std::string script; ///< Script::name
  std::string input;  ///< keypath, `/topic/a/b` or `/topic/arr[2]`
  /// Keypaths of the second, third... input, of the same topic as `input`
  std::vector<std::string> more_inputs;
  std::string output; ///< derived topic, `~...`
  bool enabled = true;
  std::string error;   ///< runtime error, or why it cannot run (empty = ok)
  std::string printed; ///< last line of the script's print()
  std::size_t calls = 0;
  double total_us = 0; ///< time spent in process(), for the Scripts panel
  std::shared_ptr<lua_State> L; ///< null while the script is not loaded
};

/// Loads scripts and runs their bindings. UI thread only, like the Store.
class ScriptHost {
public:
  /// (Re)loads a script from source and restarts its bindings (fresh state,
  /// `enabled` kept). Errors go to Script::error, as does a name already
  /// taken by a loaded script of another folder (bindings refer to names).
  void load(const std::string &name, const std::string &source,
            const std::filesystem::path &path = {});
  /// Syncs with the `*.lua` files of `dirs`: loads new ones, reloads those
  /// whose mtime changed or that failed to load (a fixed name clash), drops
  /// scripts whose file or folder is gone (their bindings stay, stopped,
  /// until the script is back). Called about once a second.
  void scan(const std::vector<std::filesystem::path> &dirs);

  /// Binds `script` to the field `input`, writing the topic `output`. Returns
  /// an error (and binds nothing) when `output` is not a valid, unused name;
  /// see output_error(). A missing script is not an error: the binding waits.
  std::string bind(const std::string &script, const std::string &input,
                   const std::string &output, bool enabled = true,
                   const std::vector<std::string> &more_inputs = {});
  void unbind(const std::string &output);
  /// Removes every binding.
  void clear_bindings() { _bindings.clear(); }
  /// Turning a binding on clears its runtime error and restarts its state.
  void set_enabled(const std::string &output, bool on);
  /// The timeline window in seconds (0: all), which scripts read as
  /// `dash.window_width`. A change restarts the runs that have read it.
  void set_window_width(double seconds);
  /// Why `output` cannot name a new binding ("" = it can): it must start
  /// with `~`, have a name after it, hold no `/`, `[` or `]`, and be unused.
  std::string output_error(const std::string &output) const;
  /// `~<script>:<topic>.<field>` (`/` and `[i]` become `.`), made unique.
  std::string default_output(const std::string &script,
                             const std::string &input) const;

  /// Runs every enabled binding with an input field in `msg` (never derived
  /// `~` topics) and appends its result to `out` as a message of its output
  /// topic, its `recv_time` set to the sample's time. The fields are walked
  /// as `store` sees them: a buffered input calls process() once per sample.
  /// Inputs are paired by sample time; one with no value at that time is nil.
  /// A runtime error (or a call exceeding the instruction budget) sets
  /// Binding::error and disables that binding.
  void on_message(const data::Message &msg, double t,
                  std::vector<data::Message> &out,
                  const data::Store &store = data::Store{});

  const std::vector<Script> &scripts() const { return _scripts; }
  const std::vector<Binding> &bindings() const { return _bindings; }

private:
  const Script *find(const std::string &name) const; ///< prefers a loaded one
  Script *find_path(const std::filesystem::path &path);
  void start(Binding &b);         ///< new Lua state from its script, if loaded
  std::vector<Script> _scripts;   ///< sorted by path, then name
  std::vector<Binding> _bindings; ///< in creation order
  double _window_width = 0;
};

/// `<MADS prefix>/share/mads-dashboard/scripts`, the prefix found at runtime
/// (see net::prefix_path).
std::filesystem::path default_scripts_dir();

/// The folders the Scripts panel lists, from
/// `<config dir>/mads-dashboard/script_folders.json`, always preceded by
/// default_scripts_dir() (where the example scripts are installed), which
/// cannot be removed.
std::vector<std::filesystem::path> load_script_folders();
void save_script_folders(const std::vector<std::filesystem::path> &dirs);
/// Where load/save_script_folders() keep the list.
std::filesystem::path folders_file();

} // namespace mads_dash::script
