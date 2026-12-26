/**
 * @file src/process.h
 * @brief Declarations for the startup and shutdown of the apps started by a streaming Session.
 */
#pragma once

#ifndef __kernel_entry
  /**
   * @def __kernel_entry
   * @brief Macro for kernel entry.
   */
  #define __kernel_entry
#endif

// standard includes
#include <chrono>
#include <optional>
#include <system_error>
#include <unordered_map>

// lib includes
#include <boost/process/v1.hpp>
#include <nlohmann/json.hpp>

// local includes
#include "client_commands.h"
#include "config.h"
#include "platform/common.h"
#include "plugins.h"
#include "rtsp.h"
#include "utility.h"

/**
 * @def DEFAULT_APP_IMAGE_PATH
 * @brief Macro for DEFAULT APP IMAGE PATH.
 */
#define DEFAULT_APP_IMAGE_PATH SUNSHINE_ASSETS_DIR "/box.png"

namespace proc {
  /**
   * @brief Boost.Process pipe stream used for child-process I/O.
   */
  using file_t = util::safe_ptr_v2<FILE, int, fclose>;

  /**
   * @brief Parsed command arguments used when launching a child process.
   */
  typedef config::prep_cmd_t cmd_t;

  /**
   * @brief How one side of a prep command ended.
   */
  struct prep_result_t {
    int exit_code;  ///< The command's exit code, or -1 when it couldn't run.
    std::error_code ec;  ///< Why the command couldn't run or be waited for.
  };

  /**
   * @brief Resolve the options of plugin commands for the client streaming.
   *
   * @param cmds Preparation commands of an application.
   * @param app_overrides The application's `plugin-options`.
   * @param client_uuid UUID of the client streaming, or empty for none.
   * @return The commands with each plugin command's environment rebuilt by `plugins::stream_env()`, leaving out
   *         those of plugins the client turned off or that no longer exist, and those of every plugin that sets up
   *         the display after the first one that runs. Other commands are unchanged.
   */
  std::vector<cmd_t> resolve_plugin_cmds(const std::vector<cmd_t> &cmds, const nlohmann::json &app_overrides, const std::string &client_uuid);

  /**
   * pre_cmds -- guaranteed to be executed unless any of the commands fail.
   * detached -- commands detached from Sunshine
   * cmd -- Runs indefinitely until:
   *    No session is running and a different set of commands it to be executed
   *    Command exits
   * working_dir -- the process working directory. This is required for some games to run properly.
   * cmd_output --
   *    empty    -- The output of the commands are appended to the output of sunshine
   *    "null"   -- The output of the commands are discarded
   *    filename -- The output of the commands are appended to filename
   */
  struct ctx_t {
    std::vector<cmd_t> prep_cmds;  ///< Prep cmds run when the app starts and stops.
    std::vector<cmd_t> connect_cmds;  ///< Prep cmds run when a client resumes the running app and when the last client leaves it running.

    /**
     * Some applications, such as Steam, either exit quickly, or keep running indefinitely.
     *
     * Apps that launch normal child processes and terminate will be handled by the process
     * grouping logic (wait_all). However, apps that launch child processes indirectly or
     * into another process group (such as UWP apps) can only be handled by the auto-detach
     * heuristic which catches processes that exit 0 very quickly, but we won't have proper
     * process tracking for those.
     *
     * For cases where users just want to kick off a background process and never manage the
     * lifetime of that process, they can use detached commands for that.
     */
    std::vector<std::string> detached;

