#include "ui/app_window.hpp"

#include "app/version.hpp"
#include "data/export_hdf5.hpp"
#include "ui/layout.hpp"
#include "ui/style.hpp"
#include "ui/views/curve_view.hpp"

#include <GLFW/glfw3.h>
#include <mads/agent_c.h>
#include <imgui.h>
#include <imgui_impl_glfw.h>
#include <imgui_impl_opengl3.h>
#include <imgui_internal.h> // DockBuilder API
#include <implot.h>
#include <implot3d.h>
#include <portable-file-dialogs.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <iterator>
#include <sstream>
#include <stdexcept>
#include <thread>

namespace mads_dash::ui {

namespace {
constexpr const char *kSourcesWin = "Sources";
constexpr const char *kScriptsWin = "Scripts";
constexpr const char *kViewsWin = "Views";
constexpr int kLogoW = 640, kLogoH = 211; // assets/mads_logo.rgba
constexpr unsigned char kLogo[] = {
#include "ui/mads_logo.inc"
};
static_assert(sizeof kLogo == kLogoW * kLogoH * 4, "logo size mismatch");
constexpr const char *kTimelineWin = "Timeline";

void glfw_error(int code, const char *msg) {
  fprintf(stderr, "GLFW error %d: %s\n", code, msg);
}
} // namespace

AppWindow::AppWindow(Options opts) : _opts(std::move(opts)) {
  _script_folders = script::load_script_folders();
  _scripts.scan(_script_folders);
  connect(_opts.receiver_args);
  glfwSetErrorCallback(glfw_error);
  if (!glfwInit())
    throw std::runtime_error("cannot initialize GLFW");

#if defined(__APPLE__)
  const char *glsl_version = "#version 150";
  glfwWindowHint(GLFW_CONTEXT_VERSION_MAJOR, 3);
  glfwWindowHint(GLFW_CONTEXT_VERSION_MINOR, 2);
  glfwWindowHint(GLFW_OPENGL_PROFILE, GLFW_OPENGL_CORE_PROFILE);
  glfwWindowHint(GLFW_OPENGL_FORWARD_COMPAT, GL_TRUE);
#else
  const char *glsl_version = "#version 130";
  glfwWindowHint(GLFW_CONTEXT_VERSION_MAJOR, 3);
  glfwWindowHint(GLFW_CONTEXT_VERSION_MINOR, 0);
#endif

  _window = glfwCreateWindow(_opts.width, _opts.height, _opts.title.c_str(),
                             nullptr, nullptr);
  if (!_window) {
    glfwTerminate();
    throw std::runtime_error("cannot create GLFW window");
  }
  glfwMakeContextCurrent(_window);
  glfwSwapInterval(1);

  IMGUI_CHECKVERSION();
  ImGui::CreateContext();
  ImPlot::CreateContext();
  ImPlot3D::CreateContext();
  ImGuiIO &io = ImGui::GetIO();
  io.IniFilename = nullptr; // docking state lives in the session/layout files
  io.ConfigFlags |= ImGuiConfigFlags_DockingEnable;
  io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard;
  apply_style();
  load_monospace_font();

  ImGui_ImplGlfw_InitForOpenGL(_window, true);
  ImGui_ImplOpenGL3_Init(glsl_version);

  glGenTextures(1, &_logo_tex);
  glBindTexture(GL_TEXTURE_2D, _logo_tex);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
  glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, kLogoW, kLogoH, 0, GL_RGBA,
               GL_UNSIGNED_BYTE, kLogo);

  // Open --layout, else restore the last session (views, options, docking).
  if (!_opts.layout.empty()) {
    try {
      apply_layout(load_layout_file(_opts.layout));
    } catch (const std::exception &e) {
      std::fprintf(stderr, "mads-dashboard: %s\n", e.what());
    }
  } else if (std::filesystem::exists(session_file())) {
    try {
      apply_layout(load_layout_file(session_file()));
    } catch (const std::exception &e) {
      std::fprintf(stderr, "mads-dashboard: session not restored: %s\n",
                   e.what());
    }
  }
}

AppWindow::~AppWindow() {
  try {
    if (_save_session)
      save_layout_file(session_file(), current_layout());
  } catch (const std::exception &e) {
    std::fprintf(stderr, "mads-dashboard: session not saved: %s\n", e.what());
  }
  glDeleteTextures(1, &_logo_tex);
  ImGui_ImplOpenGL3_Shutdown();
  ImGui_ImplGlfw_Shutdown();
  ImPlot3D::DestroyContext();
  ImPlot::DestroyContext();
  ImGui::DestroyContext();
  if (_window)
    glfwDestroyWindow(_window);
  glfwTerminate();
}

int AppWindow::run() {
  using clock = std::chrono::steady_clock;
  const auto frame_budget =
      _opts.target_fps > 0
          ? std::chrono::microseconds(1'000'000 / _opts.target_fps)
          : std::chrono::microseconds(0);

  while (!glfwWindowShouldClose(_window)) {
    // MADS traps SIGINT/SIGTERM and only clears this flag: quit cleanly, so
    // the session is saved.
    if (!mads_process_running())
      glfwSetWindowShouldClose(_window, GLFW_TRUE);
    const auto frame_start = clock::now();
    glfwPollEvents();
    if (glfwGetWindowAttrib(_window, GLFW_ICONIFIED)) {
      std::this_thread::sleep_for(std::chrono::milliseconds(50));
      continue;
    }

    if (!_pending_ini.empty()) { // must happen outside a frame
      ImGui::LoadIniSettingsFromMemory(_pending_ini.c_str());
      _pending_ini.clear();
    }
    ImGui_ImplOpenGL3_NewFrame();
    ImGui_ImplGlfw_NewFrame();
    ImGui::NewFrame();
    draw_frame();
    ImGui::Render();

    int w, h;
    glfwGetFramebufferSize(_window, &w, &h);
    glViewport(0, 0, w, h);
    glClearColor(kClearColor.x, kClearColor.y, kClearColor.z, kClearColor.w);
    glClear(GL_COLOR_BUFFER_BIT);
    ImGui_ImplOpenGL3_RenderDrawData(ImGui::GetDrawData());
    glfwSwapBuffers(_window);
    if (_first_frame && _opts.stats)
      std::fprintf(stderr,
                   "stats: start-up %.0f ms (process start to first frame)\n",
                   std::chrono::duration<double, std::milli>(clock::now() -
                                                             _opts.started)
                       .count());
    _first_frame = false;
    if (_opts.stats)
      stats_tick();

    if (frame_budget.count() > 0) {
      const auto elapsed = clock::now() - frame_start;
      if (elapsed < frame_budget)
        std::this_thread::sleep_for(frame_budget - elapsed);
    }
  }
  return 0;
}

