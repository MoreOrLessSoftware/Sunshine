/**
 * @file src/process.cpp
 * @brief Definitions for the startup and shutdown of the apps started by a streaming Session.
 */
#define BOOST_BIND_GLOBAL_PLACEHOLDERS

// standard includes
#include <cstdio>
#include <ctime>
#include <filesystem>
#include <format>
#include <fstream>
#include <future>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

// lib includes
#include <boost/algorithm/string.hpp>
#include <boost/crc.hpp>
#include <boost/filesystem.hpp>
#include <boost/program_options/parsers.hpp>
#include <boost/property_tree/json_parser.hpp>
#include <boost/property_tree/ptree.hpp>
#include <boost/token_functions.hpp>
#include <nlohmann/json.hpp>
#include <openssl/evp.h>
#include <openssl/sha.h>

// local includes
#include "config.h"
#include "crypto.h"
#include "display_device.h"
#include "file_handler.h"
#include "input.h"
#include "logging.h"
#include "platform/common.h"
#include "plugins.h"
#include "process.h"
#include "session_trace.h"
#include "system_tray.h"
#include "utility.h"

#ifdef _WIN32
  // from_utf8() string conversion function
  #include "platform/windows/utf_utils.h"

  // _SH constants for _wfsopen()
  #include <share.h>

  // WaitForSingleObject()
  #include <windows.h>
#endif

namespace proc {
  using namespace std::literals;
  namespace pt = boost::property_tree;

  proc_t proc;  ///< Global process registry used to track and terminate child processes.

  namespace {
    /**
     * @brief Get the lock held while an app is ended and its Undo commands run.
     *
     * Several threads may notice that the app ended. It isn't a member because proc_t is movable.
     *
     * @return The lock, which running() holds when it calls terminate().
     */
    std::recursive_mutex &cleanup_mutex() {
      static std::recursive_mutex mutex;
      return mutex;
    }
  }  // namespace

  /**
   * @brief RAII helper that runs shutdown cleanup when destroyed.
   */
  class deinit_t: public platf::deinit_t {
  public:
    /**
     * @brief Destroy the process subsystem deinitializer.
     */
    ~deinit_t() {
      proc.terminate();
    }
  };

  std::unique_ptr<platf::deinit_t> init() {
    return std::make_unique<deinit_t>();
  }

  void terminate_process_group(boost::process::v1::child &proc, boost::process::v1::group &group, std::chrono::seconds exit_timeout) {
    if (group.valid() && platf::process_group_running((std::uintptr_t) group.native_handle())) {
      if (exit_timeout.count() > 0) {
        // Request processes in the group to exit gracefully
        if (platf::request_process_group_exit((std::uintptr_t) group.native_handle())) {
          // If the request was successful, wait for a little while for them to exit.
          BOOST_LOG(info) << "Successfully requested the app to exit. Waiting up to "sv << exit_timeout.count() << " seconds for it to close."sv;

          // group::wait_for() and similar functions are broken and deprecated, so we use a simple polling loop
          while (platf::process_group_running((std::uintptr_t) group.native_handle()) && (--exit_timeout).count() >= 0) {
            std::this_thread::sleep_for(1s);
          }

          if (exit_timeout.count() < 0) {
            BOOST_LOG(warning) << "App did not fully exit within the timeout. Terminating the app's remaining processes."sv;
          } else {
            BOOST_LOG(info) << "All app processes have successfully exited."sv;
          }
        } else {
          BOOST_LOG(info) << "App did not respond to a graceful termination request. Forcefully terminating the app's processes."sv;
        }
      } else {
        BOOST_LOG(info) << "No graceful exit timeout was specified for this app. Forcefully terminating the app's processes."sv;
      }

      // We always call terminate() even if we waited successfully for all processes above.
      // This ensures the process group state is consistent with the OS in boost.
      std::error_code ec;
      group.terminate(ec);
      group.detach();
    }

    if (proc.valid()) {
      // avoid zombie process
      proc.detach();
    }
  }

  /**
   * @brief Resolve the working directory for a configured command.
   *
   * @param cmd Command line to execute or inspect.
   * @param env Environment variables for the child process.
   * @return Directory used to launch the command, falling back to PATH lookup when needed.
   */
  boost::filesystem::path find_working_directory(const std::string &cmd, boost::process::v1::environment &env) {
    // Parse the raw command string into parts to get the actual command portion
    std::vector<std::string> parts;
    try {
#ifdef _WIN32
      parts = boost::program_options::split_winmain(cmd);
#else
      parts = boost::program_options::split_unix(cmd);
#endif
    } catch (boost::escaped_list_error &err) {
      BOOST_LOG(error) << "Boost failed to parse command ["sv << cmd << "] because " << err.what();
      return boost::filesystem::path();
    }
    if (parts.empty()) {
      BOOST_LOG(error) << "Unable to parse command: "sv << cmd;
      return boost::filesystem::path();
    }

    BOOST_LOG(debug) << "Parsed target ["sv << parts.at(0) << "] from command ["sv << cmd << ']';

    // If the target is a URL, don't parse any further here
    if (parts.at(0).find("://") != std::string::npos) {
      return boost::filesystem::path();
    }

    // If the cmd path is not an absolute path, resolve it using our PATH variable
    boost::filesystem::path cmd_path(parts.at(0));
    if (!cmd_path.is_absolute()) {
      cmd_path = boost::process::v1::search_path(parts.at(0));
      if (cmd_path.empty()) {
        BOOST_LOG(error) << "Unable to find executable ["sv << parts.at(0) << "]. Is it in your PATH?"sv;
        return boost::filesystem::path();
      }
    }

    BOOST_LOG(debug) << "Resolved target ["sv << parts.at(0) << "] to path ["sv << cmd_path << ']';

    // Now that we have a complete path, we can just use parent_path()
    return cmd_path.parent_path();
  }

  boost::process::v1::environment prep_cmd_env(const boost::process::v1::environment &base, const cmd_t &cmd) {
    auto env = base;
    for (const auto &[name, value] : cmd.env) {
      env[name] = value;
    }
    return env;
  }

  namespace {
    /**
     * @brief Size above which a plugin's log starts over instead of growing.
     */
    constexpr std::uintmax_t max_plugin_log_size = 1024 * 1024;