    std::string name;  ///< Human-readable name for this item.
    std::string cmd;  ///< Command line used to launch the application.
    std::string working_dir;  ///< Working dir.
    std::string output;  ///< Captured output from the launched process.
    std::string image_path;  ///< Image path.
    std::string id;  ///< Stable identifier for the configured application.
    std::string display_plugin;  ///< Name of an active plugin that sets up the display for this app; empty when Sunshine's display device configuration applies.
    std::vector<client_commands::command_t> client_commands;  ///< Commands a client can run from its overlay menu while this app is streamed.
    std::vector<std::string> exclude_plugins;  ///< IDs of plugins this app opted out of.
    nlohmann::json plugin_options = nlohmann::json::object();  ///< Plugin option values this app overrides, keyed by plugin ID.
    bool elevated;  ///< Whether the process should be launched elevated.
    bool auto_detach;  ///< Whether the process should detach automatically.
    bool wait_all;  ///< Whether Sunshine waits for all child processes.
    std::chrono::seconds exit_timeout;  ///< Exit timeout.
  };

  /**
   * @brief Tracks launched child processes and terminates them during shutdown.
   */
  class proc_t {
  public:
    KITTY_DEFAULT_CONSTR_MOVE_THROW(proc_t)

    /**
     * @brief Construct a process manager.
     *
     * @param env Environment used when launching processes.
     * @param apps Application launch contexts.
     */
    proc_t(
      boost::process::v1::environment &&env,
      std::vector<ctx_t> &&apps
    ):
        _app_id(0),
        _env(std::move(env)),
        _apps(std::move(apps)) {
    }

    /**
     * @brief Launch the configured application process.
     *
     * @param app_id App ID.
     * @param launch_session Launch session.
     * @return Process exit code or launch error status.
     */
    int execute(int app_id, std::shared_ptr<rtsp_stream::launch_session_t> launch_session);

    /**
     * @brief A client is resuming the running app with no other client streaming it.
     *
     * Points the client environment variables at the new client and runs the Do command of each
     * connect prep command. A failing Do command stops the rest but does not stop the resume.
     * Does nothing while the connect commands are already in effect.
     *
     * @param launch_session The resuming client's launch session.
     */
    void connect(const rtsp_stream::launch_session_t &launch_session);

    /**
     * @brief The last client left and the app keeps running.
     *
     * Runs the Undo command of each connect prep command in effect, in reverse order.
     * The commands are in effect from the app's launch, or from the Do commands that succeeded
     * on the last connect().
     */
    void disconnect();

    /**
     * @brief The app is about to be quit: let its clients leave without running the connect Undo commands.
     */
    void drop_connection();

    /**
     * @brief Get the running app, and clean up after one that ended by itself.
     *
     * The cleanup runs the app's Undo commands, which can take seconds.
     *
     * @return `_app_id` if a process is running, otherwise returns `0`
     */
    int running();

    /**
     * @brief Check whether no app is running, without cleaning up after one that ended.
     *
     * Lets the clients of an app that ended leave before running() does the cleanup.
     *
     * @return `true` when no app is running.
     */
    bool ended();

    /**
     * @brief Wait until the cleanup after an app, if another thread is doing it, has finished.
     */
    void wait_for_cleanup() const;

    ~proc_t();

    /**
     * @brief Return the configured applications.
     *
     * @return Immutable application list owned by the process manager.
     */
    const std::vector<ctx_t> &get_apps() const;
    /**
     * @brief Return the configured applications.
     *
     * @return Mutable application list owned by the process manager.
     */
    std::vector<ctx_t> &get_apps();
    /**
     * @brief Find an application.
     *
     * @param app_id Application ID.
     * @return The application, or `std::nullopt` when there's none with that ID.
     */
    std::optional<ctx_t> find_app(const std::string &app_id) const;

    /**
     * @brief Get app image.
     *
     * @param app_id App ID.
     * @return Validated image path for the requested application.
     */
    std::string get_app_image(int app_id);

    /**
     * @brief Find the plugin that sets up the display for an application.
     *
     * @param app_id Application ID.
     * @param client_uuid UUID of the client streaming, whose turned-off plugins don't count, or empty for none.
     * @return Name of the plugin, or an empty string when Sunshine's display device configuration applies
     *         (also for unknown application IDs).
     */
    std::string get_display_plugin(int app_id, const std::string &client_uuid = {}) const;
    /**
     * @brief Get the launch arguments the running app was started with.
     *
     * @return Arguments keyed by plugin ID, or an empty object when there are none or no app is running.
     */
    const nlohmann::json &launch_args() const;