void AppWindow::connect(std::vector<std::string> args) {
  _receiver.reset(); // joins the old network thread first
  _receiver = std::make_unique<net::Receiver>(std::move(args));
}

void AppWindow::notify(std::string text, bool error) {
  _notice = std::move(text);
  _notice_error = error;
  if (error)
    std::fprintf(stderr, "mads-dashboard: %s\n", _notice.c_str());
}

nlohmann::json AppWindow::current_layout() const {
  auto j = layout_to_json(_views, _timeline.window, _buffer,
                          ImGui::SaveIniSettingsToMemory());
  auto &scripts = j["scripts"] = nlohmann::json::array();
  for (const auto &b : _scripts.bindings()) {
    scripts.push_back({{"script", b.script},
                       {"input", b.input},
                       {"output", b.output},
                       {"enabled", b.enabled}});
    if (!b.more_inputs.empty())
      scripts.back()["more_inputs"] = b.more_inputs;
  }
  auto &times = j["time_fields"] = nlohmann::json::object();
  for (const auto &[topic, tb] : _store.time_bases())
    times[topic] = {
        {"field", tb.field}, {"scale", tb.scale}, {"uptime", tb.uptime}};
  j["buffered"] = _store.buffered();
  return j;
}

void AppWindow::apply_layout(const nlohmann::json &j) {
  std::vector<std::string> warnings;
  Layout l = layout_from_json(j, warnings);
  for (const auto &w : warnings)
    std::fprintf(stderr, "mads-dashboard: layout: %s\n", w.c_str());
  _views = std::move(l.views);
  _next_view_id = l.next_view_id;
  _timeline.window = l.window;
  _buffer = l.buffer;
  _store.set_retention(_buffer);
  _pending_ini = l.imgui_ini;
  // how sources are read: set before data arrive (setting them clears data)
  if (auto it = j.find("time_fields"); it != j.end() && it->is_object())
    for (const auto &[topic, f] : it->items())
      if (f.is_object())
        _store.set_time_field(topic, f.value("field", ""),
                              f.value("scale", 1.0), f.value("uptime", false));
  if (auto it = j.find("buffered"); it != j.end() && it->is_array()) {
    for (const auto &k : _store.buffered())
      _store.set_buffered(k, false);
    for (const auto &k : *it)
      if (k.is_string())
        _store.set_buffered(k.get<std::string>(), true);
  }
  _scripts.set_window_width(_timeline.window); // before the runs start
  // script bindings: the views may plot their derived ~topics
  _scripts.scan(_script_folders);
  _scripts.clear_bindings();
  if (auto it = j.find("scripts"); it != j.end() && it->is_array())
    for (const auto &n : *it) {
      std::string err;
      if (n.is_object())
        err = _scripts.bind(
            n.value("script", ""), n.value("input", ""), n.value("output", ""),
            n.value("enabled", true),
            n.value("more_inputs", std::vector<std::string>{}));
      else if (n.is_string()) // saved before scripts were bound to fields
        err = "script " + n.get<std::string>() +
              ": run it again from the Sources tree (right-click > Run script)";
      if (!err.empty())
        std::fprintf(stderr, "mads-dashboard: layout: %s\n", err.c_str());
    }
  for (const auto &b : _scripts.bindings())
    if (!b.error.empty())
      std::fprintf(stderr, "mads-dashboard: layout: %s: %s\n", b.output.c_str(),
                   b.error.c_str());
}

void AppWindow::file_actions() {
  // Native dialogs block this (UI) thread only; the receiver keeps queueing.
  if (ImGui::MenuItem("Save layout...")) {
    auto path = pfd::save_file("Save layout", "layout.json",
                               {"Layout (*.json)", "*.json"})
                    .result();
    if (!path.empty()) {
      try {
        save_layout_file(path, current_layout());
        notify("layout saved to " + path);
      } catch (const std::exception &e) {
        notify(e.what(), true);
      }
    }
  }
  if (ImGui::MenuItem("Load layout...")) {
    auto paths =
        pfd::open_file("Load layout", "", {"Layout (*.json)", "*.json"})
            .result();
    if (!paths.empty()) {
      try {
        apply_layout(load_layout_file(paths.front()));
        notify("layout loaded from " + paths.front());
      } catch (const std::exception &e) {
        notify(e.what(), true);
      }
    }
  }
  ImGui::Separator();
  const bool any = _store.messages() > 0;
  const bool whole =
      ImGui::MenuItem("Export HDF5: whole session...", nullptr, false, any);
  const bool visible =
      ImGui::MenuItem("Export HDF5: timeline window...", nullptr, false, any);
  if (whole || visible) {
    auto path = pfd::save_file("Export HDF5", "mads_dashboard.h5",
                               {"HDF5 (*.h5 *.hdf5)", "*.h5 *.hdf5"})
                    .result();
    if (!path.empty()) {
      const double t1 = whole ? _store.latest_time() : _timeline.now;
      const double t0 = whole ? _store.first_time() : _timeline.begin();
      try {
        const auto st = data::export_hdf5(_store, path, t0, t1);
        notify("exported " + std::to_string(st.samples) + " samples to " +
               path);
      } catch (const std::exception &e) {
        notify(e.what(), true);
      }
    }
  }
}

