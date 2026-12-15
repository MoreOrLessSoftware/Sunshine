/**
 * @file src/session_trace.cpp
 * @brief Definitions for per-session traces that keep the host's and the client's records of a stream together.
 */
// standard includes
#include <algorithm>
#include <cctype>
#include <ctime>
#include <format>
#include <map>
#include <set>
#include <sstream>
#include <system_error>
#include <thread>

// lib includes
#include <zlib.h>

// local includes
#include "config.h"
#include "logging.h"
#include "session_summary.h"
#include "session_trace.h"
#include "utility.h"
#include "uuid.h"

namespace fs = std::filesystem;
using namespace std::literals;

namespace session_trace {
  namespace {
    /**
     * @brief A session whose trace may still receive the client's parts.
     */
    struct entry_t {
      fs::path folder;  ///< The session's folder.
      std::string client_cert;  ///< PEM certificate of the client that may send parts.
      nlohmann::json manifest;  ///< The session's description, as written to its folder.
      std::optional<std::chrono::steady_clock::time_point> ended;  ///< When the session ended, if it has.
      bool pacing_received = false;  ///< Whether the client's pacing trace has come, to summarize once the session ends.
      bool log_received = false;  ///< Whether the client's log has come, to complete the trace once the session ends.
    };

    std::mutex store_mutex;  ///< Guards the store, the completed sessions and the callback.
    std::map<std::string, entry_t, std::less<>> store;  ///< Sessions by trace ID.
    std::set<std::string, std::less<>> completed;  ///< Sessions whose traces are complete, by trace ID.
    complete_callback_t complete_callback;  ///< Called once a session's trace is complete.
    std::chrono::milliseconds completion_delay = upload_window;  ///< How long after the end a trace is complete without the client's log.

    /**
     * @brief Note that a session's trace is complete, and call the callback the first time, on a thread of its own.
     *
     * @param id The session's trace ID.
     * @param folder The session's folder.
     */
    void complete(const std::string &id, const fs::path &folder) {
      complete_callback_t callback;
      {
        std::lock_guard lock {store_mutex};
        if (!completed.insert(id).second) {
          return;
        }
        callback = complete_callback;
      }
      if (callback) {
        std::thread([callback = std::move(callback), folder, id]() {
          callback(folder, id);
        }).detach();
      }
    }

    /**
     * @brief Check a path inside a session's folder.
     *
     * @param relative The path, with `/` between folders.
     * @return `true` when every part is letters, digits, `.`, `-` or `_`, and none starts with `.`.
     */
    bool is_safe_relative(std::string_view relative) {
      if (relative.empty() || relative.size() > 512) {
        return false;
      }
      std::size_t start = 0;
      while (start <= relative.size()) {
        const auto slash = relative.find('/', start);
        const auto part = relative.substr(start, slash == std::string_view::npos ? std::string_view::npos : slash - start);
        if (part.empty() || part.front() == '.' || !std::ranges::all_of(part, [](char c) {
              return std::isalnum(static_cast<unsigned char>(c)) || c == '.' || c == '-' || c == '_';
            })) {
          return false;
        }
        if (slash == std::string_view::npos) {
          return true;
        }
        start = slash + 1;
      }
      return false;
    }

    /**
     * @brief Format a time as local time.
     *
     * @param when The time.
     * @param format `strftime` format.
     * @return The formatted time.
     */
    std::string local_time(std::chrono::system_clock::time_point when, const char *format) {
      const auto time = std::chrono::system_clock::to_time_t(when);
      std::tm local {};
#ifdef _WIN32
      localtime_s(&local, &time);
#else
      localtime_r(&time, &local);
#endif
      char buffer[64];
      const auto size = std::strftime(buffer, sizeof(buffer), format, &local);
      return {buffer, size};
    }

    /**
     * @brief Format a time for a person to read, in local time to the millisecond.
     *
     * @param when The time.
     * @return Time such as `2026-11-29 15:30:12.345`.
     */
    std::string readable_time(std::chrono::system_clock::time_point when) {
      const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(when.time_since_epoch()).count() % 1000;
      return std::format("{}.{:03}", local_time(when, "%Y-%m-%d %H:%M:%S"), ms);
    }

