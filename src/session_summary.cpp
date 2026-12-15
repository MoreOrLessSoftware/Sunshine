/**
 * @file src/session_summary.cpp
 * @brief Definitions for joining a session's host and client traces into a summary of where frames spent their time.
 */
// standard includes
#include <algorithm>
#include <array>
#include <charconv>
#include <cmath>
#include <cstdint>
#include <fstream>
#include <limits>
#include <optional>
#include <regex>
#include <sstream>
#include <unordered_map>

// local includes
#include "session_summary.h"

namespace fs = std::filesystem;

namespace session_trace {
  namespace {
    constexpr std::int64_t missing = std::numeric_limits<std::int64_t>::min();  ///< A field that isn't a number.

    /**
     * @brief A CSV file's columns and its rows as numbers.
     */
    struct table_t {
      std::vector<std::string> columns;  ///< Column names, from the first line that isn't a comment.
      std::vector<std::vector<std::int64_t>> rows;  ///< Each row's fields, `missing` where a field isn't a number.

      /**
       * @brief Find a column.
       *
       * @param name The column's name.
       * @return Its index, or nothing if there is no such column.
       */
      std::optional<std::size_t> column(std::string_view name) const {
        const auto it = std::ranges::find(columns, name);
        if (it == columns.end()) {
          return std::nullopt;
        }
        return static_cast<std::size_t>(it - columns.begin());
      }
    };

    /**
     * @brief Split a line at commas.
     *
     * @param line The line.
     * @return Its fields.
     */
    std::vector<std::string_view> split(std::string_view line) {
      std::vector<std::string_view> fields;
      std::size_t start = 0;
      while (true) {
        const auto comma = line.find(',', start);
        fields.push_back(line.substr(start, comma == std::string_view::npos ? std::string_view::npos : comma - start));
        if (comma == std::string_view::npos) {
          return fields;
        }
        start = comma + 1;
      }
    }

    /**
     * @brief Read a CSV file with numeric fields, skipping comment lines that start with `#`.
     *
     * @param text The file's contents.
     * @param into Table the rows are added to. Its columns are set from the first header seen.
     */
    void parse(std::string_view text, table_t &into) {
      bool header = true;
      std::size_t start = 0;
      while (start < text.size()) {
        auto end = text.find('\n', start);
        if (end == std::string_view::npos) {
          end = text.size();
        }
        auto line = text.substr(start, end - start);
        start = end + 1;
        if (!line.empty() && line.back() == '\r') {
          line.remove_suffix(1);
        }
        if (line.empty() || line.front() == '#') {
          continue;
        }

        if (header) {
          header = false;
          if (into.columns.empty()) {
            for (const auto field : split(line)) {
              into.columns.emplace_back(field);
            }
          }
          continue;
        }

        std::vector<std::int64_t> row;
        for (const auto field : split(line)) {
          std::int64_t value = missing;
          const auto [ptr, ec] = std::from_chars(field.data(), field.data() + field.size(), value);
          row.push_back(ec == std::errc {} && ptr == field.data() + field.size() ? value : missing);
        }
        into.rows.push_back(std::move(row));
      }
    }

    /**
     * @brief Get a field of a row.
     *
     * @param row The row.
     * @param column The field's column, if the table has it.
     * @return The field, or `missing`.
     */
    std::int64_t field(const std::vector<std::int64_t> &row, std::optional<std::size_t> column) {
      return column && *column < row.size() ? row[*column] : missing;
    }

    /**
     * @brief Stages of a frame's way from the host's present to the client's, in order.
     */
    constexpr std::array<std::string_view, 10> stage_names {
      "host_encoded",  ///< Host: presented to encoded.
      "host_header",  ///< Host: presented to the frame header sent, what Moonlight shows as host latency.
      "host_sent",  ///< Host: presented to the last packet sent.
      "network_first_packet",  ///< The frame header's way to the client: host send to the first packet's arrival.
      "network_last_packet",  ///< The last packet's way: host send to its arrival.
      "receive",  ///< Client: first packet to last.
      "decode",  ///< Client: last packet to decoded.
      "decode_wait",  ///< Client: decoded to the GPU finishing it, when the pacer took it.
      "pacer_hold",  ///< Client: pacer took the frame to presenting it.
      "capture_to_present",  ///< Host's present to the client's present.
    };