void AppWindow::stats_message(const data::Message &m, double now_utc) {
  ++_stat_msgs;
  // end-to-end lag: the source's timestamp (ms resolution) to this frame
  const auto ts = m.payload.find("timestamp");
  if (ts != m.payload.end() && ts->is_object() && ts->contains("$date") &&
      (*ts)["$date"].is_string())
    if (auto t = data::parse_iso8601((*ts)["$date"].get<std::string>()))
      _stat_lags.push_back((now_utc - *t) * 1000);
}

void AppWindow::stats_tick() {
  ++_stat_frames;
  const double now = ImGui::GetTime();
  if (now - _stat_t0 < 1.0)
    return;
  const double dt = now - _stat_t0;
  double p50 = NAN, p99 = NAN, max = NAN;
  if (!_stat_lags.empty()) {
    std::sort(_stat_lags.begin(), _stat_lags.end());
    auto at = [&](double q) {
      return _stat_lags[std::min(_stat_lags.size() - 1,
                                 std::size_t(q * _stat_lags.size()))];
    };
    p50 = at(0.5);
    p99 = at(0.99);
    max = _stat_lags.back();
  }
  std::fprintf(stderr,
               "stats: %.1f fps, %.0f msg/s, lag ms p50 %.1f p99 %.1f max "
               "%.1f, %zu dropped, %zu keypaths, data %.1f MB, %zu views\n",
               _stat_frames / dt, _stat_msgs / dt, p50, p99, max,
               _receiver ? _receiver->dropped() : std::size_t(0),
               _store.series().size(), _store.memory_bytes() / 1e6,
               _views.size());
  _stat_t0 = now;
  _stat_frames = 0;
  _stat_msgs = 0;
  _stat_lags.clear();
}

void AppWindow::draw_frame() {
  // Network -> store, once per frame, on the UI thread (single owner).
  if (_receiver) {
    auto msgs = _receiver->drain();
    const double now_utc =
        std::chrono::duration<double>(
            std::chrono::system_clock::now().time_since_epoch())
            .count();
    _scripts.set_window_width(_timeline.window); // restarts runs reading it
    for (const auto &m : msgs) {
      const auto t = _store.ingest(m);
      if (_opts.stats)
        stats_message(m, now_utc);
      if (!t)
        continue;
      // derived data are timed like the sample they were computed from
      _scripts.on_message(m, *t, _derived, _store);
      for (const auto &d : _derived) // recv_time: time of the input sample
        _store.ingest_at(d, d.recv_time);
      _derived.clear();
    }
    const float dt = std::max(ImGui::GetIO().DeltaTime, 1e-3f);
    _msg_rate += 0.05 * (msgs.size() / dt - _msg_rate);
  }
  if (ImGui::GetTime() - _last_trim > 1.0) { // drop data older than the buffer
    _store.set_retention(_buffer);
    _store.trim();
    _scripts.scan(_script_folders); // reload edited scripts
    _last_trim = ImGui::GetTime();
  }
  if (!_timeline.paused)
    _timeline.now = _store.latest_time();
  _timeline.first = _store.first_time();
  if (!ImGui::GetIO().WantTextInput && ImGui::IsKeyPressed(ImGuiKey_Space))
    _timeline.paused = !_timeline.paused;

  draw_menu_bar();
  const ImGuiID dockspace_id = ImGui::DockSpaceOverViewport();
  if (!_layout_built) {
    build_default_layout(dockspace_id);
    _layout_built = true;
  }
  draw_sources();
  draw_scripts();
  draw_timeline();

  ImGui::Begin(kViewsWin);
  _views_dock = ImGui::GetWindowDockID(); // new views dock here as tabs
  { // faded logo, centred, at most 60% of the panel
    const ImVec2 lo = ImGui::GetWindowPos(), sz = ImGui::GetWindowSize();
    const float s = std::min(0.6f * sz.x / kLogoW, 0.6f * sz.y / kLogoH);
    const ImVec2 half(0.5f * s * kLogoW, 0.5f * s * kLogoH),
        c(lo.x + 0.5f * sz.x, lo.y + 0.5f * sz.y);
    ImGui::GetWindowDrawList()->AddImage(
        static_cast<ImTextureID>(_logo_tex), ImVec2(c.x - half.x, c.y - half.y),
        ImVec2(c.x + half.x, c.y + half.y), ImVec2(0, 0), ImVec2(1, 1),
        IM_COL32(255, 255, 255, 40));
  }
  ImGui::TextDisabled("Right-click a field in %s to create a view.",
                      kSourcesWin);
  ImGui::End();
  draw_views();
}