    /**
     * @brief Get the milliseconds since the Unix epoch.
     *
     * @param when The time.
     * @return Milliseconds.
     */
    std::int64_t unix_ms(std::chrono::system_clock::time_point when) {
      return std::chrono::duration_cast<std::chrono::milliseconds>(when.time_since_epoch()).count();
    }

    /**
     * @brief Write a session's description to its folder.
     *
     * @param entry The session.
     */
    void write_manifest(const entry_t &entry) {
      std::ofstream file {entry.folder / manifest_file, std::ios::binary | std::ios::trunc};
      file << entry.manifest.dump(2) << '\n';
    }

    /**
     * @brief Forget sessions that ended too long ago to receive parts. The store's mutex must be held.
     *
     * @param now The current time.
     */
    void expire_unlocked(std::chrono::steady_clock::time_point now) {
      std::erase_if(store, [now](const auto &item) {
        return item.second.ended && now - *item.second.ended > upload_window;
      });
    }

    /**
     * @brief Get the size of every file in a folder.
     *
     * @param folder The folder.
     * @return Bytes in all.
     */
    std::uintmax_t folder_bytes(const fs::path &folder) {
      std::uintmax_t bytes = 0;
      std::error_code ec;
      for (fs::recursive_directory_iterator it {folder, ec}, end; !ec && it != end; it.increment(ec)) {
        if (std::error_code size_ec; it->is_regular_file(size_ec)) {
          const auto size = it->file_size(size_ec);
          if (!size_ec) {
            bytes += size;
          }
        }
      }
      return bytes;
    }

    /**
     * @brief Check whether a name could be a session's folder.
     *
     * @param name The name.
     * @return `true` if it holds only letters, digits, `-` and `_`.
     */
    bool is_folder_name(std::string_view name) {
      return !name.empty() && name.size() <= 128 && std::ranges::all_of(name, [](char c) {
        return std::isalnum(static_cast<unsigned char>(c)) || c == '-' || c == '_';
      });
    }

    /**
     * @brief List the session folders, newest first.
     *
     * @param root Folder the sessions are kept in.
     * @return The folders.
     */
    std::vector<fs::path> session_folders(const fs::path &root) {
      std::vector<fs::path> folders;
      std::error_code ec;
      for (fs::directory_iterator it {root, ec}, end; !ec && it != end; it.increment(ec)) {
        if (std::error_code dir_ec; it->is_directory(dir_ec) && is_folder_name(it->path().filename().string())) {
          folders.push_back(it->path());
        }
      }
      // Names start with when the session started
      std::ranges::sort(folders, std::greater {}, [](const fs::path &path) {
        return path.filename().string();
      });
      return folders;
    }

    /**
     * @brief Append a little-endian number to a buffer.
     *
     * @param out The buffer.
     * @param value The number.
     * @param bytes How many bytes it takes.
     */
    void put_le(std::string &out, std::uint32_t value, int bytes) {
      for (int i = 0; i < bytes; ++i) {
        out.push_back(static_cast<char>((value >> (8 * i)) & 0xFF));
      }
    }

    /**
     * @brief Deflate data without a zlib header, as zip files hold it.
     *
     * @param data The data.
     * @return The deflated data, or nothing if it couldn't be.
     */
    std::optional<std::string> raw_deflate(std::string_view data) {
      z_stream stream {};
      if (deflateInit2(&stream, Z_DEFAULT_COMPRESSION, Z_DEFLATED, -MAX_WBITS, 8, Z_DEFAULT_STRATEGY) != Z_OK) {
        return std::nullopt;
      }
      std::string out(deflateBound(&stream, static_cast<uLong>(data.size())), '\0');
      stream.next_in = reinterpret_cast<Bytef *>(const_cast<char *>(data.data()));
      stream.avail_in = static_cast<uInt>(data.size());
      stream.next_out = reinterpret_cast<Bytef *>(out.data());
      stream.avail_out = static_cast<uInt>(out.size());
      const auto result = deflate(&stream, Z_FINISH);
      out.resize(stream.total_out);
      deflateEnd(&stream);
      if (result != Z_STREAM_END) {
        return std::nullopt;
      }
      return out;
    }
  }  // namespace

  std::optional<part_e> parse_part(std::string_view name) {
    if (name == "client-pacing") {
      return part_e::client_pacing;
    }
    if (name == "client-events") {
      return part_e::client_events;
    }
    if (name == "client-log") {
      return part_e::client_log;
    }
    return std::nullopt;
  }