    /**
     * @brief The value a fraction of the way through sorted values, by nearest rank.
     *
     * @param sorted Values in ascending order. Must not be empty.
     * @param fraction How far through, from 0 to 1.
     * @return The value.
     */
    std::int64_t percentile(const std::vector<std::int64_t> &sorted, double fraction) {
      const auto rank = static_cast<std::size_t>(std::ceil(fraction * static_cast<double>(sorted.size())));
      return sorted[std::clamp<std::size_t>(rank, 1, sorted.size()) - 1];
    }

    /**
     * @brief Describe a stage's values.
     *
     * @param values The values, in microseconds.
     * @return Count, mean, median, 95th and 99th percentiles, minimum and maximum, or just a count of 0.
     */
    nlohmann::json describe(std::vector<std::int64_t> values) {
      if (values.empty()) {
        return {{"count", 0}};
      }
      std::ranges::sort(values);
      long double total = 0;
      for (const auto value : values) {
        total += value;
      }
      return {
        {"count", values.size()},
        {"mean_us", std::llround(total / values.size())},
        {"p50_us", percentile(values, 0.50)},
        {"p95_us", percentile(values, 0.95)},
        {"p99_us", percentile(values, 0.99)},
        {"min_us", values.front()},
        {"max_us", values.back()},
      };
    }

    /**
     * @brief Find what the client's trace says of the host's clock rate.
     *
     * @param text The client's pacing trace.
     * @return The rate in parts per million and the seconds it's measured over, or nothing.
     */
    std::optional<nlohmann::json> clock_rate(std::string_view text) {
      static const std::regex line {R"(# host clock rate: (-?[0-9.]+) ppm over ([0-9.]+) s)"};
      std::match_results<std::string_view::const_iterator> match;
      if (!std::regex_search(text.begin(), text.end(), match, line)) {
        return std::nullopt;
      }
      return nlohmann::json {
        {"ppm", std::stod(match[1].str())},
        {"seconds", std::stod(match[2].str())},
      };
    }
  }  // namespace