void AppWindow::draw_menu_bar() {
  if (ImGui::BeginMainMenuBar()) {
    if (ImGui::BeginMenu("File")) {
      if (ImGui::MenuItem("Connect..."))
        _open_connect = true;
      if (ImGui::MenuItem("Clear data"))
        _store.clear();
      if (ImGui::MenuItem("Reset saved settings..."))
        _open_reset = true;
      ImGui::SetItemTooltip("Delete the saved session and script folders: "
                            "the next start uses the defaults");
      ImGui::Separator();
      file_actions();
      ImGui::Separator();
      if (ImGui::MenuItem("Quit"))
        glfwSetWindowShouldClose(_window, GLFW_TRUE);
      ImGui::EndMenu();
    }
    ImGui::Separator();
    using State = net::Receiver::State;
    const State st = _receiver ? _receiver->state() : State::Stopped;
    const ImVec4 col = st == State::Connected ? ImVec4(0.4f, 0.9f, 0.4f, 1)
                       : st == State::Failed  ? ImVec4(1, 0.4f, 0.4f, 1)
                                              : ImVec4(0.9f, 0.8f, 0.3f, 1);
    ImGui::TextColored(col, "%s",
                       st == State::Connected    ? "connected"
                       : st == State::Connecting ? "connecting"
                       : st == State::Failed     ? "failed"
                                                 : "disconnected");
    if (_receiver)
      ImGui::TextDisabled("%s", _receiver->status().c_str());
    ImGui::Separator();
    ImGui::Text("%.0f msg/s", _msg_rate);
    ImGui::Separator();
    ImGui::Text("data %.1f MB", _store.memory_bytes() / 1e6);
    if (_receiver && _receiver->dropped() > 0)
      ImGui::TextColored(ImVec4(1, 0.4f, 0.4f, 1), "dropped %zu (overload)",
                         _receiver->dropped());
    ImGui::Separator();
    ImGui::TextDisabled("%.0f fps | MADS %s", ImGui::GetIO().Framerate,
                        app::mads_version());
    if (!_notice.empty()) {
      ImGui::Separator();
      if (_notice_error)
        ImGui::TextColored(ImVec4(1, 0.4f, 0.4f, 1), "%s", _notice.c_str());
      else
        ImGui::TextDisabled("%s", _notice.c_str());
    }
    ImGui::EndMainMenuBar();
  }
  draw_connect_popup();

  if (_open_reset) {
    ImGui::OpenPopup("Reset saved settings");
    _open_reset = false;
  }
  if (ImGui::BeginPopupModal("Reset saved settings", nullptr,
                             ImGuiWindowFlags_AlwaysAutoResize)) {
    ImGui::Text("Delete the saved session (views, docking, time fields, "
                "buffered fields, script runs)\nand the list of script "
                "folders? This cannot be undone.");
    ImGui::TextDisabled("%s", session_file().parent_path().string().c_str());
    ImGui::TextDisabled("This window is kept as it is, but not saved on "
                        "exit: restart for the defaults.");
    if (ImGui::Button("Delete")) {
      std::error_code ec1, ec2; // a missing file is fine
      std::filesystem::remove(session_file(), ec1);
      std::filesystem::remove(script::folders_file(), ec2);
      _save_session = false;
      if (ec1 || ec2)
        notify("reset settings: " + (ec1 ? ec1 : ec2).message(), true);
      else
        notify("saved settings deleted: restart for the defaults");
      ImGui::CloseCurrentPopup();
    }
    ImGui::SameLine();
    if (ImGui::Button("Cancel") || ImGui::IsKeyPressed(ImGuiKey_Escape))
      ImGui::CloseCurrentPopup();
    ImGui::EndPopup();
  }
}

void AppWindow::draw_connect_popup() {
  if (_open_connect) {
    ImGui::OpenPopup("Connect");
    _open_connect = false;
  }
  if (!ImGui::BeginPopupModal("Connect", nullptr,
                              ImGuiWindowFlags_AlwaysAutoResize))
    return;
  ImGui::RadioButton("Broker settings URI", &_connect_mode, 0);
  ImGui::SameLine();
  ImGui::RadioButton("Room (discovery)", &_connect_mode, 1);
  if (_connect_mode == 0)
    ImGui::InputText("URI", _uri, sizeof(_uri));
  else
    ImGui::InputText("Room", _room, sizeof(_room));
  ImGui::InputText("Topics", _topics, sizeof(_topics));
  ImGui::TextDisabled("space-separated, MQTT wildcards ok; empty = settings");

  ImGui::Separator();
  ImGui::Checkbox("Encrypted (CURVE)", &_crypto);
  net::ConnectForm form{
      _connect_mode == 1, _uri,        _room,      _topics, _crypto,
      _keys_dir,          _client_key, _broker_key};
  if (_crypto) {
    if (!_keys_dir[0])
      std::snprintf(_keys_dir, sizeof _keys_dir, "%s",
                    net::default_keys_dir().c_str());
    ImGui::InputText("Keys folder", _keys_dir, sizeof(_keys_dir));
    ImGui::SameLine();
    if (ImGui::Button("Browse...")) {
      auto dir = pfd::select_folder("CURVE keys folder", _keys_dir).result();
      if (!dir.empty())
        std::snprintf(_keys_dir, sizeof _keys_dir, "%s", dir.c_str());
    }
    ImGui::InputText("Client key", _client_key, sizeof(_client_key));
    ImGui::InputText("Broker key", _broker_key, sizeof(_broker_key));
    ImGui::TextDisabled("needs <client>.key, <client>.pub and <broker>.pub; "
                        "the broker needs <client>.pub");
    form.keys_dir = _keys_dir;
    for (const auto &m : net::missing_key_files(form))
      ImGui::TextColored(ImVec4(1, 0.4f, 0.4f, 1), "missing: %s", m.c_str());
  }
  if (ImGui::Button("Connect")) {
    connect(net::connect_args(form));
    ImGui::CloseCurrentPopup();
  }
  ImGui::SameLine();
  if (ImGui::Button("Cancel"))
    ImGui::CloseCurrentPopup();
  ImGui::EndPopup();
}