  std::string_view part_name(part_e part) {
    switch (part) {
      case part_e::client_pacing:
        return "client-pacing";
      case part_e::client_events:
        return "client-events";
      case part_e::client_log:
        break;
    }
    return "client-log";
  }

  std::string part_file_name(part_e part, unsigned segment) {
    if (part == part_e::client_log) {
      return "client.log";
    }
    const auto name = part_name(part);
    return segment == 0 ? std::format("{}.csv", name) : std::format("{}-{}.csv", name, segment);
  }

  bool is_valid_segment(part_e part, unsigned segment) {
    return segment == 0 || (part != part_e::client_log && segment < max_segments);
  }

  std::string safe_name(std::string_view text, std::size_t max_length) {
    std::string name;
    for (const char c : text) {
      if (name.size() >= max_length) {
        break;
      }
      name.push_back(std::isalnum(static_cast<unsigned char>(c)) || c == '-' || c == '_' ? c : '_');
    }
    return name.empty() ? "client" : name;
  }

  std::string folder_name(std::chrono::system_clock::time_point when, std::string_view client_name, std::string_view id) {
    return std::format("{}-{}-{}", local_time(when, "%Y%m%d-%H%M%S"), safe_name(client_name), safe_name(id.substr(0, 8), 8));
  }

  fs::path default_root() {
    const auto log_file = fs::path {std::u8string {config::sunshine.log_file.begin(), config::sunshine.log_file.end()}};
    return log_file.parent_path() / "traces";
  }

  recording_t::recording_t(std::string id, fs::path folder, int min_log_level):
      _id {std::move(id)},
      _folder {std::move(folder)},
      _frames {_folder / "host-frames.csv", std::ios::binary},
      _latency {_folder / "host-latency.log", std::ios::binary},
      _log {std::make_unique<logging::file_copy_t>(_folder / "host.log", min_log_level)} {
    if (_frames) {
      _frames << frame_trace::csv_header();
    }
  }

  recording_t::~recording_t() {
    finish();
  }

  const std::string &recording_t::id() const {
    return _id;
  }

  const fs::path &recording_t::folder() const {
    return _folder;
  }

  void recording_t::stream_started(const nlohmann::json &stream) {
    std::lock_guard lock {store_mutex};
    if (auto it = store.find(_id); it != store.end()) {
      it->second.manifest["stream"] = stream;
      write_manifest(it->second);
    }
  }

  void recording_t::add_frame(const frame_trace::trace_t &trace) {
    std::lock_guard lock {_mutex};
    if (_finished) {
      return;
    }

    for (const auto &line : _reporter.add(trace)) {
      _latency << '[' << readable_time(std::chrono::system_clock::now()) << "]: " << line << '\n';
    }

    if (_frames) {
      _frames << frame_trace::csv_row(trace, _previous_present);
      _previous_present = trace.at[static_cast<std::size_t>(frame_trace::point_e::present)];

      // About once a second, so little is lost if Sunshine stops
      if (++_rows % 120 == 0) {
        _frames.flush();
        _latency.flush();
      }
    }
  }

  void recording_t::finish() {
    std::size_t rows;
    {
      std::lock_guard lock {_mutex};
      if (_finished) {
        return;
      }
      _finished = true;

      if (_rows > 0) {
        _latency << '[' << readable_time(std::chrono::system_clock::now()) << "]: " << _reporter.summarize() << '\n';
      }
      _frames.close();
      _latency.close();
      _log.reset();
      rows = _rows;
    }

    const auto now = std::chrono::system_clock::now();
    bool client_sends_parts = false;
    bool pacing_received = false;
    bool log_received = false;
    {
      std::lock_guard lock {store_mutex};
      if (auto it = store.find(_id); it != store.end()) {
        it->second.ended = std::chrono::steady_clock::now();
        it->second.manifest["ended"] = readable_time(now);
        it->second.manifest["ended_unix_ms"] = unix_ms(now);
        it->second.manifest["host_frames"] = rows;
        write_manifest(it->second);
        client_sends_parts = it->second.manifest.value("client_requested", false);
        pacing_received = it->second.pacing_received;
        log_received = it->second.log_received;
      }
    }

    // Parts the client sent before the stream ended here waited for the whole frame log
    if (pacing_received) {
      write_summary(_folder);
    }

    // A client that asked for the trace sends its parts once the stream ends, the log last. Otherwise nothing more
    // is coming, and a client that never sends its log has had its chance once the upload window has passed.
    if (!client_sends_parts || log_received) {
      complete(_id, _folder);
      return;
    }
    std::chrono::milliseconds delay;
    {
      std::lock_guard lock {store_mutex};
      delay = completion_delay;
    }
    std::thread([id = _id, folder = _folder, delay]() {
      std::this_thread::sleep_for(delay);
      complete(id, folder);
    }).detach();
  }