    /**
     * @brief Open the log a command's output goes to, when it has its own, with a line naming the run.
     *
     * Plugin scripts write to their plugin's log, which the web UI shows, rather than to the application's output.
     *
     * @param cmd The command.
     * @param label What runs, such as "Do Cmd".
     * @param app_name Name of the application.
     * @return The open log, or an empty handle when the command has none or it can't be opened.
     */
    file_t open_cmd_log(const cmd_t &cmd, std::string_view label, std::string_view app_name) {
      file_t file;
      if (cmd.log_file.empty()) {
        return file;
      }
#ifdef _WIN32
      const std::filesystem::path path {utf_utils::from_utf8(cmd.log_file)};
#else
      const std::filesystem::path path {cmd.log_file};
#endif
      std::error_code ec;
      const bool start_over = std::filesystem::file_size(path, ec) > max_plugin_log_size && !ec;
#ifdef _WIN32
      file.reset(_wfsopen(path.c_str(), start_over ? L"w" : L"a", _SH_DENYNO));
#else
      file.reset(std::fopen(path.c_str(), start_over ? "w" : "a"));
#endif
      if (!file) {
        BOOST_LOG(warning) << "Couldn't open the log ["sv << cmd.log_file << "], writing to the application's output instead"sv;
        return file;
      }

      const auto now = std::time(nullptr);
      std::tm local {};
#ifdef _WIN32
      localtime_s(&local, &now);
#else
      localtime_r(&now, &local);
#endif
      char time[32];
      std::strftime(time, sizeof(time), "%Y-%m-%d %H:%M:%S", &local);
      std::fputs(std::format("\n[{}] {} for {}\n", time, label, app_name).c_str(), file.get());
      std::fflush(file.get());
      return file;
    }
  }  // namespace

  namespace {
    /**
     * @brief Wait for a process to exit, for up to a time limit.
     *
     * @param child The process.
     * @param timeout How long to wait.
     * @param ec Set when it couldn't be waited for.
     * @return `true` when it exited, `false` when it is still running or `ec` is set.
     */
    bool wait_for_exit(boost::process::v1::child &child, std::chrono::milliseconds timeout, std::error_code &ec) {
#ifdef _WIN32
      // boost's wait_for() is deprecated and unreliable, so wait on the process handle itself
      switch (WaitForSingleObject(child.native_handle(), static_cast<DWORD>(timeout.count()))) {
        case WAIT_OBJECT_0:
          child.wait(ec);  // Lets boost read the exit code
          return !ec;
        case WAIT_TIMEOUT:
          return false;
        default:
          ec = std::error_code(static_cast<int>(GetLastError()), std::system_category());
          return false;
      }
#else
      const auto deadline = std::chrono::steady_clock::now() + timeout;
      while (child.running(ec)) {
        if (std::chrono::steady_clock::now() >= deadline) {
          return false;
        }
        std::this_thread::sleep_for(20ms);
      }
      return !ec;
#endif
    }
  }  // namespace

  int run_cmd_and_wait(bool elevated, const std::string &cmd, boost::filesystem::path &working_dir, const boost::process::v1::environment &env, FILE *out, std::error_code &ec, std::chrono::milliseconds timeout) {
#ifdef _WIN32
    // STATUS_DLL_INIT_FAILED: the process ended before any of its code ran
    constexpr int dll_init_failed = static_cast<int>(0xC0000142);
    // STATUS_CONTROL_C_EXIT: the process was stopped as if by Ctrl+C, which Sunshine never sends
    constexpr int control_c_exit = static_cast<int>(0xC000013A);
    // A command stopped that way sooner than this is taken to have been stopped while it was still starting
    constexpr auto starting_time = 2s;
    constexpr int attempts = 3;
#else
    constexpr int attempts = 1;
#endif
    for (int attempt = 1;; ++attempt) {
      ec.clear();
      [[maybe_unused]] const auto started = std::chrono::steady_clock::now();
      auto child = platf::run_command(elevated, true, cmd, working_dir, env, out, ec, nullptr);
      if (ec) {
        BOOST_LOG(error) << "Couldn't run ["sv << cmd << "]: System: "sv << ec.message();
        return -1;
      }
      if (timeout > timeout.zero()) {
        if (!wait_for_exit(child, timeout, ec) && !ec) {
          BOOST_LOG(warning) << '[' << cmd << "] didn't finish within "sv << std::chrono::duration<double>(timeout).count() << " seconds, so it was ended"sv;
          std::error_code ignored;
          child.terminate(ignored);
          ec = std::make_error_code(std::errc::timed_out);
          return -1;
        }
      } else {
        child.wait(ec);
      }
      if (ec) {
        BOOST_LOG(error) << '[' << cmd << "] wait failed with error code ["sv << ec << ']';
        return -1;
      }
      const int ret = child.exit_code();
#ifdef _WIN32
      if (ret == dll_init_failed && attempt < attempts) {
        BOOST_LOG(warning) << '[' << cmd << "] couldn't start because Windows couldn't load its DLLs, as can happen while the display changes; trying again"sv;
        std::this_thread::sleep_for(500ms);
        continue;
      }
      if (ret == control_c_exit && attempt < attempts && std::chrono::steady_clock::now() - started < starting_time) {
        BOOST_LOG(warning) << '[' << cmd << "] was stopped while it was starting, as can happen while the display changes; trying again"sv;
        std::this_thread::sleep_for(500ms);
        continue;
      }
#endif
      return ret;
    }
  }

  namespace {
    /**
     * @brief Get one side of a prep command ready to run, on this thread or another.
     *
     * Everything that reads the application's state happens here, so the returned function only runs the command.
     *
     * @param prep_cmd The prep command, whose elevation, extra variables and log apply.
     * @param cmd The command line to run: the Do or Undo command of `prep_cmd`.
     * @param label What kind of command it is, for the logs.
     * @param app The application the command prepares for.
     * @param env Environment shared by every command of the application.
     * @param pipe The application's output, for a command without a log of its own.
     * @return A function that runs the command, waits for it for up to its time limit, and returns how it ended.
     */
    auto prepare_prep_cmd(const cmd_t &prep_cmd, const std::string &cmd, std::string_view label, const ctx_t &app, boost::process::v1::environment &env, FILE *pipe) {
      auto working_dir = app.working_dir.empty() ? find_working_directory(cmd, env) : boost::filesystem::path(app.working_dir);
      BOOST_LOG(info) << "Executing "sv << label << (prep_cmd.parallel ? " alongside the other commands"sv : ""sv) << ": ["sv << cmd << ']';
      return [elevated = prep_cmd.elevated, cmd, working_dir = std::move(working_dir), cmd_env = prep_cmd_env(env, prep_cmd), log = open_cmd_log(prep_cmd, label, app.name), pipe, timeout = prep_cmd.timeout]() mutable {
        prep_result_t result {};
        result.exit_code = run_cmd_and_wait(elevated, cmd, working_dir, cmd_env, log ? log.get() : pipe, result.ec, timeout);
        return result;
      };
    }
  }  // namespace