namespace {
void open_folder(const std::filesystem::path &dir) {
#if defined(_WIN32)
  const std::string cmd = "explorer \"" + dir.string() + "\"";
#elif defined(__APPLE__)
  const std::string cmd = "open \"" + dir.string() + "\"";
#else
  const std::string cmd = "xdg-open \"" + dir.string() + "\" &";
#endif
  std::system(cmd.c_str()); // no error to show: the file manager reports it
}

/// `~` for the home folder, and only the last two folders of a long path.
std::string short_path(const std::filesystem::path &dir) {
  std::string s = dir.string();
  const char *home = std::getenv("HOME");
  if (home && *home && s.starts_with(home))
    s = "~" + s.substr(std::strlen(home));
  if (s.size() > 28 && dir.has_parent_path())
    s = ".../" + (dir.parent_path().filename() / dir.filename()).string();
  return s;
}
} // namespace

void AppWindow::draw_scripts() {
  ImGui::SetNextWindowDockID(_sources_dock, ImGuiCond_FirstUseEver);
  ImGui::Begin(kScriptsWin);
  ImGui::TextDisabled("To run a script: right-click a field in %s.",
                      kSourcesWin);
  std::vector<std::filesystem::path> folders = _script_folders;
  if (ImGui::Button("Add folder...")) {
    const std::filesystem::path d =
        pfd::select_folder("Add scripts folder").result();
    if (!d.empty() && std::ranges::find(folders, d) == folders.end())
      folders.push_back(d);
  }
  // changes are applied after the loops, which iterate over the bindings
  std::optional<std::pair<std::string, bool>> toggle;
  std::optional<std::string> remove;
  const auto red = ImVec4(1, 0.4f, 0.4f, 1);
  auto draw_bindings = [&](const std::string &script) {
    bool any = false;
    for (const auto &b : _scripts.bindings()) {
      if (b.script != script)
        continue;
      any = true;
      ImGui::PushID(b.output.c_str());
      if (ImGui::SmallButton("x")) // first: long names cannot push it away
        remove = b.output;
      ImGui::SetItemTooltip("Stop and remove, with its data");
      ImGui::SameLine();
      bool on = b.enabled;
      if (ImGui::Checkbox(b.output.c_str(), &on))
        toggle = {b.output, on};
      std::string from = b.input;
      for (const auto &k : b.more_inputs)
        from += ", " + k;
      ImGui::SetItemTooltip("%s -> %s", from.c_str(), b.output.c_str());
      ImGui::SameLine();
      if (!b.error.empty())
        ImGui::TextColored(red, "error");
      else if (!b.enabled)
        ImGui::TextDisabled("off");
      else if (b.calls > 0)
        ImGui::TextDisabled("%zu calls, %.1f us/call", b.calls,
                            b.total_us / b.calls);
      else
        ImGui::TextDisabled("waiting for data");
      if (!b.error.empty())
        ImGui::TextWrapped("%s", b.error.c_str());
      if (!b.printed.empty()) { // last line of the script's print()
        ImGui::PushStyleColor(ImGuiCol_Text,
                              ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled));
        ImGui::TextWrapped("> %s", b.printed.c_str());
        ImGui::PopStyleColor();
      }
      ImGui::PopID();
    }
    return any;
  };
  for (std::size_t i = 0; i < _script_folders.size(); ++i) {
    const auto &dir = _script_folders[i];
    ImGui::PushID(static_cast<int>(i));
    std::error_code ec;
    const bool exists = std::filesystem::is_directory(dir, ec);
    const bool open = ImGui::TreeNodeEx("##folder",
                                        ImGuiTreeNodeFlags_DefaultOpen |
                                            ImGuiTreeNodeFlags_SpanAvailWidth,
                                        "%s", short_path(dir).c_str());
    if (ImGui::IsItemHovered())
      ImGui::SetTooltip("%s%s", dir.string().c_str(),
                        exists ? "" : " (not found)");
    if (ImGui::BeginPopupContextItem()) {
      if (ImGui::MenuItem("Open folder", nullptr, false, exists))
        open_folder(dir);
      // the default folder (examples, always first) cannot be removed
      if (ImGui::MenuItem("Remove folder", nullptr, false, i > 0))
        std::erase(folders, dir);
      ImGui::EndPopup();
    }
    if (open) {
      bool any = false;
      for (const auto &sc : _scripts.scripts()) {
        if (sc.path.parent_path() != dir)
          continue;
        any = true;
        ImGui::PushID(sc.path.string().c_str());
        ImGui::TextUnformatted(sc.name.c_str());
        if (!sc.ok()) {
          ImGui::SameLine();
          ImGui::TextColored(red, "error");
          ImGui::TextWrapped("%s", sc.error.c_str());
        }
        // the bindings run the loaded script of that name: list them there
        // (or under a broken one, when no script of that name loads)
        const bool owner =
            sc.ok() || std::ranges::none_of(_scripts.scripts(), [&](auto &o) {
              return o.name == sc.name && o.ok();
            });
        ImGui::Indent();
        if (owner && !draw_bindings(sc.name) && sc.ok())
          ImGui::TextDisabled("not running");
        ImGui::Unindent();
        ImGui::PopID();
      }
      if (!any)
        ImGui::TextDisabled("%s", exists ? "no scripts" : "folder not found");
      ImGui::TreePop();
    }
    ImGui::PopID();
  }
  // bindings whose script is in no folder: still listed, to remove them
  std::vector<std::string> missing;
  for (const auto &b : _scripts.bindings())
    if (std::ranges::none_of(_scripts.scripts(),
                             [&](auto &sc) { return sc.name == b.script; }) &&
        std::ranges::find(missing, b.script) == missing.end())
      missing.push_back(b.script);
  for (const auto &name : missing) {
    ImGui::PushID(name.c_str());
    ImGui::TextColored(red, "%s.lua (not found)", name.c_str());
    ImGui::Indent();
    draw_bindings(name);
    ImGui::Unindent();
    ImGui::PopID();
  }
  if (toggle)
    _scripts.set_enabled(toggle->first, toggle->second);
  if (remove) {
    _scripts.unbind(*remove);
    _store.erase_topic(*remove);
  }
  if (folders != _script_folders) { // added or removed: persist, rescan
    _script_folders = std::move(folders);
    try {
      script::save_script_folders(_script_folders);
    } catch (const std::exception &e) {
      notify(e.what(), true);
    }
    _scripts.scan(_script_folders);
  }
  ImGui::End();
}