  std::shared_ptr<recording_t> begin(const fs::path &root, const start_info_t &start, int min_log_level, std::chrono::system_clock::time_point now) {
    const auto id = uuid_util::uuid_t::generate().string();
    const auto folder = root / folder_name(now, start.client_name, id);

    std::error_code ec;
    fs::create_directories(folder, ec);
    if (ec) {
      BOOST_LOG(warning) << "Couldn't create the session trace folder "sv << folder.string() << ": "sv << ec.message();
      return nullptr;
    }

    entry_t entry;
    entry.folder = folder;
    entry.client_cert = start.client_cert;
    entry.manifest = {
      {"version", 1},
      {"id", id},
      {"host_version", start.host_version},
      {"client", {{"name", start.client_name}, {"uuid", start.client_uuid}}},
      {"app", {{"id", start.appid}, {"name", start.app_name}}},
      {"requested", {{"width", start.width}, {"height", start.height}, {"fps", start.fps}}},
      {"resume", start.resume},
      {"client_requested", start.client_requested},
      {"started", readable_time(now)},
      {"started_unix_ms", unix_ms(now)},
      {"parts", nlohmann::json::object()},
    };

    {
      std::lock_guard lock {store_mutex};
      expire_unlocked(std::chrono::steady_clock::now());
      write_manifest(entry);
      store.emplace(id, std::move(entry));
    }

    auto recording = std::make_shared<recording_t>(id, folder, min_log_level);
    prune(root);

    BOOST_LOG(info) << "Tracing this session to "sv << folder.string();
    return recording;
  }

  std::optional<std::string> inflate_stream(std::string_view compressed, std::size_t max_size, bool *too_large) {
    if (too_large) {
      *too_large = false;
    }

    z_stream stream {};
    // Detects a zlib or a gzip header
    if (inflateInit2(&stream, MAX_WBITS + 32) != Z_OK) {
      return std::nullopt;
    }
    stream.next_in = reinterpret_cast<Bytef *>(const_cast<char *>(compressed.data()));
    stream.avail_in = static_cast<uInt>(compressed.size());

    std::string out;
    char buffer[64 * 1024];
    int result;
    do {
      stream.next_out = reinterpret_cast<Bytef *>(buffer);
      stream.avail_out = sizeof(buffer);
      result = inflate(&stream, Z_NO_FLUSH);
      if (result != Z_OK && result != Z_STREAM_END) {
        break;
      }
      out.append(buffer, sizeof(buffer) - stream.avail_out);
      if (out.size() > max_size) {
        if (too_large) {
          *too_large = true;
        }
        result = Z_BUF_ERROR;
        break;
      }
    } while (result != Z_STREAM_END && (stream.avail_in > 0 || stream.avail_out == 0));
    inflateEnd(&stream);

    if (result != Z_STREAM_END) {
      return std::nullopt;
    }
    return out;
  }