    /**
     * @brief List the plugins that got launch arguments for the running app.
     *
     * @return Plugin IDs, in plugin order.
     */
    const std::vector<std::string> &launch_args_plugins() const;

    /**
     * @brief Get last run app name.
     *
     * @return Name of the most recently launched application.
     */
    std::string get_last_run_app_name();
    /**
     * @brief Terminate the launched application process.
     */
    void terminate();

  private:
    int _app_id;

    boost::process::v1::environment _env;
    std::vector<ctx_t> _apps;
    ctx_t _app;
    std::chrono::steady_clock::time_point _app_launch_time;

    // If no command associated with _app_id, yet it's still running
    bool placebo {};

    boost::process::v1::child _process;
    boost::process::v1::group _process_group;

    file_t _pipe;
    // Which of _app.prep_cmds have their Do in effect; terminate() runs their Undo
    std::vector<bool> _app_prep_ran;

    // How many of _app.connect_cmds, from the front, have their Do in effect; their Undo runs on disconnect()
    std::size_t _connect_cmds_in_effect {};

    // The running app's connect commands before plugin options were resolved for a client; connect() resolves them again
    std::vector<cmd_t> _connect_cmds_base;

    // What the client that started the running app sent for plugins, and which plugins got it
    nlohmann::json _launch_args = nlohmann::json::object();
    std::vector<std::string> _launch_args_plugins;

    // The first plugin command that failed while starting or ending the app; terminate() reports it
    std::optional<cmd_t> _failed_plugin_cmd;

    /**
     * @brief Get the running app, without cleaning up after one that ended.
     *
     * @return `_app_id` if a process is running, otherwise returns `0`
     */
    int running_app();

    /**
     * @brief Point the client environment variables at a launch session's client.
     *
     * @param launch_session The client's launch session.
     */
    void set_client_env(const rtsp_stream::launch_session_t &launch_session);

    /**
     * @brief Wait until a plugin's launch script says the stream can start.
     *
     * @param launch What the plugin runs, which has just been started as the app's process.
     * @return `false` when the script failed before that. Running out of time isn't a failure: the stream then starts anyway.
     */
    bool wait_until_ready(const plugins::launch_t &launch);

    /**
     * @brief Give the plugin commands of the running app the launch arguments of their plugin.
     *
     * @param cmds Commands from resolve_plugin_cmds().
     */
    void add_launch_args(std::vector<cmd_t> &cmds) const;

    /**
     * @brief Run one side of a prep command and wait for it to exit.
     *
     * @param prep_cmd The prep command, whose elevation and extra variables apply.
     * @param cmd The command line to run: the Do or Undo command of `prep_cmd`.
     * @param label What kind of command it is, for the log.
     * @return `true` when it ran and exited with code 0.
     */
    bool run_prep(const cmd_t &prep_cmd, const std::string &cmd, std::string_view label);

    /**
     * @brief Record how the Do command of one of the app's prep commands ended.
     *
     * @param index Position of the command in the app's prep commands.
     * @param result How the Do command ended.
     * @return `true` when the launch can go on; the command's Undo then runs when the app ends.
     */
    bool finish_do_cmd(std::size_t index, const prep_result_t &result);

    /**
     * @brief Record how the Undo command of one of the app's prep commands ended.
     *
     * @param index Position of the command in the app's prep commands.
     * @param result How the Undo command ended.
     */
    void finish_undo_cmd(std::size_t index, const prep_result_t &result);
  };

  /**
   * @brief Build the environment for a preparation command.
   *
   * @param base Environment shared by every command of the application.
   * @param cmd Preparation command that may add its own variables.
   * @return `base` with the command's variables added.
   */
  boost::process::v1::environment prep_cmd_env(const boost::process::v1::environment &base, const cmd_t &cmd);