  std::vector<cmd_t> resolve_plugin_cmds(const std::vector<cmd_t> &cmds, const nlohmann::json &app_overrides, const std::string &client_uuid) {
    std::vector<cmd_t> resolved;
    resolved.reserve(cmds.size());
    // Plugins that set up the display would each rearrange the displays the one before set up, so only the
    // first that runs for this client does. The commands are in plugin order, like plugins::display_plugin().
    std::string display_plugin;
    for (const auto &cmd : cmds) {
      if (cmd.plugin.empty()) {
        resolved.push_back(cmd);
        continue;
      }
      const bool sets_up_display = plugins::manages_display(cmd.plugin);
      if (sets_up_display && !display_plugin.empty() && display_plugin != cmd.plugin) {
        BOOST_LOG(warning) << "Skipping the "sv << cmd.plugin << " plugin: the "sv << display_plugin << " plugin already sets up the display for this application"sv;
        continue;
      }
      auto env = plugins::stream_env(cmd.plugin, app_overrides, client_uuid);
      if (!env) {
        BOOST_LOG(info) << "Skipping the "sv << cmd.plugin << " plugin: it's turned off for this client or no longer exists"sv;
        continue;
      }
      if (sets_up_display) {
        display_plugin = cmd.plugin;
      }
      auto &added = resolved.emplace_back(cmd);
      added.env = std::move(*env);
    }
    return resolved;
  }

  int proc_t::execute(int app_id, std::shared_ptr<rtsp_stream::launch_session_t> launch_session) {
    // Ensure starting from a clean slate
    terminate();

    auto iter = std::find_if(_apps.begin(), _apps.end(), [&app_id](const auto app) {
      return app.id == std::to_string(app_id);
    });

    if (iter == _apps.end()) {
      BOOST_LOG(error) << "Couldn't find app with ID ["sv << app_id << ']';
      return 404;
    }

    _app_id = app_id;
    _app = *iter;
    // Plugin scripts run with the options the app and the launching client override. Undo keeps
    // the options Do ran with; connect() resolves the connect commands for each client resuming.
    _app.prep_cmds = resolve_plugin_cmds(iter->prep_cmds, iter->plugin_options, launch_session->client_uuid);
    _connect_cmds_base = iter->connect_cmds;
    _app.connect_cmds = resolve_plugin_cmds(_connect_cmds_base, iter->plugin_options, launch_session->client_uuid);
    _launch_args = launch_session->launch_args;
    _launch_args_plugins = plugins::launch_args_plugins(_launch_args, _app.exclude_plugins, launch_session->client_uuid);
    add_launch_args(_app.prep_cmds);
    add_launch_args(_app.connect_cmds);

    // A plugin the client sent launch arguments may run something else in place of the app
    const auto plugin_launch = plugins::launch_command(_launch_args, _app.exclude_plugins, _app.plugin_options, launch_session->client_uuid);
    if (plugin_launch) {
      BOOST_LOG(info) << "The "sv << plugin_launch->cmd.plugin << " plugin launches in place of ["sv << _app.name << ']';
      _app.cmd = plugin_launch->cmd.do_cmd;
      _app.elevated = plugin_launch->cmd.elevated;
      // The stream lasts exactly as long as the script does
      _app.auto_detach = false;
      _app.wait_all = false;
    }
    _app_prep_ran.assign(_app.prep_cmds.size(), false);

    // Add Stream-specific environment variables
    _env["SUNSHINE_APP_ID"] = std::to_string(_app_id);
    _env["SUNSHINE_APP_NAME"] = _app.name;
    set_client_env(*launch_session);

    if (!_app.output.empty() && _app.output != "null"sv) {
#ifdef _WIN32
      // fopen() interprets the filename as an ANSI string on Windows, so we must convert it
      // to UTF-16 and use the wchar_t variants for proper Unicode log file path support.
      auto woutput = utf_utils::from_utf8(_app.output);

      // Use _SH_DENYNO to allow us to open this log file again for writing even if it is
      // still open from a previous execution. This is required to handle the case of a
      // detached process executing again while the previous process is still running.
      _pipe.reset(_wfsopen(woutput.c_str(), L"a", _SH_DENYNO));
#else
      _pipe.reset(fopen(_app.output.c_str(), "a"));
#endif
    }

    std::error_code ec;
    // Executed when returning from function
    auto fg = util::fail_guard([&]() {
      terminate();
    });

    // Commands that may run in parallel start first and run alongside the others, which run in turn. The app starts
    // once all of them have finished. After a failure no more commands start, and terminate() undoes the ones that ran.
    std::vector<std::pair<std::size_t, std::future<prep_result_t>>> running;
    for (std::size_t i = 0; i < _app.prep_cmds.size(); ++i) {
      const auto &cmd = _app.prep_cmds[i];
      if (cmd.parallel && !cmd.do_cmd.empty()) {
        running.emplace_back(i, std::async(std::launch::async, prepare_prep_cmd(cmd, cmd.do_cmd, "Do Cmd"sv, _app, _env, _pipe.get())));
      }
    }

    bool failed = false;
    for (std::size_t i = 0; i < _app.prep_cmds.size() && !failed; ++i) {
      const auto &cmd = _app.prep_cmds[i];
      if (cmd.do_cmd.empty()) {
        // Nothing to run, but its Undo command still runs
        _app_prep_ran[i] = true;
        continue;
      }
      if (!cmd.parallel) {
        failed = !finish_do_cmd(i, prepare_prep_cmd(cmd, cmd.do_cmd, "Do Cmd"sv, _app, _env, _pipe.get())());
      }
    }
    for (auto &[i, result] : running) {
      failed = !finish_do_cmd(i, result.get()) || failed;
    }
    if (failed) {
      return -1;
    }
    // A plugin's Do script may have asked for the stream's audio to be muted
    plugins::refresh_stream_mute();

    for (auto &cmd : _app.detached) {
      boost::filesystem::path working_dir = _app.working_dir.empty() ?
                                              find_working_directory(cmd, _env) :
                                              boost::filesystem::path(_app.working_dir);
      BOOST_LOG(info) << "Spawning ["sv << cmd << "] in ["sv << working_dir << ']';
      auto child = platf::run_command(_app.elevated, true, cmd, working_dir, _env, _pipe.get(), ec, nullptr);
      if (ec) {
        BOOST_LOG(warning) << "Couldn't spawn ["sv << cmd << "]: System: "sv << ec.message();
      } else {
        child.detach();
      }
    }

    if (_app.cmd.empty()) {
      BOOST_LOG(info) << "Executing [Desktop]"sv;
      placebo = true;
    } else {
      boost::filesystem::path working_dir = _app.working_dir.empty() ?
                                              find_working_directory(_app.cmd, _env) :
                                              boost::filesystem::path(_app.working_dir);
      BOOST_LOG(info) << "Executing: ["sv << _app.cmd << "] in ["sv << working_dir << ']';
      auto log = plugin_launch ? open_cmd_log(plugin_launch->cmd, "Launch"sv, _app.name) : file_t {};
      if (plugin_launch && !plugin_launch->ready_file.empty()) {
        // One left from an earlier launch would start the stream too soon
        std::error_code ignored;
        std::filesystem::remove(plugin_launch->ready_file, ignored);
      }
      const auto env = plugin_launch ? prep_cmd_env(_env, plugin_launch->cmd) : _env;
      // A launch script runs for the whole stream, so it gets no console window
      _process = platf::run_command(_app.elevated, !plugin_launch, _app.cmd, working_dir, env, log ? log.get() : _pipe.get(), ec, &_process_group);
      if (ec) {
        BOOST_LOG(warning) << "Couldn't run ["sv << _app.cmd << "]: System: "sv << ec.message();
        return -1;
      }
    }

    if (plugin_launch && !wait_until_ready(*plugin_launch)) {
      return -1;
    }

    _app_launch_time = std::chrono::steady_clock::now();

    // The launching client is connected, so every connect command is in effect: when it leaves
    // with the app still running, all their Undo commands run.
    _connect_cmds_in_effect = _app.connect_cmds.size();

    fg.disable();

    return 0;
  }

