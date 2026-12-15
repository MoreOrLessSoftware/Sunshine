/**
 * @file src/session_trace.h
 * @brief Declarations for per-session traces that keep the host's and the client's records of a stream together.
 */
#pragma once

// standard includes
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

// lib includes
#include <nlohmann/json.hpp>

// local includes
#include "frame_trace.h"

namespace logging {
  class file_copy_t;
}

/**
 * @brief Traces of streaming sessions, each in a folder of its own.
 *
 * @details A session is traced when the client asks for it at launch or resume, or for every session when the
 *          `latency_log` setting is on. The host writes where each video frame spent its time, a summary of it now
 *          and then, and a copy of the main log while the session lasts. A client that asked for the trace is given
 *          its ID and sends its own pacing trace and log once the stream ends, which are stored in the same folder.
 *          Frames in the host's and the client's traces are matched by their RTP timestamps.
 */
namespace session_trace {
  /**
   * @brief How many session folders are kept. The oldest are removed when a new session starts.
   */
  inline constexpr std::size_t keep_sessions {30};

  /**
   * @brief How large the session folders may grow altogether before the oldest are removed.
   */
  inline constexpr std::uintmax_t keep_bytes {2ull * 1024 * 1024 * 1024};

  /**
   * @brief How long after a session ends the client may still send its part of the trace.
   */
  inline constexpr std::chrono::minutes upload_window {15};

  /**
   * @brief Most segments a client's pacing trace may have, one for each time its renderer started in the session.
   */
  inline constexpr unsigned max_segments {100};

  /**
   * @brief Largest part a client may send, once decompressed.
   */
  inline constexpr std::size_t max_part_bytes {512ull * 1024 * 1024};

  /**
   * @brief Most files a plugin may attach to a session.
   */
  inline constexpr std::size_t max_attachment_files {100};

  /**
   * @brief Largest a plugin's attachments to a session may be altogether.
   */
  inline constexpr std::uintmax_t max_attachment_bytes {256ull * 1024 * 1024};

  /**
   * @brief Folder in a session's folder that plugins' attachments are kept in, one folder for each plugin.
   */
  inline constexpr std::string_view attachments_folder {"attachments"};

  /**
   * @brief Name of the file holding a session's description.
   */
  inline constexpr std::string_view manifest_file {"session.json"};

  /**
   * @brief Parts of a trace a client sends after the stream.
   */
  enum class part_e {
    client_pacing,  ///< The client's per-frame timing, a CSV in the frame timing format (see moonlight-common-c's docs/frame-timing.md).
    client_events,  ///< The client's own record of what its frame pacer saw and did, kept for the client's tools.
    client_log,  ///< The client's log.
  };

  /**
   * @brief Find a part from the name the client gives it.
   *
   * @param name Name such as `client-pacing`, `client-events` or `client-log`.
   * @return The part, or nothing for a name that isn't one.
   */
  std::optional<part_e> parse_part(std::string_view name);

  /**
   * @brief Get the name a part is known by, as clients send it.
   *
   * @param part The part.
   * @return Name such as `client-pacing`.
   */
  std::string_view part_name(part_e part);

  /**
   * @brief Get the file a part is stored in, inside the session's folder.
   *
   * @param part The part.
   * @param segment Which segment of the part, for a trace the client recorded in several. 0 is the first.
   * @return File name such as `client-pacing.csv`, or `client-pacing-2.csv` for segment 2 (`client-events.csv` and so on
   *         for the client's events).
   */
  std::string part_file_name(part_e part, unsigned segment = 0);

  /**
   * @brief Check whether a part may have a segment.
   *
   * @param part The part.
   * @param segment The segment.
   * @return `true` for the first segment of any part, and up to max_segments of a pacing or events trace.
   */
  bool is_valid_segment(part_e part, unsigned segment);

  /**
   * @brief What is known about a session when it is launched or resumed.
   */
  struct start_info_t {
    std::string client_name;  ///< Name the client was paired with.
    std::string client_uuid;  ///< UUID of the paired client, or empty.
    std::string client_cert;  ///< PEM certificate of the client, which alone may send the client's parts.
    int appid = 0;  ///< ID of the app launched or resumed.
    std::string app_name;  ///< Name of that app, or empty.
    int width = 0;  ///< Requested width in pixels.
    int height = 0;  ///< Requested height in pixels.
    int fps = 0;  ///< Requested frame rate.
    bool resume = false;  ///< Whether the client resumed an app left running.
    bool client_requested = false;  ///< Whether the client asked for the trace, and so will send its parts.
    std::string host_version;  ///< Version of Sunshine.
  };

  /**
   * @brief Make a folder name safe to use from any text, such as a client's name.
   *
   * @param text Text to use.
   * @param max_length Longest result.
   * @return Letters, digits, `-` and `_` only, with anything else as `_`. Never empty.
   */
  std::string safe_name(std::string_view text, std::size_t max_length = 32);