  /**
   * @brief Run a preparation command and wait for it to exit.
   *
   * On Windows, a process started while the display configuration changes can fail to load its DLLs and exit with
   * STATUS_DLL_INIT_FAILED before any of its code runs, or be stopped with STATUS_CONTROL_C_EXIT while it's still
   * starting. The command is started again when that happens, up to three times in all. STATUS_CONTROL_C_EXIT counts
   * only within 2 seconds of the start, so a command that had time to do its work isn't run twice.
   *
   * A process can also hang there instead, never running any of its code, so a command can be given a time limit.
   * One still running when the limit passes is ended, and `ec` is set to `std::errc::timed_out`.
   *
   * @param elevated Whether to run it elevated.
   * @param cmd The command line.
   * @param working_dir Directory it runs in.
   * @param env Its environment.
   * @param out Where its output goes, or `nullptr`.
   * @param ec Set when it couldn't be started or waited for, or didn't finish in time.
   * @param timeout How long it may run, or zero for no limit.
   * @return Its exit code, or -1 when `ec` is set.
   */
  int run_cmd_and_wait(bool elevated, const std::string &cmd, boost::filesystem::path &working_dir, const boost::process::v1::environment &env, FILE *out, std::error_code &ec, std::chrono::milliseconds timeout = std::chrono::milliseconds::zero());

  /**
   * @brief Determine the working directory to use for a command.
   *
   * @param cmd Command line to inspect.
   * @param env Environment variables used to search PATH.
   * @return Directory used to launch the command, falling back to PATH lookup when needed.
   */
  boost::filesystem::path find_working_directory(const std::string &cmd, boost::process::v1::environment &env);

  /**
   * @brief Calculate a stable id based on name and image data
   * @return Tuple of id calculated without index (for use if no collision) and one with.
   *
   * @param app_name App name.
   * @param app_image_path App image path.
   * @param index Zero-based index of the item being addressed.
   */
  std::tuple<std::string, std::string> calculate_app_id(const std::string &app_name, std::string app_image_path, int index);

  bool check_valid_png(const std::filesystem::path &path);
  /**
   * @brief Validate app image path.
   *
   * @param app_image_path Candidate image path from the application configuration.
   * @return Existing PNG path, or the default application image when validation fails.
   */
  std::string validate_app_image_path(std::string app_image_path);
  /**
   * @brief Refresh cached platform state from the operating system.
   *
   * @param file_name File name.
   */
  void refresh(const std::string &file_name);

  /**
   * @brief Turn a just-activated plugin that sets up the display off for applications another such plugin serves.
   *
   * Rewrites the applications file and reloads it when anything changed. See `plugins::exclude_display_conflicts()`.
   *
   * @param plugin_id ID of the plugin that was just activated.
   * @param file_name Applications file.
   * @return Names of the applications changed.
   */
  std::vector<std::string> exclude_display_conflicts(const std::string &plugin_id, const std::string &file_name);

  /**
   * @brief Report that a plugin's command failed with a notification naming the error from its log.
   *
   * @param cmd The plugin's command, whose log was closed after it ran.
   * @return true when the command belongs to a plugin and was reported.
   */
  bool notify_plugin_failure(const cmd_t &cmd);
  /**
   * @brief Parse serialized text into the corresponding runtime representation.
   *
   * @param file_name File name.
   * @return Parsed value or parse status.
   */
  std::optional<proc::proc_t> parse(const std::string &file_name);

  /**
   * @brief Initialize proc functions
   * @return Unique pointer to `deinit_t` to manage cleanup
   */
  std::unique_ptr<platf::deinit_t> init();

  /**
   * @brief Terminates all child processes in a process group.
   * @param proc The child process itself.
   * @param group The group of all children in the process tree.
   * @param exit_timeout The timeout to wait for the process group to gracefully exit.
   */
  void terminate_process_group(boost::process::v1::child &proc, boost::process::v1::group &group, std::chrono::seconds exit_timeout);

  extern proc_t proc;
}  // namespace proc