  bool proc_t::finish_do_cmd(std::size_t index, const prep_result_t &result) {
    const auto &cmd = _app.prep_cmds[index];
    if (result.ec == std::errc::timed_out) {
      // A plugin that hangs shouldn't keep the client from streaming; its Undo command still runs afterwards
      _app_prep_ran[index] = true;
      return true;
    }
    if (result.ec) {
      // We don't want any prep commands failing launch of the desktop.
      // This is to prevent the issue where users reboot their PC and need to log in with Sunshine.
      // permission_denied is typically returned when the user impersonation fails, which can happen when user is not signed in yet.
      if (_app.cmd.empty() && result.ec == std::errc::permission_denied) {
        _app_prep_ran[index] = true;
        return true;
      }
      return false;
    }
    if (result.exit_code != 0) {
      BOOST_LOG(error) << '[' << cmd.do_cmd << "] exited with code ["sv << result.exit_code << ']';
      if (!cmd.plugin.empty() && !_failed_plugin_cmd) {
        _failed_plugin_cmd = cmd;
      }
      return false;
    }
    _app_prep_ran[index] = true;
    return true;
  }

  void proc_t::finish_undo_cmd(std::size_t index, const prep_result_t &result) {
    const auto &cmd = _app.prep_cmds[index];
    if (!result.ec && result.exit_code != 0) {
      BOOST_LOG(warning) << "Return code ["sv << result.exit_code << ']';
      if (!cmd.plugin.empty() && !_failed_plugin_cmd) {
        _failed_plugin_cmd = cmd;
      }
    }
  }

  void proc_t::set_client_env(const rtsp_stream::launch_session_t &launch_session) {
    _env["SUNSHINE_CLIENT_NAME"] = launch_session.client_name;
    _env["SUNSHINE_CLIENT_WIDTH"] = std::to_string(launch_session.width);
    _env["SUNSHINE_CLIENT_HEIGHT"] = std::to_string(launch_session.height);
    _env["SUNSHINE_CLIENT_FPS"] = std::to_string(launch_session.fps);
    _env["SUNSHINE_CLIENT_FPS_X100"] = std::to_string(launch_session.fps_x100 > 0 ? launch_session.fps_x100 : launch_session.fps * 100);
    // Thousandths, as finely as RTSS takes a frame rate limit: from the client's microhertz value
    // when it sent one
    _env["SUNSHINE_CLIENT_FPS_X1000"] = std::to_string(
      launch_session.fps_uhz > 0 ? (launch_session.fps_uhz + 500) / 1000 :
      launch_session.fps_x100 > 0 ? launch_session.fps_x100 * 10 :
                                    launch_session.fps * 1000
    );
    // Only there when the client asked for a limit, and not left over from a client before it
    if (launch_session.fps_limit_x1000 > 0) {
      _env["SUNSHINE_CLIENT_FPS_LIMIT_X1000"] = std::to_string(launch_session.fps_limit_x1000);
    } else {
      _env.erase("SUNSHINE_CLIENT_FPS_LIMIT_X1000");
    }
    _env["SUNSHINE_CLIENT_HDR"] = launch_session.enable_hdr ? "true" : "false";
    _env["SUNSHINE_CLIENT_GCMAP"] = std::to_string(launch_session.gcmap);
    _env["SUNSHINE_CLIENT_HOST_AUDIO"] = launch_session.host_audio ? "true" : "false";
    _env["SUNSHINE_CLIENT_ENABLE_SOPS"] = launch_session.enable_sops ? "true" : "false";
    int channelCount = launch_session.surround_info & 65535;
    switch (channelCount) {
      case 2:
        _env["SUNSHINE_CLIENT_AUDIO_CONFIGURATION"] = "2.0";
        break;
      case 6:
        _env["SUNSHINE_CLIENT_AUDIO_CONFIGURATION"] = "5.1";
        break;
      case 8:
        _env["SUNSHINE_CLIENT_AUDIO_CONFIGURATION"] = "7.1";
        break;
    }
    _env["SUNSHINE_CLIENT_AUDIO_SURROUND_PARAMS"] = launch_session.surround_params;

    // The session's trace, for scripts and programs that add to it, such as a latency test
    if (launch_session.trace) {
      _env["SUNSHINE_SESSION_TRACE_ID"] = launch_session.trace->id();
      _env["SUNSHINE_SESSION_TRACE_DIR"] = launch_session.trace->folder().string();
    } else {
      _env.erase("SUNSHINE_SESSION_TRACE_ID");
      _env.erase("SUNSHINE_SESSION_TRACE_DIR");
    }
  }