  /**
   * @brief Name the folder of a session.
   *
   * @param when When the session started, in local time.
   * @param client_name Name of the client.
   * @param id ID of the trace.
   * @return Name such as `20261129-153012-nr200-1a2b3c4d`.
   */
  std::string folder_name(std::chrono::system_clock::time_point when, std::string_view client_name, std::string_view id);

  /**
   * @brief Get the folder session traces are kept in.
   *
   * @return The `traces` folder next to the main log file.
   */
  std::filesystem::path default_root();

  /**
   * @brief The trace of one session, written while it lasts.
   *
   * @details Shared by the launch request and the stream it starts. The trace is finished when the stream ends,
   *          or when the last reference goes for a launch that never became a stream.
   */
  class recording_t {
  public:
    /**
     * @brief Start writing a session's trace.
     *
     * @param id ID of the trace.
     * @param folder Folder the trace is written to, which exists.
     * @param min_log_level Lowest level of the main log lines copied into the trace.
     */
    recording_t(std::string id, std::filesystem::path folder, int min_log_level);

    /**
     * @brief Finish the trace if it hasn't been.
     */
    ~recording_t();

    recording_t(const recording_t &) = delete;
    recording_t &operator=(const recording_t &) = delete;

    /**
     * @brief Get the ID of the trace.
     *
     * @return The ID, as given to the client.
     */
    const std::string &id() const;

    /**
     * @brief Get the folder the trace is written to.
     *
     * @return The session's folder.
     */
    const std::filesystem::path &folder() const;

    /**
     * @brief Record how the stream was set up, once the client has said.
     *
     * @param stream Stream settings, such as the codec, bitrate and packet size.
     */
    void stream_started(const nlohmann::json &stream);

    /**
     * @brief Write a frame that was sent.
     *
     * @param trace The frame's trace.
     */
    void add_frame(const frame_trace::trace_t &trace);

    /**
     * @brief Stop writing the trace and note when the session ended. Later calls do nothing.
     */
    void finish();

  private:
    std::string _id;  ///< ID of the trace.
    std::filesystem::path _folder;  ///< Folder the trace is written to.
    std::mutex _mutex;  ///< Guards the files below, written from the network thread and closed from others.
    bool _finished = false;  ///< Whether the trace is finished.
    std::ofstream _frames;  ///< Each sent frame, a CSV.
    std::ofstream _latency;  ///< Summaries and slow frames.
    frame_trace::reporter _reporter;  ///< Summarizes the frames.
    frame_trace::trace_clock::time_point _previous_present {};  ///< When the previous frame was presented.
    std::size_t _rows = 0;  ///< Frames written.
    std::unique_ptr<logging::file_copy_t> _log;  ///< Copy of the main log while the session lasts.
  };

  /**
   * @brief Start tracing a session.
   *
   * @details Creates the session's folder and its description, and removes the oldest folders beyond what is kept.
   *
   * @param root Folder the sessions are kept in.
   * @param start What is known about the session.
   * @param min_log_level Lowest level of the main log lines copied into the trace.
   * @param now When the session started.
   * @return The trace, or nullptr if its folder couldn't be created.
   */
  std::shared_ptr<recording_t> begin(const std::filesystem::path &root, const start_info_t &start, int min_log_level, std::chrono::system_clock::time_point now = std::chrono::system_clock::now());

  /**
   * @brief What became of a part a client sent.
   */
  enum class upload_result_e {
    stored,  ///< The part was stored with the session's trace.
    unknown_trace,  ///< No trace has that ID.
    wrong_client,  ///< The trace belongs to another client.
    closed,  ///< The session ended too long ago.
    too_large,  ///< The part is larger than allowed.
    bad_encoding,  ///< The part couldn't be decompressed.
    write_failed,  ///< The part couldn't be written.
  };

  /**
   * @brief Store a part of a trace that a client sent.
   *
   * @param id ID of the trace.
   * @param client_cert PEM certificate of the client that sent it.
   * @param part Which part it is.
   * @param segment Which segment of the part, which must be valid. See is_valid_segment().
   * @param body The part as sent.
   * @param content_encoding The request's `Content-Encoding`: empty or `identity` as is, `deflate` or `gzip` compressed.
   * @param now The current time, to check the upload window.
   * @return What became of it. A stored pacing trace also has the session summarized, once the session has ended:
   *         a part sent before the host saw the stream end waits for it, as frames are still being logged. See
   *         write_summary().
   */
  upload_result_e store_upload(std::string_view id, std::string_view client_cert, part_e part, unsigned segment, std::string_view body, std::string_view content_encoding, std::chrono::steady_clock::time_point now = std::chrono::steady_clock::now());

  /**
   * @brief Decompress a zlib or gzip stream.
   *
   * @param compressed The stream.
   * @param max_size Largest result allowed.
   * @param too_large Optional. Set to whether the stream was refused for being larger than allowed.
   * @return The data, or nothing if the stream is damaged or larger than allowed.
   */
  std::optional<std::string> inflate_stream(std::string_view compressed, std::size_t max_size, bool *too_large = nullptr);

