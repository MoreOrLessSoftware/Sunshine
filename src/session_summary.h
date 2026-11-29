/**
 * @file src/session_summary.h
 * @brief Declarations for joining a session's host and client traces into a summary of where frames spent their time.
 */
#pragma once

// standard includes
#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

// lib includes
#include <nlohmann/json.hpp>

namespace session_trace {
  /**
   * @brief Name of the file holding a session's summary, in its folder.
   */
  inline constexpr std::string_view summary_file {"summary.json"};

  /**
   * @brief Join the host's frames with the client's pacing trace, and summarize where frames spent their time.
   *
   * @details Rows are matched by the frame's RTP timestamp: the host's `rtp_us` is the client's `host_us`. The
   *          host's points are microseconds after the frame was presented on the host, and the client's
   *          `capture_local_us` is that moment on the client's clock, from clock sync, so each host point is placed
   *          on the client's clock to measure the network. Frames without clock sync (`capture_local_us` of 0) are
   *          left out.
   *
   *          The summary has, for each stage, the mean, median, 95th and 99th percentiles and maximum in
   *          microseconds, the frames with the longest capture to present with each of their stages, and the rate
   *          the host's clock ran at against the client's when the client's trace says.
   *
   * @param host_frames The host's `host-frames.csv`.
   * @param client_pacing Each segment of the client's pacing trace, in order.
   * @return The summary.
   */
  nlohmann::json summarize(std::string_view host_frames, const std::vector<std::string> &client_pacing);

  /**
   * @brief Summarize a session's traces into the summary file in its folder.
   *
   * @param folder The session's folder.
   * @return `true` if the summary was written. Nothing is written without the host's frames and the client's
   *         pacing trace.
   */
  bool write_summary(const std::filesystem::path &folder);
}  // namespace session_trace
