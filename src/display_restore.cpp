/**
 * @file src/display_restore.cpp
 * @brief Definitions for restoring the displays, such as after a stream that didn't end cleanly.
 */
// header include
#include "display_restore.h"

// standard includes
#include <mutex>
#include <thread>
#include <utility>

// local includes
#include "display_device.h"
#include "logging.h"
#include "nvhttp.h"
#include "process.h"
#include "rtsp.h"

using namespace std::literals;

namespace display_restore {
  namespace {
    /**
     * @brief The latest restore and the steps a restore runs.
     */
    struct state_t {
      std::mutex mutex;  ///< Guards every other member.
      steps_t steps = default_steps();  ///< Steps start() runs.
      bool running = false;  ///< Whether a restore is running.
      std::vector<step_t> last;  ///< What the latest finished restore did.
      std::jthread worker;  ///< Thread running the latest restore.
    };

    /**
     * @brief Return the process-wide restore state.
     *
     * @return The state.
     */
    state_t &state() {
      static state_t instance;
      return instance;
    }
  }  // namespace

  steps_t default_steps() {
    return {
      .session_running = [] {
        return proc::proc.running() > 0 || rtsp_stream::session_count() > 0;
      },
      .end_session = nvhttp::quit_session,
      .plugin_scripts = plugins::run_restore_display_scripts,
      .reset_settings = display_device::reset_persistence,
      .turn_on_displays = [] {
        return display_device::turn_on_all_displays();
      },
    };
  }

  std::vector<step_t> run(const steps_t &steps) {
    std::vector<step_t> done;
    if (steps.session_running()) {
      BOOST_LOG(info) << "Ending the current session to restore the displays"sv;
      steps.end_session();
      done.push_back({.kind = "session", .ok = true});
    }

    for (auto &result : steps.plugin_scripts()) {
      done.push_back({.kind = "plugin", .name = std::move(result.name), .ok = result.ok, .error = std::move(result.error)});
    }

    const bool reset = steps.reset_settings();
    done.push_back({.kind = "settings", .ok = reset, .error = reset ? "" : "couldn't clear Sunshine's saved display settings"});

    // Last, so the plugins and Sunshine can't turn displays off again afterwards
    const bool on = steps.turn_on_displays();
    done.push_back({.kind = "displays", .ok = on, .error = on ? "" : "couldn't turn on every connected display"});
    return done;
  }

  bool start() {
    auto &s = state();
    std::scoped_lock lock {s.mutex};
    if (s.running) {
      return false;
    }
    s.running = true;
    BOOST_LOG(info) << "Restoring the displays"sv;
    // The previous restore has finished, so this only joins its thread
    s.worker = std::jthread([&s, steps = s.steps] {
      auto done = run(steps);
      std::scoped_lock lock {s.mutex};
      s.last = std::move(done);
      s.running = false;
      BOOST_LOG(info) << "Finished restoring the displays"sv;
    });
    return true;
  }

  nlohmann::json status() {
    auto &s = state();
    std::scoped_lock lock {s.mutex};
    auto steps = nlohmann::json::array();
    for (const auto &step : s.last) {
      nlohmann::json entry {{"kind", step.kind}, {"ok", step.ok}};
      if (!step.name.empty()) {
        entry["name"] = step.name;
      }
      if (!step.error.empty()) {
        entry["error"] = step.error;
      }
      steps.push_back(std::move(entry));
    }
    return {{"running", s.running}, {"steps", std::move(steps)}};
  }

  void set_steps_for_testing(steps_t steps) {
    auto &s = state();
    std::scoped_lock lock {s.mutex};
    s.steps = std::move(steps);
  }

  void wait_for_testing() {
    auto &s = state();
    std::jthread worker;
    {
      std::scoped_lock lock {s.mutex};
      worker = std::move(s.worker);
    }
    // Destroying the thread joins it
  }

  void reset_for_testing() {
    wait_for_testing();
    auto &s = state();
    std::scoped_lock lock {s.mutex};
    s.steps = default_steps();
    s.last.clear();
  }
}  // namespace display_restore