  /**
   * @brief Forget every session that may still receive parts, and which sessions were complete. For tests.
   */
  void reset_store();

  /**
   * @brief Called once a session's trace is complete, on a thread of its own.
   *
   * @details A trace is complete once the client's log came, the last part it sends, and the session ended; when
   *          the session ends, if the client didn't ask for the trace and so sends nothing; or once the upload
   *          window has passed after the end. Each session's trace is complete once. The arguments are the
   *          session's folder and its ID.
   */
  using complete_callback_t = std::function<void(const std::filesystem::path &folder, const std::string &id)>;

  /**
   * @brief Set what is called once a session's trace is complete, such as to run plugins' session trace scripts.
   *
   * @param callback The callback, or empty for none.
   */
  void set_complete_callback(complete_callback_t callback);

  /**
   * @brief Call the complete callback again for a stored session, such as after a plugin that adds to it failed.
   *
   * @param root Folder the sessions are kept in.
   * @param name Folder name of the session.
   * @return `true` when the callback was started, on a thread of its own; `false` when there is no such session, it
   *         has no ID, or there is no callback.
   */
  bool complete_again(const std::filesystem::path &root, std::string_view name);

  /**
   * @brief Set how long after a session ends its trace is complete when the client never sent its log. For tests.
   *
   * @param delay The delay. upload_window by default.
   */
  void set_completion_delay_for_testing(std::chrono::milliseconds delay);

  /**
   * @brief Attach what a plugin made of a session's trace, such as the analysis of a latency test run during it.
   *
   * @details The files in `source`, its folders included, are copied to `attachments/<plugin>/` in the session's
   *          folder, replacing what the plugin attached before. Links are skipped, and copying stops at
   *          max_attachment_files files or max_attachment_bytes. The plugin's description of them is kept in
   *          `session.json` under `attachments`, with `files` listing what was copied.
   *
   * @param folder The session's folder.
   * @param plugin_id ID of the plugin.
   * @param source Folder the plugin wrote its files to. It may be missing when there are none.
   * @param description What the plugin said of them, an object.
   * @return The files copied, as paths relative to the plugin's attachments folder with `/` between folders.
   */
  std::vector<std::string> attach(const std::filesystem::path &folder, std::string_view plugin_id, const std::filesystem::path &source, const nlohmann::json &description);

  /**
   * @brief Find a file in a stored session's folder, without leaving it.
   *
   * @param root Folder the sessions are kept in.
   * @param name Folder name of the session.
   * @param relative Path inside the folder with `/` between folders, each part letters, digits, `.`, `-` or `_`,
   *                 not starting with `.`.
   * @return The file, or nothing if the path isn't allowed or isn't a regular file.
   */
  std::optional<std::filesystem::path> find_file(const std::filesystem::path &root, std::string_view name, std::string_view relative);

  /**
   * @brief A stored session, as listed in the web UI.
   */
  struct summary_t {
    std::string name;  ///< Folder name.
    nlohmann::json manifest;  ///< The session's description, or empty if it has none.
    nlohmann::json summary;  ///< Where frames spent their time, or empty until the client's pacing trace came. See session_summary.h.
    std::vector<std::string> files;  ///< Files directly in the folder.
    std::uintmax_t bytes = 0;  ///< Size of the folder, attachments included.
  };

  /**
   * @brief List the stored sessions, newest first.
   *
   * @details A session with the client's pacing trace but no summary is summarized first.
   *
   * @param root Folder the sessions are kept in.
   * @return The sessions.
   */
  std::vector<summary_t> list(const std::filesystem::path &root);

  /**
   * @brief Find a stored session's folder from its name, without leaving the root.
   *
   * @param root Folder the sessions are kept in.
   * @param name Folder name.
   * @return The folder, or nothing if the name isn't a session's folder.
   */
  std::optional<std::filesystem::path> find(const std::filesystem::path &root, std::string_view name);

  /**
   * @brief Remove a stored session.
   *
   * @param root Folder the sessions are kept in.
   * @param name Folder name.
   * @return `true` if it was removed.
   */
  bool remove(const std::filesystem::path &root, std::string_view name);

  /**
   * @brief Remove the oldest sessions beyond those kept.
   *
   * @param root Folder the sessions are kept in.
   * @param max_sessions How many sessions to keep.
   * @param max_bytes How large they may be altogether, attachments included. The newest session is always kept.
   */
  void prune(const std::filesystem::path &root, std::size_t max_sessions = keep_sessions, std::uintmax_t max_bytes = keep_bytes);

  /**
   * @brief Pack a session's files into a zip file.
   *
   * @param folder The session's folder.
   * @return The zip file, with each file deflated and attachments in their folders, or nothing if the folder
   *         couldn't be read.
   */
  std::optional<std::string> zip_folder(const std::filesystem::path &folder);
}  // namespace session_trace