  upload_result_e store_upload(std::string_view id, std::string_view client_cert, part_e part, unsigned segment, std::string_view body, std::string_view content_encoding, std::chrono::steady_clock::time_point now) {
    std::unique_lock lock {store_mutex};
    expire_unlocked(now);

    const auto it = store.find(id);
    if (it == store.end()) {
      return upload_result_e::unknown_trace;
    }
    auto &entry = it->second;
    if (entry.client_cert.empty() || entry.client_cert != client_cert) {
      return upload_result_e::wrong_client;
    }

    std::string encoding {content_encoding};
    std::ranges::transform(encoding, encoding.begin(), [](unsigned char c) {
      return static_cast<char>(std::tolower(c));
    });

    std::string inflated;
    std::string_view data;
    if (encoding.empty() || encoding == "identity") {
      if (body.size() > max_part_bytes) {
        return upload_result_e::too_large;
      }
      data = body;
    } else if (encoding == "deflate" || encoding == "gzip") {
      bool too_large = false;
      auto result = inflate_stream(body, max_part_bytes, &too_large);
      if (!result) {
        return too_large ? upload_result_e::too_large : upload_result_e::bad_encoding;
      }
      inflated = std::move(*result);
      data = inflated;
    } else {
      return upload_result_e::bad_encoding;
    }

    const auto file_name = part_file_name(part, segment);
    const auto path = entry.folder / file_name;
    {
      std::ofstream file {path, std::ios::binary | std::ios::trunc};
      file.write(data.data(), static_cast<std::streamsize>(data.size()));
      if (!file) {
        return upload_result_e::write_failed;
      }
    }

    const auto key = segment == 0 ? std::string {part_name(part)} : std::format("{}-{}", part_name(part), segment);
    entry.manifest["parts"][key] = {
      {"file", file_name},
      {"bytes", data.size()},
      {"received", readable_time(std::chrono::system_clock::now())},
    };
    write_manifest(entry);

    // With the client's pacing trace, where frames spent their time can be worked out. The log is the last part
    // the client sends, which completes the trace. A client can send them before the host has seen the stream
    // end, while frames are still being logged: then the session's end does both, with the whole frame log.
    if (part == part_e::client_pacing) {
      entry.pacing_received = true;
    } else if (part == part_e::client_log) {
      entry.log_received = true;
    }
    const bool ended = entry.ended.has_value();
    const auto folder = entry.folder;
    const auto trace_id = it->first;
    lock.unlock();
    if (ended && part == part_e::client_pacing) {
      write_summary(folder);
    } else if (ended && part == part_e::client_log) {
      complete(trace_id, folder);
    }
    return upload_result_e::stored;
  }

  void reset_store() {
    std::lock_guard lock {store_mutex};
    store.clear();
    completed.clear();
  }

  void set_complete_callback(complete_callback_t callback) {
    std::lock_guard lock {store_mutex};
    complete_callback = std::move(callback);
  }

  bool complete_again(const fs::path &root, std::string_view name) {
    const auto folder = find(root, name);
    if (!folder) {
      return false;
    }
    std::ifstream file {*folder / manifest_file, std::ios::binary};
    const auto manifest = file ? nlohmann::json::parse(file, nullptr, false) : nlohmann::json {};
    const auto id = manifest.is_object() ? manifest.value("id", std::string {}) : std::string {};
    if (id.empty()) {
      return false;
    }

    complete_callback_t callback;
    {
      std::lock_guard lock {store_mutex};
      callback = complete_callback;
      completed.insert(id);
    }
    if (!callback) {
      return false;
    }
    std::thread([callback = std::move(callback), folder = *folder, id]() {
      callback(folder, id);
    }).detach();
    return true;
  }

  void set_completion_delay_for_testing(std::chrono::milliseconds delay) {
    std::lock_guard lock {store_mutex};
    completion_delay = delay;
  }

