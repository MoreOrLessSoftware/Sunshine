/**
 * @file src/display_restore.h
 * @brief Declarations for restoring the displays, such as after a stream that didn't end cleanly.
 */
#pragma once

// standard includes
#include <functional>
#include <string>
#include <vector>

// lib includes
#include <nlohmann/json.hpp>

// local includes
#include "plugins.h"

namespace display_restore {
  /**
   * @brief What one step of a restore did.
   */
  struct step_t {
    std::string kind;  ///< `session`, `plugin`, `settings` or `displays`.
    std::string name;  ///< The plugin's name, for a `plugin` step.
    bool ok = false;  ///< Whether the step succeeded.
    std::string error;  ///< Why it didn't, when `ok` is `false`.
  };

  /**
   * @brief The steps of a restore, so tests can replace them.
   */
  struct steps_t {
    std::function<bool()> session_running;  ///< Whether a session is running.
    std::function<void()> end_session;  ///< Ends the session, waiting for the app's Undo commands.
    std::function<std::vector<plugins::restore_result_t>()> plugin_scripts;  ///< Runs the plugins' restore displays scripts.
    std::function<bool()> reset_settings;  ///< Clears Sunshine's own saved display settings.
    std::function<bool()> turn_on_displays;  ///< Turns on every connected display.
  };

  /**
   * @brief Return the steps that restore the host's displays.
   *
   * @return Steps that end the session, run the plugins' restore displays scripts, clear Sunshine's saved display
   *         settings and turn on every connected display.
   */
  steps_t default_steps();

  /**
   * @brief Restore the displays: end any session, let plugins undo what they did, clear Sunshine's saved display
   * settings and turn on every connected display.
   *
   * Every step runs even when one before it failed, so as much as possible is put back.
   *
   * @param steps The steps to run.
   * @return What each step did, in order. The session step is only there when a session was running.
   */
  std::vector<step_t> run(const steps_t &steps);

  /**
   * @brief Start restoring the displays in the background, unless a restore is running already.
   *
   * @return `true` if this started one, `false` if one was running already.
   */
  bool start();

  /**
   * @brief Return the state of the latest restore.
   *
   * @return An object with `running`, and `steps`, what the latest finished restore did (empty before the first).
   *         Each step has `kind`, `ok` and, when set, `name` and `error`.
   */
  nlohmann::json status();

  /**
   * @brief Replace the steps that start() runs.
   *
   * @param steps The steps to run.
   */
  void set_steps_for_testing(steps_t steps);

  /**
   * @brief Restore the default steps and forget the latest restore, waiting for one that is running.
   */
  void reset_for_testing();

  /**
   * @brief Wait until a restore started with start() has finished.
   */
  void wait_for_testing();
}  // namespace display_restore