  nlohmann::json summarize(std::string_view host_frames, const std::vector<std::string> &client_pacing) {
    table_t host;
    parse(host_frames, host);
    table_t client;
    for (const auto &segment : client_pacing) {
      parse(segment, client);
    }

    // The host's points, by the frame's RTP time
    struct host_frame_t {
      std::int64_t encoded;
      std::int64_t header;
      std::int64_t sent;
      std::int64_t bytes;
      std::int64_t idr;
    };

    std::unordered_map<std::int64_t, host_frame_t> host_by_rtp;
    const auto h_rtp = host.column("rtp_us");
    const auto h_encoded = host.column("encoded_us");
    const auto h_header = host.column("header_us");
    const auto h_sent = host.column("sent_us");
    const auto h_bytes = host.column("bytes");
    const auto h_idr = host.column("idr");
    for (const auto &row : host.rows) {
      const auto rtp = field(row, h_rtp);
      if (rtp != missing) {
        host_by_rtp[rtp] = {field(row, h_encoded), field(row, h_header), field(row, h_sent), field(row, h_bytes), field(row, h_idr)};
      }
    }

    const auto c_host = client.column("host_us");
    const auto c_capture = client.column("capture_local_us");
    const auto c_first = client.column("first_packet_us");
    const auto c_last = client.column("last_packet_us");
    const auto c_decoded = client.column("decoded_us");
    const auto c_arrival = client.column("arrival_us");
    const auto c_present = client.column("present_us");
    const auto c_frame = client.column("frame");

    std::array<std::vector<std::int64_t>, stage_names.size()> stages;

    struct joined_t {
      std::int64_t frame;
      std::int64_t rtp;
      std::int64_t bytes;
      bool idr;
      std::array<std::int64_t, stage_names.size()> values;
    };

    std::vector<joined_t> joined;
    std::size_t without_clock_sync = 0;
    std::size_t unmatched = 0;
    for (const auto &row : client.rows) {
      const auto it = host_by_rtp.find(field(row, c_host));
      if (it == host_by_rtp.end()) {
        ++unmatched;
        continue;
      }
      const auto capture = field(row, c_capture);
      if (capture == missing || capture <= 0) {
        ++without_clock_sync;
        continue;
      }

      const auto &h = it->second;
      const auto first = field(row, c_first);
      const auto last = field(row, c_last);
      const auto decoded = field(row, c_decoded);
      const auto arrival = field(row, c_arrival);
      const auto present = field(row, c_present);

      // A point the frame didn't pass, or that wasn't recorded, leaves its stages out
      const auto known = [](std::int64_t value) {
        return value != missing && value >= 0;
      };
      const auto known_local = [](std::int64_t value) {
        return value != missing && value > 0;
      };
      const auto between = [](bool ok, std::int64_t from, std::int64_t to) {
        return ok ? to - from : missing;
      };

      joined_t frame {field(row, c_frame), it->first, h.bytes, h.idr == 1, {}};
      frame.values = {
        known(h.encoded) ? h.encoded : missing,
        known(h.header) ? h.header : missing,
        known(h.sent) ? h.sent : missing,
        between(known(h.header) && known_local(first), capture + h.header, first),
        between(known(h.sent) && known_local(last), capture + h.sent, last),
        between(known_local(first) && known_local(last), first, last),
        between(known_local(last) && known_local(decoded), last, decoded),
        between(known_local(decoded) && known_local(arrival), decoded, arrival),
        between(known_local(arrival) && known_local(present), arrival, present),
        between(known_local(present), capture, present),
      };
      for (std::size_t i = 0; i < stage_names.size(); ++i) {
        if (frame.values[i] != missing) {
          stages[i].push_back(frame.values[i]);
        }
      }
      joined.push_back(frame);
    }

    nlohmann::json summary {
      {"version", 1},
      {"host_frames", host.rows.size()},
      {"client_frames", client.rows.size()},
      {"matched_frames", joined.size()},
      {"unmatched_client_frames", unmatched},
      {"frames_without_clock_sync", without_clock_sync},
    };

    nlohmann::json stage_summary = nlohmann::json::object();
    for (std::size_t i = 0; i < stage_names.size(); ++i) {
      stage_summary[std::string {stage_names[i]}] = describe(stages[i]);
    }
    summary["stages"] = stage_summary;

    // The frames that took longest, with where their time went
    const auto total = stage_names.size() - 1;
    std::erase_if(joined, [total](const joined_t &frame) {
      return frame.values[total] == missing;
    });
    const auto worst_count = std::min<std::size_t>(10, joined.size());
    std::partial_sort(joined.begin(), joined.begin() + worst_count, joined.end(), [total](const joined_t &a, const joined_t &b) {
      return a.values[total] > b.values[total];
    });
    nlohmann::json worst = nlohmann::json::array();
    for (std::size_t i = 0; i < worst_count; ++i) {
      const auto &frame = joined[i];
      nlohmann::json entry {{"frame", frame.frame}, {"rtp_us", frame.rtp}, {"bytes", frame.bytes}, {"idr", frame.idr}};
      for (std::size_t stage = 0; stage < stage_names.size(); ++stage) {
        entry[std::string {stage_names[stage]} + "_us"] = frame.values[stage] == missing ? nlohmann::json(nullptr) : nlohmann::json(frame.values[stage]);
      }
      worst.push_back(std::move(entry));
    }
    summary["worst_frames"] = worst;

    for (auto it = client_pacing.rbegin(); it != client_pacing.rend(); ++it) {
      if (auto rate = clock_rate(*it)) {
        summary["host_clock_rate"] = *rate;
        break;
      }
    }
    return summary;
  }

  bool write_summary(const fs::path &folder) {
    const auto read = [](const fs::path &path) -> std::optional<std::string> {
      std::ifstream file {path, std::ios::binary};
      if (!file) {
        return std::nullopt;
      }
      std::ostringstream content;
      content << file.rdbuf();
      return content.str();
    };

    const auto host = read(folder / "host-frames.csv");
    if (!host) {
      return false;
    }

    // client-pacing.csv, then client-pacing-1.csv and on, while they're there. They're in the frame timing format
    // (moonlight-common-c's docs/frame-timing.md), whose columns are found by name.
    std::vector<std::string> client;
    for (unsigned segment = 0;; ++segment) {
      const auto name = segment == 0 ? std::string {"client-pacing.csv"} : "client-pacing-" + std::to_string(segment) + ".csv";
      auto text = read(folder / name);
      if (!text) {
        break;
      }
      client.push_back(std::move(*text));
    }
    if (client.empty()) {
      return false;
    }

    std::ofstream out {folder / summary_file, std::ios::binary | std::ios::trunc};
    out << summarize(*host, client).dump(2) << '\n';
    return static_cast<bool>(out);
  }
}  // namespace session_trace