  bool proc_t::wait_until_ready(const plugins::launch_t &launch) {
    if (launch.ready_file.empty()) {
      return true;
    }

    const auto started = std::chrono::steady_clock::now();
    std::error_code ec;
    while (!std::filesystem::exists(launch.ready_file, ec)) {
      if (!_process.running()) {
        if (const auto code = _process.native_exit_code(); code != 0) {
          BOOST_LOG(error) << "The "sv << launch.cmd.plugin << " plugin couldn't launch: its script exited with code ["sv << code << ']';
          _failed_plugin_cmd = launch.cmd;
          return false;
        }
        return true;
      }
      if (std::chrono::steady_clock::now() - started >= launch.wait) {
        BOOST_LOG(warning) << "The "sv << launch.cmd.plugin << " plugin wasn't ready in time, so the stream starts anyway"sv;
        return true;
      }
      std::this_thread::sleep_for(50ms);
    }
    BOOST_LOG(info) << "The "sv << launch.cmd.plugin << " plugin was ready after "sv << std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - started).count() << " ms"sv;
    return true;
  }

  void proc_t::add_launch_args(std::vector<cmd_t> &cmds) const {
    for (auto &cmd : cmds) {
      if (!cmd.plugin.empty()) {
        cmd.env.merge(plugins::launch_args_env(_launch_args, cmd.plugin));
      }
    }
  }

  bool proc_t::run_prep(const cmd_t &prep_cmd, const std::string &cmd, std::string_view label) {
    std::error_code ec;
    boost::filesystem::path working_dir = _app.working_dir.empty() ?
                                            find_working_directory(cmd, _env) :
                                            boost::filesystem::path(_app.working_dir);
    BOOST_LOG(info) << "Executing "sv << label << ": ["sv << cmd << ']';
    auto log = open_cmd_log(prep_cmd, label, _app.name);
    const auto ret = run_cmd_and_wait(prep_cmd.elevated, cmd, working_dir, prep_cmd_env(_env, prep_cmd), log ? log.get() : _pipe.get(), ec, prep_cmd.timeout);
    if (ec == std::errc::timed_out) {
      // Carry on as if it had finished, like a Do command that doesn't finish in time
      return true;
    }
    if (ec) {
      return false;
    }

    if (ret != 0) {
      BOOST_LOG(error) << '[' << cmd << "] exited with code ["sv << ret << ']';
      // The stream goes on, so the failure is reported now, once the log has everything the command wrote
      log.reset();
      notify_plugin_failure(prep_cmd);
      return false;
    }

    return true;
  }

  void proc_t::connect(const rtsp_stream::launch_session_t &launch_session) {
    if (_connect_cmds_in_effect > 0) {
      // The Do commands are already in effect: no client has left since they ran
      return;
    }

    // The connect commands, and the Undo commands of the app later, act for the client now streaming
    set_client_env(launch_session);
    _app.connect_cmds = resolve_plugin_cmds(_connect_cmds_base, _app.plugin_options, launch_session.client_uuid);
    add_launch_args(_app.connect_cmds);

    for (; _connect_cmds_in_effect < _app.connect_cmds.size(); ++_connect_cmds_in_effect) {
      const auto &cmd = _app.connect_cmds[_connect_cmds_in_effect];
      if (!cmd.do_cmd.empty() && !run_prep(cmd, cmd.do_cmd, "Connect Do Cmd"sv)) {
        // Don't keep the client from its game; the commands that ran are undone when it leaves
        BOOST_LOG(warning) << "Skipping the remaining connect commands"sv;
        return;
      }
    }
  }

  void proc_t::disconnect() {
    for (; _connect_cmds_in_effect > 0; --_connect_cmds_in_effect) {
      const auto &cmd = _app.connect_cmds[_connect_cmds_in_effect - 1];
      if (!cmd.undo_cmd.empty()) {
        run_prep(cmd, cmd.undo_cmd, "Disconnect Undo Cmd"sv);
      }
    }
  }

  void proc_t::drop_connection() {
    _connect_cmds_in_effect = 0;
  }

  int proc_t::running_app() {
#ifndef _WIN32
    // On POSIX OSes, we must periodically wait for our children to avoid
    // them becoming zombies. This must be synchronized carefully with
    // calls to bp::wait() and platf::process_group_running() which both
    // invoke waitpid() under the hood.
    auto reaper = util::fail_guard([]() {
      while (waitpid(-1, nullptr, WNOHANG) > 0);
    });
#endif

    if (placebo) {
      return _app_id;
    } else if (_app.wait_all && _process_group && platf::process_group_running((std::uintptr_t) _process_group.native_handle())) {
      // The app is still running if any process in the group is still running
      return _app_id;
    } else if (_process.running()) {
      // The app is still running only if the initial process launched is still running
      return _app_id;
    } else if (_app.auto_detach && _process.native_exit_code() == 0 && std::chrono::steady_clock::now() - _app_launch_time < 5s) {
      BOOST_LOG(info) << "App exited gracefully within 5 seconds of launch. Treating the app as a detached command."sv;
      BOOST_LOG(info) << "Adjust this behavior in the Applications tab or apps.json if this is not what you want."sv;
      placebo = true;
      return _app_id;
    }

    return 0;
  }

  bool proc_t::ended() {
    return running_app() == 0;
  }

  void proc_t::wait_for_cleanup() const {
    std::scoped_lock lock {cleanup_mutex()};
  }

  int proc_t::running() {
    if (const int app_id = running_app(); app_id != 0) {
      return app_id;
    }

    // Perform cleanup actions now if needed
    if (_process) {
      std::scoped_lock lock {cleanup_mutex()};
      // Another thread may have cleaned up in the meantime, and another app may have started since
      if (const int app_id = running_app(); app_id != 0 || !_process) {
        return app_id;
      }
      BOOST_LOG(info) << "App exited with code ["sv << _process.native_exit_code() << ']';
      terminate();
    }

    return 0;
  }

  void proc_t::terminate() {
    std::scoped_lock lock {cleanup_mutex()};

    input::terminate_gamepads();
    placebo = false;
    terminate_process_group(_process, _process_group, _app.exit_timeout);
    _process = boost::process::v1::child();
    _process_group = boost::process::v1::group();

    // Undo commands that may run in parallel start first and run alongside the others, which run in reverse order
    std::vector<std::pair<std::size_t, std::future<prep_result_t>>> running;
    for (std::size_t i = _app_prep_ran.size(); i-- > 0;) {
      const auto &cmd = _app.prep_cmds[i];
      if (_app_prep_ran[i] && cmd.parallel && !cmd.undo_cmd.empty()) {
        running.emplace_back(i, std::async(std::launch::async, prepare_prep_cmd(cmd, cmd.undo_cmd, "Undo Cmd"sv, _app, _env, _pipe.get())));
      }
    }
    for (std::size_t i = _app_prep_ran.size(); i-- > 0;) {
      const auto &cmd = _app.prep_cmds[i];
      if (_app_prep_ran[i] && !cmd.parallel && !cmd.undo_cmd.empty()) {
        finish_undo_cmd(i, prepare_prep_cmd(cmd, cmd.undo_cmd, "Undo Cmd"sv, _app, _env, _pipe.get())());
      }
    }
    for (auto &[i, result] : running) {
      finish_undo_cmd(i, result.get());
    }
    _app_prep_ran.clear();
    // A plugin's Undo script may have taken back its mute of the stream's audio
    plugins::refresh_stream_mute();

    _pipe.reset();

    _launch_args = nlohmann::json::object();
    _launch_args_plugins.clear();

    // Quitting runs the app's Undo commands only; the connect commands end with the app
    _connect_cmds_in_effect = 0;

    bool has_run = _app_id > 0;

    // A failed plugin replaces the Stopped notification, which would hide it
    const bool reported_failure = _failed_plugin_cmd && notify_plugin_failure(*_failed_plugin_cmd);
    _failed_plugin_cmd.reset();

    // Only show the Stopped notification if we actually have an app to stop
    // Since terminate() is always run when a new app has started
    if (proc::proc.get_last_run_app_name().length() > 0 && has_run) {
#if defined SUNSHINE_TRAY && SUNSHINE_TRAY >= 1
      if (!reported_failure) {
        system_tray::update_tray_stopped(proc::proc.get_last_run_app_name());
      }
#endif

      display_device::revert_configuration();
    }

    _app_id = -1;
  }

  const std::vector<ctx_t> &proc_t::get_apps() const {
    return _apps;
  }

  std::vector<ctx_t> &proc_t::get_apps() {
    return _apps;
  }

  std::optional<ctx_t> proc_t::find_app(const std::string &app_id) const {
    const auto iter = std::ranges::find(_apps, app_id, &ctx_t::id);
    return iter == _apps.end() ? std::nullopt : std::optional {*iter};
  }

  // Gets application image from application list.
  // Returns image from assets directory if found there.
  // Returns default image if image configuration is not set.
  // Returns http content-type header compatible image type.
  std::string proc_t::get_app_image(int app_id) {
    auto iter = std::find_if(_apps.begin(), _apps.end(), [&app_id](const auto app) {
      return app.id == std::to_string(app_id);
    });
    auto app_image_path = iter == _apps.end() ? std::string() : iter->image_path;

    return validate_app_image_path(app_image_path);
  }

  std::string proc_t::get_display_plugin(int app_id, const std::string &client_uuid) const {
    const auto iter = std::ranges::find_if(_apps, [app_id](const auto &app) {
      return app.id == std::to_string(app_id);
    });
    if (iter == _apps.end()) {
      return {};
    }
    // A client that turned the plugin off may leave the display to another plugin, or to Sunshine
    if (!iter->display_plugin.empty() && !client_uuid.empty()) {
      return plugins::display_plugin(iter->exclude_plugins, client_uuid);
    }
    return iter->display_plugin;
  }

  const nlohmann::json &proc_t::launch_args() const {
    return _launch_args;
  }

  const std::vector<std::string> &proc_t::launch_args_plugins() const {
    return _launch_args_plugins;
  }

  std::string proc_t::get_last_run_app_name() {
    return _app.name;
  }

  proc_t::~proc_t() {
    // It's not safe to call terminate() here because our proc_t is a static variable
    // that may be destroyed after the Boost loggers have been destroyed. Instead,
    // we return a deinit_t to main() to handle termination when we're exiting.
    // Once we reach this point here, termination must have already happened.
    assert(!placebo);
    assert(!_process.running());
  }

  /**
   * @brief Find the closing parenthesis for an environment-variable expression.
   *
   * @param begin Iterator positioned at the opening parenthesis.
   * @param end End iterator for the expression being scanned.
   * @return Iterator for the matching closing parenthesis, or end when unmatched.
   */
  std::string_view::iterator find_match(std::string_view::iterator begin, std::string_view::iterator end) {
    int stack = 0;

    --begin;
    do {
      ++begin;
      switch (*begin) {
        case '(':
          ++stack;
          break;
        case ')':
          --stack;
      }
    } while (begin != end && stack != 0);

    if (begin == end) {
      throw std::out_of_range("Missing closing bracket \')\'");
    }
    return begin;
  }

  /**
   * @brief Parse env val.
   *
   * @param env Environment variables for the child process.
   * @param val_raw Raw value that may contain $(NAME) substitutions.
   * @return Value with recognized environment-variable substitutions expanded.
   */
  std::string parse_env_val(boost::process::v1::native_environment &env, const std::string_view &val_raw) {
    auto pos = std::begin(val_raw);
    auto dollar = std::find(pos, std::end(val_raw), '$');

    std::stringstream ss;

    while (dollar != std::end(val_raw)) {
      auto next = dollar + 1;
      if (next != std::end(val_raw)) {
        switch (*next) {
          case '(':
            {
              ss.write(pos, (dollar - pos));
              auto var_begin = next + 1;
              auto var_end = find_match(next, std::end(val_raw));
              auto var_name = std::string {var_begin, var_end};

#ifdef _WIN32
              // Windows treats environment variable names in a case-insensitive manner,
              // so we look for a case-insensitive match here. This is critical for
              // correctly appending to PATH on Windows.
              auto itr = std::find_if(env.cbegin(), env.cend(), [&](const auto &e) {
                return boost::iequals(e.get_name(), var_name);
              });
              if (itr != env.cend()) {
                // Use an existing case-insensitive match
                var_name = itr->get_name();
              }
#endif

              ss << env[var_name].to_string();

              pos = var_end + 1;
              next = var_end;

              break;
            }
          case '$':
            ss.write(pos, (next - pos));
            pos = next + 1;
            ++next;
            break;
        }

        dollar = std::find(next, std::end(val_raw), '$');
      } else {
        dollar = next;
      }
    }

    ss.write(pos, (dollar - pos));

    return ss.str();
  }

  /**
   * @brief Validates a path whether it is a valid PNG.
   * @param path The path to the PNG file.
   * @return true if the file has a valid PNG signature, false otherwise.
   */
  bool check_valid_png(const std::filesystem::path &path) {
    // PNG signature as defined in PNG specification
    // http://www.libpng.org/pub/png/spec/1.2/PNG-Structure.html
    static constexpr std::array<unsigned char, 8> PNG_SIGNATURE = {
      0x89,
      0x50,
      0x4E,
      0x47,
      0x0D,
      0x0A,
      0x1A,
      0x0A
    };

    std::ifstream file(path, std::ios::binary);
    if (!file) {
      return false;
    }

    std::array<unsigned char, 8> header;
    file.read(reinterpret_cast<char *>(header.data()), 8);

    if (file.gcount() != 8) {
      return false;
    }

    return header == PNG_SIGNATURE;
  }

  /**
   * @brief Validate app image path.
   */
  std::string validate_app_image_path(std::string app_image_path) {
    if (app_image_path.empty()) {
      return DEFAULT_APP_IMAGE_PATH;
    }

    // get the image extension and convert it to lowercase
    auto image_extension = std::filesystem::path(app_image_path).extension().string();
    boost::to_lower(image_extension);

    // return the default box image if the extension is not "png"
    if (image_extension != ".png") {
      return DEFAULT_APP_IMAGE_PATH;
    }

    // check if image is in assets directory
    if (auto full_image_path = std::filesystem::path(SUNSHINE_ASSETS_DIR) / app_image_path; std::filesystem::exists(full_image_path)) {
      // Validate PNG signature
      if (!check_valid_png(full_image_path)) {
        BOOST_LOG(warning) << "Invalid PNG file at path ["sv << full_image_path << ']';
        return DEFAULT_APP_IMAGE_PATH;
      }
      return full_image_path.string();
    }

    if (app_image_path == "./assets/steam.png") {
      // handle old default steam image definition
      return SUNSHINE_ASSETS_DIR "/steam.png";
    }

    // check if specified image exists
    if (std::error_code code; !std::filesystem::exists(app_image_path, code)) {
      // return default box image if image does not exist
      BOOST_LOG(warning) << "Couldn't find app image at path ["sv << app_image_path << ']';
      return DEFAULT_APP_IMAGE_PATH;
    }

    // Validate PNG signature
    if (!check_valid_png(app_image_path)) {
      BOOST_LOG(warning) << "Invalid PNG file at path ["sv << app_image_path << ']';
      return DEFAULT_APP_IMAGE_PATH;
    }

    // image is a png, and not in assets directory
    // return only "content-type" http header compatible image type
    return app_image_path;
  }

  /**
   * @brief Calculate the SHA-256 digest for a file.
   *
   * @param filename File path whose contents should be hashed.
   * @return Lowercase hexadecimal SHA-256 digest, or std::nullopt on read/hash failure.
   */
  std::optional<std::string> calculate_sha256(const std::string &filename) {
    crypto::md_ctx_t ctx {EVP_MD_CTX_create()};
    if (!ctx) {
      return std::nullopt;
    }

    if (!EVP_DigestInit_ex(ctx.get(), EVP_sha256(), nullptr)) {
      return std::nullopt;
    }

    // Read file and update calculated SHA
    char buf[1024 * 16];
    std::ifstream file(filename, std::ifstream::binary);
    while (file.good()) {
      file.read(buf, sizeof(buf));
      if (!EVP_DigestUpdate(ctx.get(), buf, file.gcount())) {
        return std::nullopt;
      }
    }
    file.close();

    unsigned char result[SHA256_DIGEST_LENGTH];
    if (!EVP_DigestFinal_ex(ctx.get(), result, nullptr)) {
      return std::nullopt;
    }

    // Transform byte-array to string
    std::stringstream ss;
    ss << std::hex << std::setfill('0');
    for (const auto &byte : result) {
      ss << std::setw(2) << (int) byte;
    }
    return ss.str();
  }

  /**
   * @brief Calculate the CRC-32 checksum for a string.
   *
   * @param input Bytes to include in the checksum.
   * @return CRC-32 value for the input bytes.
   */
  uint32_t calculate_crc32(const std::string &input) {
    boost::crc_32_type result;
    result.process_bytes(input.data(), input.length());
    return result.checksum();
  }

  std::tuple<std::string, std::string> calculate_app_id(const std::string &app_name, std::string app_image_path, int index) {
    // Generate id by hashing name with image data if present
    std::vector<std::string> to_hash;
    to_hash.push_back(app_name);
    auto file_path = validate_app_image_path(app_image_path);
    if (file_path != DEFAULT_APP_IMAGE_PATH) {
      auto file_hash = calculate_sha256(file_path);
      if (file_hash) {
        to_hash.push_back(file_hash.value());
      } else {
        // Fallback to just hashing image path
        to_hash.push_back(file_path);
      }
    }

    // Create combined strings for hash
    std::stringstream ss;
    for_each(to_hash.begin(), to_hash.end(), [&ss](const std::string &s) {
      ss << s;
    });
    auto input_no_index = ss.str();
    ss << index;
    auto input_with_index = ss.str();

    // CRC32 then truncate to signed 32-bit range due to client limitations
    auto id_no_index = std::to_string(abs((int32_t) calculate_crc32(input_no_index)));
    auto id_with_index = std::to_string(abs((int32_t) calculate_crc32(input_with_index)));

    return std::make_tuple(id_no_index, id_with_index);
  }

  /**
   * @brief Parse serialized text into the corresponding runtime representation.
   */
  std::optional<proc::proc_t> parse(const std::string &file_name) {
    pt::ptree tree;

    try {
      pt::read_json(file_name, tree);

      auto &apps_node = tree.get_child("apps"s);
      auto &env_vars = tree.get_child("env"s);

      auto this_env = boost::this_process::environment();

      for (auto &[name, val] : env_vars) {
        this_env[name] = parse_env_val(this_env, val.get_value<std::string>());
      }

      // The property tree turns numbers into strings, so the client commands are read from the same file as JSON
      nlohmann::json apps_json = nlohmann::json::array();
      try {
        std::ifstream in {file_name};
        auto file_json = nlohmann::json::parse(in);
        if (file_json.contains("apps") && file_json["apps"].is_array()) {
          apps_json = std::move(file_json["apps"]);
        }
      } catch (const std::exception &e) {
        BOOST_LOG(warning) << "Couldn't read the client commands of the applications: "sv << e.what();
      }

      std::set<std::string> ids;
      std::vector<proc::ctx_t> apps;
      int i = 0;
      std::size_t app_index = 0;
      for (auto &[_, app_node] : apps_node) {
        proc::ctx_t ctx;

        if (app_index < apps_json.size() && apps_json[app_index].is_object() && apps_json[app_index].contains("client-commands")) {
          ctx.client_commands = client_commands::parse_commands(apps_json[app_index]["client-commands"], std::format("app{}", app_index));
        }
        if (app_index < apps_json.size() && apps_json[app_index].is_object() && apps_json[app_index].contains("plugin-options") && apps_json[app_index]["plugin-options"].is_object()) {
          ctx.plugin_options = apps_json[app_index]["plugin-options"];
        }
        app_index++;

        auto prep_nodes_opt = app_node.get_child_optional("prep-cmd"s);
        auto detached_nodes_opt = app_node.get_child_optional("detached"s);
        auto exclude_global_prep = app_node.get_optional<bool>("exclude-global-prep-cmd"s);
        auto exclude_plugins_opt = app_node.get_child_optional("exclude-plugins"s);
        auto output = app_node.get_optional<std::string>("output"s);
        auto name = parse_env_val(this_env, app_node.get<std::string>("name"s));
        auto cmd = app_node.get_optional<std::string>("cmd"s);
        auto image_path = app_node.get_optional<std::string>("image-path"s);
        auto working_dir = app_node.get_optional<std::string>("working-dir"s);
        auto elevated = app_node.get_optional<bool>("elevated"s);
        auto auto_detach = app_node.get_optional<bool>("auto-detach"s);
        auto wait_all = app_node.get_optional<bool>("wait-all"s);
        auto exit_timeout = app_node.get_optional<int>("exit-timeout"s);

        std::vector<std::string> exclude_plugins;
        if (exclude_plugins_opt) {
          for (auto &[_, plugin_id] : *exclude_plugins_opt) {
            exclude_plugins.emplace_back(plugin_id.get_value<std::string>());
          }
        }

        // Plugins run first so global and app commands see their changes, and undo last.
        // Global commands run before the app's own, for both types.
        std::vector<proc::cmd_t> prep_cmds;
        std::vector<proc::cmd_t> connect_cmds;
        auto add_cmd = [&](proc::cmd_t &&cmd) {
          auto &cmds = cmd.type == proc::cmd_t::type_e::connect ? connect_cmds : prep_cmds;
          cmds.emplace_back(std::move(cmd));
        };
        auto add_prep_cmd = [&](std::string &&do_cmd, std::string &&undo_cmd, bool elevated, proc::cmd_t::type_e type) {
          add_cmd(proc::cmd_t {std::move(do_cmd), std::move(undo_cmd), std::move(elevated), type});
        };

        for (auto &plugin_cmd : plugins::prep_cmds(exclude_plugins, ctx.plugin_options)) {
          add_cmd(std::move(plugin_cmd));
        }
        ctx.display_plugin = plugins::display_plugin(exclude_plugins);
        ctx.exclude_plugins = exclude_plugins;

        if (!exclude_global_prep.value_or(false)) {
          for (auto &prep_cmd : config::sunshine.prep_cmds) {
            add_prep_cmd(
              parse_env_val(this_env, prep_cmd.do_cmd),
              parse_env_val(this_env, prep_cmd.undo_cmd),
              prep_cmd.elevated,
              prep_cmd.type
            );
          }
        }

        if (prep_nodes_opt) {
          for (auto &[_, prep_node] : *prep_nodes_opt) {
            auto do_cmd = prep_node.get_optional<std::string>("do"s);
            auto undo_cmd = prep_node.get_optional<std::string>("undo"s);
            auto elevated = prep_node.get_optional<bool>("elevated");
            auto type = prep_node.get_optional<std::string>("type"s);

            add_prep_cmd(
              parse_env_val(this_env, do_cmd.value_or("")),
              parse_env_val(this_env, undo_cmd.value_or("")),
              elevated.value_or(false),
              proc::cmd_t::parse_type(type.value_or(""))
            );
          }
        }

        std::vector<std::string> detached;
        if (detached_nodes_opt) {
          auto &detached_nodes = *detached_nodes_opt;

          detached.reserve(detached_nodes.size());
          for (auto &[_, detached_val] : detached_nodes) {
            detached.emplace_back(parse_env_val(this_env, detached_val.get_value<std::string>()));
          }
        }

        if (output) {
          ctx.output = parse_env_val(this_env, *output);
        }

        if (cmd) {
          ctx.cmd = parse_env_val(this_env, *cmd);
        }

        if (working_dir) {
          ctx.working_dir = parse_env_val(this_env, *working_dir);
#ifdef _WIN32
          // The working directory, unlike the command itself, should not be quoted
          // when it contains spaces. Unlike POSIX, Windows forbids quotes in paths,
          // so we can safely strip them all out here to avoid confusing the user.
          boost::erase_all(ctx.working_dir, "\"");
#endif
        }

        if (image_path) {
          ctx.image_path = parse_env_val(this_env, *image_path);
        }

        ctx.elevated = elevated.value_or(false);
        ctx.auto_detach = auto_detach.value_or(true);
        ctx.wait_all = wait_all.value_or(true);
        ctx.exit_timeout = std::chrono::seconds {exit_timeout.value_or(5)};

        auto possible_ids = calculate_app_id(name, ctx.image_path, i++);
        if (ids.count(std::get<0>(possible_ids)) == 0) {
          // Avoid using index to generate id if possible
          ctx.id = std::get<0>(possible_ids);
        } else {
          // Fallback to include index on collision
          ctx.id = std::get<1>(possible_ids);
        }
        ids.insert(ctx.id);

        ctx.name = std::move(name);
        ctx.prep_cmds = std::move(prep_cmds);
        ctx.connect_cmds = std::move(connect_cmds);
        ctx.detached = std::move(detached);

        apps.emplace_back(std::move(ctx));
      }

      return proc::proc_t {
        std::move(this_env),
        std::move(apps)
      };
    } catch (std::exception &e) {
      BOOST_LOG(error) << e.what();
    }

    return std::nullopt;
  }

  /**
   * @brief Refresh cached platform state from the operating system.
   */
  void refresh(const std::string &file_name) {
    auto proc_opt = proc::parse(file_name);

    if (proc_opt) {
      proc = std::move(*proc_opt);
    }
  }

  bool notify_plugin_failure(const cmd_t &cmd) {
    if (cmd.plugin.empty()) {
      return false;
    }
#ifdef _WIN32
    const std::filesystem::path log_file {utf_utils::from_utf8(cmd.log_file)};
#else
    const std::filesystem::path log_file {cmd.log_file};
#endif
    const auto detail = cmd.log_file.empty() ? std::string {} : plugins::log_error_summary(log_file);
#if defined SUNSHINE_TRAY && SUNSHINE_TRAY >= 1
    system_tray::update_tray_plugin_failed(cmd.plugin, plugins::plugin_name(cmd.plugin), detail);
#endif
    return true;
  }

  std::vector<std::string> exclude_display_conflicts(const std::string &plugin_id, const std::string &file_name) {
    if (!plugins::manages_display(plugin_id)) {
      return {};
    }
    try {
      auto tree = nlohmann::json::parse(file_handler::read_file(file_name.c_str()));
      auto changed = plugins::exclude_display_conflicts(plugin_id, tree);
      if (changed.empty()) {
        return {};
      }
      if (file_handler::write_file(file_name.c_str(), tree.dump(4)) != 0) {
        BOOST_LOG(error) << "Couldn't save "sv << file_name << " after activating the "sv << plugin_id << " plugin"sv;
        return {};
      }
      BOOST_LOG(info) << "Turned the "sv << plugin_id << " plugin off for "sv << changed.size() << " application(s) where another plugin sets up the display"sv;
      refresh(file_name);
      return changed;
    } catch (const std::exception &e) {
      BOOST_LOG(error) << "Couldn't update "sv << file_name << " after activating the "sv << plugin_id << " plugin: "sv << e.what();
      return {};
    }
  }
}  // namespace proc