void AppWindow::draw_sources() {
  ImGui::Begin(kSourcesWin);
  _sources_dock = ImGui::GetWindowDockID();
  // Keys are sorted, so all keys under one node are contiguous: walk them
  // keeping a stack of open tree nodes.
  std::vector<std::string> stack;
  std::string closed; // prefix of a collapsed node: skip keys under it
  for (const auto &[key, s] : _store.series()) {
    if (!closed.empty() && key.starts_with(closed) &&
        (key[closed.size()] == '/' || key[closed.size()] == '['))
      continue;
    std::vector<std::string> comps;
    for (std::size_t a = 1, b; a <= key.size(); a = b + 1) {
      b = std::min(key.find('/', a), key.size());
      comps.push_back(key.substr(a, b - a));
    }
    std::size_t common = 0;
    while (common < stack.size() && common + 1 < comps.size() &&
           stack[common] == comps[common])
      ++common;
    while (stack.size() > common) {
      ImGui::TreePop();
      stack.pop_back();
    }
    bool visible = true;
    std::string path;
    for (std::size_t i = 0; i < stack.size(); ++i)
      path += "/" + comps[i];
    for (std::size_t i = stack.size(); i + 1 < comps.size(); ++i) {
      path += "/" + comps[i];
      const bool open = ImGui::TreeNode(path.c_str(), "%s", comps[i].c_str());
      if (ImGui::BeginPopupContextItem(path.c_str())) {
        draw_node_menu(path);
        ImGui::EndPopup();
      }
      if (!open) {
        closed = path;
        visible = false;
        break;
      }
      stack.push_back(comps[i]);
    }
    if (!visible)
      continue;
    closed.clear();

    const bool is_time = _store.is_time_field(key);
    const bool buffered = _store.is_buffered(key);
    if (is_time)
      ImGui::PushStyleColor(ImGuiCol_Text,
                            ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled));
    ImGui::TreeNodeEx(key.c_str(),
                      ImGuiTreeNodeFlags_Leaf |
                          ImGuiTreeNodeFlags_NoTreePushOnOpen |
                          ImGuiTreeNodeFlags_SpanAvailWidth,
                      is_time    ? "%s (time scale)"
                      : buffered ? "%s (buffered)"
                                 : "%s",
                      comps.back().c_str());
    if (is_time)
      ImGui::PopStyleColor();
    if (ImGui::BeginPopupContextItem(key.c_str())) {
      draw_source_menu(key, s);
      ImGui::EndPopup();
    }
    if (ImGui::IsItemHovered())
      ImGui::SetTooltip("%s\n%s", key.c_str(),
                        s.last.dump().substr(0, 200).c_str());
    ImGui::SameLine();
    if (s.kind == data::Kind::Number || s.kind == data::Kind::Bool ||
        s.kind == data::Kind::String)
      ImGui::TextDisabled("%s", s.last.dump().c_str());
    else if (s.kind == data::Kind::Array)
      ImGui::TextDisabled("[%zu]", s.last.size());
    else if (s.kind == data::Kind::Matrix)
      ImGui::TextDisabled("[%zux%zu]", s.last.size(), s.last.front().size());
  }
  while (!stack.empty()) {
    ImGui::TreePop();
    stack.pop_back();
  }
  if (_pending_time) { // safe now: the tree is no longer iterating
    _store.set_time_field(_pending_time->topic, _pending_time->field,
                          _pending_time->scale, _pending_time->uptime);
    _pending_time.reset();
  }
  if (_pending_buffered) {
    _store.set_buffered(_pending_buffered->first, _pending_buffered->second);
    _pending_buffered.reset();
  }
  if (_pending_remove) { // a script output: its run and its data
    _scripts.unbind(*_pending_remove);
    _store.erase_topic(*_pending_remove);
    _pending_remove.reset();
  }
  if (_store.series().empty())
    ImGui::TextDisabled("(no data yet)");
  ImGui::End();
}

void AppWindow::draw_node_menu(const std::string &path) {
  const std::string topic = _store.topic_of(path);
  const auto &tb = _store.time_base(topic);
  if (path == "/" + topic && _store.has_topic(topic)) {
    ImGui::TextDisabled("time: %s%s%s",
                        tb.field.empty() ? "MADS timecode" : tb.field.c_str(),
                        tb.scale == 1e-3   ? " [ms]"
                        : tb.scale == 1e-6 ? " [us]"
                                           : "",
                        tb.uptime ? " since boot" : "");
    if (!tb.field.empty() && ImGui::MenuItem("Use MADS timecode as time"))
      _pending_time = PendingTime{topic, ""};
    if (topic.starts_with('~') && ImGui::MenuItem(("Remove " + topic).c_str()))
      _pending_remove = topic;
    if (topic.starts_with('~'))
      ImGui::SetItemTooltip("Stops the script run writing it and drops its "
                            "data");
  } else {
    ImGui::TextDisabled("%s", path.c_str());
  }
  std::string xk, yk;
  if (!curve_pair(_store, path, xk, yk))
    return;
  if (ImGui::MenuItem("New XY curve view")) {
    for (const auto &type : view_types())
      if (std::string(type.name) == "XY curve") {
        auto v = type.make(_next_view_id++);
        static_cast<CurveView &>(*v).add_pair(xk, yk);
        _views.push_back(std::move(v));
      }
  }
  for (auto &v : _views) // another curve in the same plot: one more pair
    if (auto *c = dynamic_cast<CurveView *>(v.get());
        c && ImGui::MenuItem(("Add to " +
                              v->title().substr(0, v->title().find("###")))
                                 .c_str()))
      c->add_pair(xk, yk);
}