  std::vector<std::string> attach(const fs::path &folder, std::string_view plugin_id, const fs::path &source, const nlohmann::json &description) {
    const auto target = folder / attachments_folder / safe_name(plugin_id, 64);
    std::error_code ec;
    fs::remove_all(target, ec);

    std::vector<std::string> copied;
    std::uintmax_t bytes = 0;
    if (fs::is_directory(source, ec)) {
      std::vector<fs::path> files;
      // Links aren't followed, so a plugin can only attach what it wrote itself
      for (fs::recursive_directory_iterator it {source, fs::directory_options::none, ec}, end; !ec && it != end; it.increment(ec)) {
        if (std::error_code status_ec; it->is_regular_file(status_ec) && !it->is_symlink(status_ec)) {
          files.push_back(it->path());
        }
      }
      std::ranges::sort(files);

      for (const auto &file : files) {
        const auto relative = file.lexically_relative(source);
        auto relative_text = relative.generic_string();
        std::error_code size_ec;
        const auto size = fs::file_size(file, size_ec);
        if (size_ec || !is_safe_relative(relative_text)) {
          continue;
        }
        if (copied.size() >= max_attachment_files || bytes + size > max_attachment_bytes) {
          BOOST_LOG(warning) << "Plugin ["sv << plugin_id << "] attached more to session trace "sv << folder.filename().string() << " than is kept"sv;
          break;
        }
        std::error_code copy_ec;
        fs::create_directories((target / relative).parent_path(), copy_ec);
        fs::copy_file(file, target / relative, fs::copy_options::overwrite_existing, copy_ec);
        if (!copy_ec) {
          bytes += size;
          copied.push_back(std::move(relative_text));
        }
      }
    }

    auto entry = description.is_object() ? description : nlohmann::json::object();
    entry["files"] = copied;

    std::lock_guard lock {store_mutex};
    const auto in_store = std::ranges::find_if(store, [&folder](const auto &item) {
      return item.second.folder == folder;
    });
    if (in_store != store.end()) {
      in_store->second.manifest["attachments"][std::string {plugin_id}] = entry;
      write_manifest(in_store->second);
    } else {
      // The session's upload window has passed: its description is only on disk
      entry_t stored;
      stored.folder = folder;
      std::ifstream file {folder / manifest_file, std::ios::binary};
      stored.manifest = file ? nlohmann::json::parse(file, nullptr, false) : nlohmann::json::object();
      if (!stored.manifest.is_object()) {
        stored.manifest = nlohmann::json::object();
      }
      file.close();
      stored.manifest["attachments"][std::string {plugin_id}] = entry;
      write_manifest(stored);
    }
    return copied;
  }

  std::optional<fs::path> find_file(const fs::path &root, std::string_view name, std::string_view relative) {
    const auto folder = find(root, name);
    if (!folder || !is_safe_relative(relative)) {
      return std::nullopt;
    }
    const auto path = *folder / fs::path {std::string {relative}};
    std::error_code ec;
    if (!fs::is_regular_file(fs::symlink_status(path, ec)) || ec) {
      return std::nullopt;
    }
    return path;
  }

  std::vector<summary_t> list(const fs::path &root) {
    std::vector<summary_t> sessions;
    for (const auto &folder : session_folders(root)) {
      summary_t summary;
      summary.name = folder.filename().string();

      std::error_code ec;
      for (fs::directory_iterator it {folder, ec}, end; !ec && it != end; it.increment(ec)) {
        if (std::error_code file_ec; it->is_regular_file(file_ec)) {
          summary.files.push_back(it->path().filename().string());
        }
      }
      std::ranges::sort(summary.files);
      summary.bytes = folder_bytes(folder);

      const auto read_json = [&folder](std::string_view name) {
        std::ifstream file {folder / name, std::ios::binary};
        if (!file) {
          return nlohmann::json::object();
        }
        auto json = nlohmann::json::parse(file, nullptr, false);
        return json.is_discarded() ? nlohmann::json::object() : json;
      };
      summary.manifest = read_json(manifest_file);

      // Sessions traced before summaries were written get theirs now
      if (std::error_code exists_ec; !fs::exists(folder / summary_file, exists_ec) && fs::exists(folder / part_file_name(part_e::client_pacing), exists_ec)) {
        write_summary(folder);
      }
      summary.summary = read_json(summary_file);
      sessions.push_back(std::move(summary));
    }
    return sessions;
  }

  std::optional<fs::path> find(const fs::path &root, std::string_view name) {
    if (!is_folder_name(name)) {
      return std::nullopt;
    }
    const auto folder = root / std::string {name};
    std::error_code ec;
    if (!fs::is_directory(folder, ec)) {
      return std::nullopt;
    }
    return folder;
  }

  bool remove(const fs::path &root, std::string_view name) {
    const auto folder = find(root, name);
    if (!folder) {
      return false;
    }
    std::error_code ec;
    fs::remove_all(*folder, ec);
    return !ec;
  }

  void prune(const fs::path &root, std::size_t max_sessions, std::uintmax_t max_bytes) {
    std::uintmax_t total = 0;
    std::size_t kept = 0;
    for (const auto &folder : session_folders(root)) {
      const auto bytes = folder_bytes(folder);
      // The newest is always kept, however large it is
      if (kept == 0 || (kept < max_sessions && total + bytes <= max_bytes)) {
        total += bytes;
        ++kept;
        continue;
      }

      std::error_code ec;
      fs::remove_all(folder, ec);
      if (ec) {
        BOOST_LOG(warning) << "Couldn't remove the old session trace "sv << folder.string() << ": "sv << ec.message();
      }
    }
  }