void AppWindow::draw_source_menu(const std::string &key,
                                 const data::Series &s) {
  const std::string topic = _store.topic_of(key);
  const bool is_time = _store.is_time_field(key);
  const auto &tb = _store.time_base(topic);
  const char *tip = "Times of every sample of this topic come from this field "
                    "(an array: one time per sample of buffered fields); its "
                    "received data are cleared";
  if (!data::Store::can_be_time(key, s) || (is_time && tb.field.empty())) {
    // not a time, or the MADS timecode: back to it from the topic's menu
  } else if (key.ends_with("/$date")) { // a date has no unit
    if (!is_time && ImGui::MenuItem(("Use as time of " + topic).c_str()))
      _pending_time = PendingTime{topic, key};
    ImGui::SetItemTooltip("%s", tip);
    ImGui::Separator();
  } else {
    if (ImGui::BeginMenu(("Use as time of " + topic).c_str())) {
      static constexpr std::pair<const char *, double> kUnits[] = {
          {"seconds", 1}, {"milliseconds", 1e-3}, {"microseconds", 1e-6}};
      for (const bool uptime : {false, true}) {
        ImGui::PushID(uptime); // same unit names in both groups
        if (uptime) {
          ImGui::Separator();
          ImGui::TextDisabled("Since boot (no wall clock):");
        }
        for (const auto &[unit, scale] : kUnits) {
          const bool on = is_time && tb.scale == scale && tb.uptime == uptime;
          if (ImGui::MenuItem(unit, nullptr, on) && !on)
            _pending_time = PendingTime{topic, key, scale, uptime};
          if (uptime)
            ImGui::SetItemTooltip("A counter from the device's boot: aligned "
                                  "to the time of reception");
        }
        ImGui::PopID();
      }
      if (is_time) {
        ImGui::Separator();
        if (ImGui::MenuItem("MADS timecode"))
          _pending_time = PendingTime{topic, ""};
        ImGui::SetItemTooltip("Back to the default time of the topic");
      }
      ImGui::EndMenu();
    }
    ImGui::SetItemTooltip("%s", tip);
    ImGui::Separator();
  }
  const bool buffered = _store.is_buffered(key);
  if (buffered || s.kind == data::Kind::Array || s.kind == data::Kind::Matrix) {
    if (ImGui::MenuItem("Buffered (chunks of samples)", nullptr, buffered))
      _pending_buffered = {key, !buffered};
    ImGui::SetItemTooltip("Each element of this field is one sample, timed "
                          "between this chunk and the previous one (or by an "
                          "array time field); its received data are cleared");
    ImGui::Separator();
  }
  bool any = false;
  for (const auto &type : view_types()) {
    if (!type.accepts(s.kind))
      continue;
    any = true;
    if (ImGui::MenuItem((std::string("New ") + type.name + " view").c_str())) {
      auto v = type.make(_next_view_id++);
      v->add_source(key);
      _views.push_back(std::move(v));
    }
  }
  if (!any)
    ImGui::TextDisabled("No view for this kind of data");
  for (auto &v : _views)
    if (v->accepts(s.kind) &&
        ImGui::MenuItem(
            ("Add to " + v->title().substr(0, v->title().find("###"))).c_str()))
      v->add_source(key);
  if (topic.starts_with('~')) // derived data are not script inputs (no loops)
    return;
  ImGui::Separator();
  if (!ImGui::BeginMenu("Run script"))
    return;
  bool scripts = false;
  for (const auto &sc : _scripts.scripts()) {
    if (!sc.ok() || !sc.accepts_kind(s.kind))
      continue;
    scripts = true;
    if (!ImGui::BeginMenu(sc.name.c_str()))
      continue;
    if (ImGui::IsWindowAppearing()) {
      std::snprintf(_bind_output, sizeof _bind_output, "%s",
                    _scripts.default_output(sc.name, key).c_str());
      _bind_more.clear();
    }
    bool picked = true; // every further input has its field
    if (!sc.inputs.empty()) {
      _bind_more.resize(sc.inputs.size() - 1);
      ImGui::TextDisabled("%s = %s", sc.inputs[0].c_str(), key.c_str());
      for (std::size_t i = 0; i < _bind_more.size(); ++i) {
        std::string &field = _bind_more[i];
        ImGui::SetNextItemWidth(ImGui::CalcTextSize("M").x * 32);
        ImGui::PushID(static_cast<int>(i));
        if (ImGui::BeginCombo(sc.inputs[i + 1].c_str(), field.c_str())) {
          for (const auto &[k, other] : _store.series())
            if (sc.accepts_kind(other.kind) && _store.topic_of(k) == topic &&
                ImGui::Selectable(k.c_str(), k == field))
              field = k;
          ImGui::EndCombo();
        }
        ImGui::PopID();
        picked = picked && !field.empty();
      }
    }
    ImGui::TextDisabled("Output topic");
    ImGui::SetNextItemWidth(ImGui::CalcTextSize("M").x * 32);
    const bool enter =
        ImGui::InputText("##output", _bind_output, sizeof _bind_output,
                         ImGuiInputTextFlags_EnterReturnsTrue);
    const std::string err = _scripts.output_error(_bind_output);
    if (!err.empty())
      ImGui::TextColored(ImVec4(1, 0.4f, 0.4f, 1), "%s", err.c_str());
    const bool ready = err.empty() && picked;
    if (ImGui::MenuItem("Run", nullptr, false, ready) || (enter && ready)) {
      _scripts.bind(sc.name, key, _bind_output, true, _bind_more);
      ImGui::CloseCurrentPopup(); // closes the whole menu chain
    }
    ImGui::EndMenu();
  }
  if (!scripts)
    ImGui::TextDisabled("No script accepts this kind of data");
  ImGui::EndMenu();
}