  std::optional<std::string> zip_folder(const fs::path &folder) {
    std::vector<fs::path> files;
    std::error_code ec;
    for (fs::recursive_directory_iterator it {folder, ec}, end; !ec && it != end; it.increment(ec)) {
      if (std::error_code file_ec; it->is_regular_file(file_ec) && !it->is_symlink(file_ec)) {
        files.push_back(it->path());
      }
    }
    if (ec) {
      return std::nullopt;
    }
    std::ranges::sort(files);

    // Every entry is dated now, in MS-DOS form
    const auto now = std::chrono::system_clock::to_time_t(std::chrono::system_clock::now());
    std::tm local {};
#ifdef _WIN32
    localtime_s(&local, &now);
#else
    localtime_r(&now, &local);
#endif
    const auto dos_time = static_cast<std::uint32_t>((local.tm_hour << 11) | (local.tm_min << 5) | (local.tm_sec / 2));
    const auto dos_date = static_cast<std::uint32_t>(((std::max(local.tm_year, 80) - 80) << 9) | ((local.tm_mon + 1) << 5) | local.tm_mday);

    std::string zip;
    std::string central;
    for (const auto &path : files) {
      std::ifstream file {path, std::ios::binary};
      if (!file) {
        return std::nullopt;
      }
      std::ostringstream content;
      content << file.rdbuf();
      const auto data = content.str();
      const auto deflated = raw_deflate(data);
      if (!deflated || data.size() > 0xFFFFFFFFull || zip.size() > 0xFFFFFFFFull) {
        return std::nullopt;
      }

      const auto name = path.lexically_relative(folder).generic_string();
      const auto crc = static_cast<std::uint32_t>(crc32(crc32(0, nullptr, 0), reinterpret_cast<const Bytef *>(data.data()), static_cast<uInt>(data.size())));
      const auto offset = static_cast<std::uint32_t>(zip.size());

      // Local file header
      put_le(zip, 0x04034b50, 4);
      put_le(zip, 20, 2);  // Version needed
      put_le(zip, 0, 2);  // Flags
      put_le(zip, 8, 2);  // Deflated
      put_le(zip, dos_time, 2);
      put_le(zip, dos_date, 2);
      put_le(zip, crc, 4);
      put_le(zip, static_cast<std::uint32_t>(deflated->size()), 4);
      put_le(zip, static_cast<std::uint32_t>(data.size()), 4);
      put_le(zip, static_cast<std::uint32_t>(name.size()), 2);
      put_le(zip, 0, 2);  // Extra field
      zip += name;
      zip += *deflated;

      // Central directory entry
      put_le(central, 0x02014b50, 4);
      put_le(central, 20, 2);  // Version made by
      put_le(central, 20, 2);  // Version needed
      put_le(central, 0, 2);  // Flags
      put_le(central, 8, 2);  // Deflated
      put_le(central, dos_time, 2);
      put_le(central, dos_date, 2);
      put_le(central, crc, 4);
      put_le(central, static_cast<std::uint32_t>(deflated->size()), 4);
      put_le(central, static_cast<std::uint32_t>(data.size()), 4);
      put_le(central, static_cast<std::uint32_t>(name.size()), 2);
      put_le(central, 0, 2);  // Extra field
      put_le(central, 0, 2);  // Comment
      put_le(central, 0, 2);  // Disk
      put_le(central, 0, 2);  // Internal attributes
      put_le(central, 0, 4);  // External attributes
      put_le(central, offset, 4);
      central += name;
    }

    const auto central_offset = static_cast<std::uint32_t>(zip.size());
    zip += central;

    // End of central directory
    put_le(zip, 0x06054b50, 4);
    put_le(zip, 0, 2);  // This disk
    put_le(zip, 0, 2);  // Disk with the central directory
    put_le(zip, static_cast<std::uint32_t>(files.size()), 2);
    put_le(zip, static_cast<std::uint32_t>(files.size()), 2);
    put_le(zip, static_cast<std::uint32_t>(central.size()), 4);
    put_le(zip, central_offset, 4);
    put_le(zip, 0, 2);  // Comment
    return zip;
  }
}  // namespace session_trace