void AppWindow::draw_timeline() {
  ImGui::Begin(kTimelineWin);
  if (ImGui::Button(_timeline.paused ? "Resume (space)" : "Pause (space)"))
    _timeline.paused = !_timeline.paused;

  // Common window: 1-2-5 steps up to 1000 s, then "all" (0).
  static constexpr double kSteps[] = {1,   2,   5,   10,   20, 50,
                                      100, 200, 500, 1000, 0};
  constexpr int kAll = int(std::size(kSteps)) - 1;
  int idx = kAll;
  for (int i = 0; i < kAll; ++i)
    if (_timeline.window > 0 && _timeline.window <= kSteps[i] * 1.0001) {
      idx = i;
      break;
    }
  char label[32];
  if (idx == kAll)
    std::snprintf(label, sizeof label, "all");
  else
    std::snprintf(label, sizeof label, "%g s", kSteps[idx]);
  ImGui::SameLine();
  ImGui::SetNextItemWidth(160);
  if (ImGui::SliderInt("window", &idx, 0, kAll, label,
                       ImGuiSliderFlags_NoInput))
    _timeline.window = kSteps[idx];
  ImGui::SetItemTooltip("Data shown or used by every view: time-series span, "
                        "trace length, histogram/boxplot/spectrum input");

  ImGui::SameLine();
  ImGui::SetNextItemWidth(90);
  if (ImGui::InputDouble("buffer [s]", &_buffer, 0, 0, "%.0f"))
    _buffer = std::max(0.0, _buffer);
  ImGui::SetItemTooltip("Data older than this are dropped (0 = keep all)");

  ImGui::SameLine();
  const double day = std::fmod(_timeline.now, 86400.0);
  const int t = (int)day;
  ImGui::Text("  %02d:%02d:%02d.%03d UTC  %s", t / 3600, t / 60 % 60, t % 60,
              (int)((day - t) * 1000),
              _timeline.paused ? "(paused)" : "(live)");
  ImGui::Text("%zu messages, %zu keypaths. Double-click a plot: autoscale; "
              "drag or zoom: manual.",
              _store.messages(), _store.series().size());
  // Review: while paused, scrub `now` over everything buffered.
  ImGui::BeginDisabled(!_timeline.paused || _store.messages() == 0);
  ImGui::SetNextItemWidth(-FLT_MIN);
  double now = _timeline.now;
  const double t0 = _store.first_time(), t1 = _store.latest_time();
  char scrub[32];
  const int st = (int)std::fmod(now, 86400.0);
  std::snprintf(scrub, sizeof scrub, "%02d:%02d:%02d", st / 3600, st / 60 % 60,
                st % 60);
  if (ImGui::SliderScalar("##scrub", ImGuiDataType_Double, &now, &t0, &t1,
                          scrub))
    _timeline.now = now;
  ImGui::EndDisabled();
  ImGui::End();
}

void AppWindow::draw_views() {
  for (auto it = _views.begin(); it != _views.end();) {
    View &v = **it;
    bool open = true;
    ImGui::SetNextWindowDockID(_views_dock, ImGuiCond_FirstUseEver);
    if (ImGui::Begin(v.title().c_str(), &open, ImGuiWindowFlags_MenuBar)) {
      if (ImGui::BeginMenuBar()) {
        if (ImGui::BeginMenu("Sources")) {
          std::string remove;
          for (const auto &k : v.sources())
            if (ImGui::MenuItem(("Remove " + k).c_str()))
              remove = k;
          if (!remove.empty())
            v.remove_source(remove);
          ImGui::EndMenu();
        }
        if (ImGui::BeginMenu("Options")) {
          v.draw_options();
          ImGui::EndMenu();
        }
        ImGui::EndMenuBar();
      }
      v.draw(_store, _timeline);
    }
    ImGui::End();
    it = open ? it + 1 : _views.erase(it);
  }
}

void AppWindow::build_default_layout(unsigned int dockspace_id) {
  // Respect a layout restored from imgui.ini.
  if (ImGui::DockBuilderGetNode(dockspace_id) &&
      ImGui::DockBuilderGetNode(dockspace_id)->IsSplitNode())
    return;

  ImGui::DockBuilderRemoveNode(dockspace_id);
  ImGui::DockBuilderAddNode(dockspace_id, ImGuiDockNodeFlags_DockSpace);
  ImGui::DockBuilderSetNodeSize(dockspace_id,
                                ImGui::GetMainViewport()->WorkSize);

  ImGuiID center = dockspace_id;
  ImGuiID bottom = ImGui::DockBuilderSplitNode(center, ImGuiDir_Down, 0.18f,
                                               nullptr, &center);
  ImGuiID left = ImGui::DockBuilderSplitNode(center, ImGuiDir_Left, 0.22f,
                                             nullptr, &center);

  ImGui::DockBuilderDockWindow(kSourcesWin, left);
  ImGui::DockBuilderDockWindow(kScriptsWin, left);
  ImGui::DockBuilderDockWindow(kTimelineWin, bottom);
  ImGui::DockBuilderDockWindow(kViewsWin, center);
  ImGui::DockBuilderFinish(dockspace_id);
}

} // namespace mads_dash::ui
