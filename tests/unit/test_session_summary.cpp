/**
 * @file tests/unit/test_session_summary.cpp
 * @brief Test src/session_summary.*.
 */
// test includes
#include "../tests_common.h"

// standard includes
#include <filesystem>
#include <format>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

// local includes
#include <src/session_summary.h>
#include <src/session_trace.h>

namespace fs = std::filesystem;

namespace {
  constexpr std::string_view host_header = "frame,rtp_us,present_us,present_interval_us,acquired_us,queued_us,popped_us,converted_us,flushed_us,submitted_us,gpu_done_us,encoded_us,broadcast_popped_us,header_us,sent_us,bytes,packets,fec_us,encrypt_us,pacing_us,send_us,replaced,idr,presents\n";
  constexpr std::string_view client_header = "frame,host_us,arrival_us,present_us,first_packet_us,last_packet_us,decoded_us,capture_local_us\n";

  /**
   * @brief A host row with the points the summary uses.
   *
   * @param rtp RTP time.
   * @param encoded Presented to encoded.
   * @param header Presented to header sent.
   * @param sent Presented to last packet sent.
   * @param idr Whether it's a key frame.
   * @return The row.
   */
  std::string host_row(int rtp, int encoded, int header, int sent, bool idr = false) {
    return std::format("1,{},0,-1,0,0,0,0,-1,-1,-1,{},0,{},{},5000,4,0,0,0,0,0,{},1\n", rtp, encoded, header, sent, idr ? 1 : 0);
  }

  /**
   * @brief A client row.
   *
   * @return The row.
   */
  std::string client_row(int frame, int host, int capture, int first, int last, int decoded, int arrival, int present) {
    return std::format("{},{},{},{},{},{},{},{}\n", frame, host, arrival, present, first, last, decoded, capture);
  }

  /**
   * @brief Read a whole file.
   *
   * @param path The file.
   * @return Its contents.
   */
  std::string read(const fs::path &path) {
    std::ifstream file {path, std::ios::binary};
    std::ostringstream out;
    out << file.rdbuf();
    return out.str();
  }

  /**
   * @brief A folder of its own for each test, removed afterwards.
   */
  class SessionSummaryFolderTest: public ::testing::Test {
  protected:
    void SetUp() override {
      folder = fs::temp_directory_path() / "sunshine-session-summary-tests" / ::testing::UnitTest::GetInstance()->current_test_info()->name();
      fs::remove_all(folder);
      fs::create_directories(folder);
      session_trace::reset_store();
    }

    void TearDown() override {
      session_trace::reset_store();
      std::error_code ec;
      fs::remove_all(folder.parent_path(), ec);
    }

    fs::path folder;  ///< The session's folder.
  };
}  // namespace

TEST(SessionSummaryTest, PlacesEachStageOnOneClock) {
  const auto host = std::string {host_header} + host_row(1000, 5000, 6000, 8000, true);
  // Captured at 100000 on the client's clock: the header lands 1000 us after it was sent, the last packet 1500
  const auto client = std::string {client_header} + client_row(1, 1000, 100000, 107000, 109500, 111000, 112000, 113000);

  const auto summary = session_trace::summarize(host, {client});
  EXPECT_EQ(summary["host_frames"], 1);
  EXPECT_EQ(summary["client_frames"], 1);
  EXPECT_EQ(summary["matched_frames"], 1);

  const auto &stages = summary["stages"];
  EXPECT_EQ(stages["host_encoded"]["p50_us"], 5000);
  EXPECT_EQ(stages["host_header"]["p50_us"], 6000);
  EXPECT_EQ(stages["host_sent"]["p50_us"], 8000);
  EXPECT_EQ(stages["network_first_packet"]["p50_us"], 1000);
  EXPECT_EQ(stages["network_last_packet"]["p50_us"], 1500);
  EXPECT_EQ(stages["receive"]["p50_us"], 2500);
  EXPECT_EQ(stages["decode"]["p50_us"], 1500);
  EXPECT_EQ(stages["decode_wait"]["p50_us"], 1000);
  EXPECT_EQ(stages["pacer_hold"]["p50_us"], 1000);
  EXPECT_EQ(stages["capture_to_present"]["p50_us"], 13000);
  EXPECT_EQ(stages["capture_to_present"]["count"], 1);

  ASSERT_EQ(summary["worst_frames"].size(), 1);
  EXPECT_EQ(summary["worst_frames"][0]["capture_to_present_us"], 13000);
  EXPECT_EQ(summary["worst_frames"][0]["idr"], true);
  EXPECT_EQ(summary["worst_frames"][0]["bytes"], 5000);
  EXPECT_FALSE(summary.contains("host_clock_rate"));
}

TEST(SessionSummaryTest, LeavesOutWhatCantBeJoined) {
  const auto host = std::string {host_header} + host_row(1000, 5000, 6000, 8000) + host_row(2000, -1, 6000, 8000) + "not,a,row\n";
  const auto client = std::string {client_header} +
                      client_row(1, 9999, 100000, 107000, 109500, 111000, 112000, 113000) +  // No such host frame
                      client_row(2, 1000, 0, 107000, 109500, 111000, 112000, 113000) +  // No clock sync
                      client_row(3, 2000, 200000, 0, 0, 0, 212000, 213000);  // Packet times unknown

  const auto summary = session_trace::summarize(host, {client});
  EXPECT_EQ(summary["unmatched_client_frames"], 1);
  EXPECT_EQ(summary["frames_without_clock_sync"], 1);
  EXPECT_EQ(summary["matched_frames"], 1);

  const auto &stages = summary["stages"];
  EXPECT_EQ(stages["host_encoded"]["count"], 0);
  EXPECT_EQ(stages["network_first_packet"]["count"], 0);
  EXPECT_EQ(stages["decode"]["count"], 0);
  EXPECT_EQ(stages["pacer_hold"]["p50_us"], 1000);
  EXPECT_EQ(stages["capture_to_present"]["p50_us"], 13000);
}

TEST(SessionSummaryTest, ReadsSegmentsCommentsAndTheClockRate) {
  const auto host = std::string {host_header} + host_row(1000, 1, 2, 3) + host_row(2000, 1, 2, 3);
  const auto first = "# Moonlight frame pacing trace\r\n" + std::string {client_header} + client_row(1, 1000, 100, 0, 0, 0, 0, 1100);
  const auto second = std::string {"# comment\n"} + std::string {client_header} + client_row(1, 2000, 100, 0, 0, 0, 0, 2100) + "#\n# host clock rate: -2.5 ppm over 31.2 s\n";

  const auto summary = session_trace::summarize(host, {first, second});
  EXPECT_EQ(summary["client_frames"], 2);
  EXPECT_EQ(summary["matched_frames"], 2);
  EXPECT_EQ(summary["stages"]["capture_to_present"]["min_us"], 1000);
  EXPECT_EQ(summary["stages"]["capture_to_present"]["max_us"], 2000);
  EXPECT_EQ(summary["host_clock_rate"]["ppm"], -2.5);
  EXPECT_EQ(summary["host_clock_rate"]["seconds"], 31.2);
}

TEST(SessionSummaryTest, ReadsTheFrameTimingFormatInAnyColumnOrder) {
  // As a client writing moonlight-common-c's frame timing format might: the required columns in its own order, with
  // others of its own among them
  const auto host = std::string {host_header} + host_row(1000, 5000, 6000, 8000);
  const auto client = std::string {"# moonlight frame timing v1\n# session trace abc\n"} +
                      "present_us,vsync_choice,capture_local_us,frame,last_packet_us,host_us,first_packet_us,decoded_us,arrival_us,frame_bytes\n" +
                      "113000,4,100000,1,109500,1000,107000,111000,112000,5000\n";

  const auto summary = session_trace::summarize(host, {client});
  EXPECT_EQ(summary["matched_frames"], 1);
  EXPECT_EQ(summary["stages"]["network_first_packet"]["p50_us"], 1000);
  EXPECT_EQ(summary["stages"]["decode"]["p50_us"], 1500);
  EXPECT_EQ(summary["stages"]["pacer_hold"]["p50_us"], 1000);
  EXPECT_EQ(summary["stages"]["capture_to_present"]["p50_us"], 13000);
}

TEST(SessionSummaryTest, ListsTheTenWorstFrames) {
  std::string host {host_header};
  std::string client {client_header};
  for (int i = 1; i <= 15; ++i) {
    host += host_row(i * 1000, 1, 2, 3);
    client += client_row(i, i * 1000, 100, 0, 0, 0, 0, 100 + i * 10);
  }

  const auto summary = session_trace::summarize(host, {client});
  const auto &worst = summary["worst_frames"];
  ASSERT_EQ(worst.size(), 10);
  EXPECT_EQ(worst[0]["frame"], 15);
  EXPECT_EQ(worst[0]["capture_to_present_us"], 150);
  EXPECT_EQ(worst[9]["frame"], 6);
  EXPECT_TRUE(worst[0]["decode_us"].is_null());

  const auto &stage = summary["stages"]["capture_to_present"];
  EXPECT_EQ(stage["count"], 15);
  EXPECT_EQ(stage["mean_us"], 80);
  EXPECT_EQ(stage["p50_us"], 80);
  EXPECT_EQ(stage["p95_us"], 150);
}

TEST(SessionSummaryTest, HandlesEmptyTraces) {
  const auto summary = session_trace::summarize("", {""});
  EXPECT_EQ(summary["matched_frames"], 0);
  EXPECT_EQ(summary["stages"]["capture_to_present"]["count"], 0);
  EXPECT_TRUE(summary["worst_frames"].empty());
}

TEST_F(SessionSummaryFolderTest, WritesTheSummaryWhenBothTracesAreThere) {
  EXPECT_FALSE(session_trace::write_summary(folder));

  std::ofstream {folder / "host-frames.csv", std::ios::binary} << host_header << host_row(1000, 1, 2, 3) << host_row(2000, 1, 2, 3);
  EXPECT_FALSE(session_trace::write_summary(folder));

  std::ofstream {folder / "client-pacing.csv", std::ios::binary} << client_header << client_row(1, 1000, 100, 0, 0, 0, 0, 1100);
  std::ofstream {folder / "client-pacing-1.csv", std::ios::binary} << client_header << client_row(2, 2000, 100, 0, 0, 0, 0, 2100);
  // Not read: the segment before it is missing
  std::ofstream {folder / "client-pacing-3.csv", std::ios::binary} << client_header << client_row(3, 3000, 100, 0, 0, 0, 0, 3100);
  EXPECT_TRUE(session_trace::write_summary(folder));

  const auto summary = nlohmann::json::parse(read(folder / session_trace::summary_file));
  EXPECT_EQ(summary["client_frames"], 2);
  EXPECT_EQ(summary["matched_frames"], 2);
}

TEST_F(SessionSummaryFolderTest, IsWrittenWhenThePacingTraceArrives) {
  session_trace::start_info_t info;
  info.client_cert = "cert";
  const auto recording = session_trace::begin(folder, info, 2);
  ASSERT_TRUE(recording);
  recording->finish();
  std::ofstream {recording->folder() / "host-frames.csv", std::ios::binary} << host_header << host_row(1000, 1, 2, 3);

  const auto pacing = std::string {client_header} + client_row(1, 1000, 100, 0, 0, 0, 0, 1100);
  EXPECT_EQ(session_trace::store_upload(recording->id(), "cert", session_trace::part_e::client_log, 0, "log", ""), session_trace::upload_result_e::stored);
  EXPECT_FALSE(fs::exists(recording->folder() / session_trace::summary_file));
  EXPECT_EQ(session_trace::store_upload(recording->id(), "cert", session_trace::part_e::client_pacing, 0, pacing, ""), session_trace::upload_result_e::stored);
  EXPECT_TRUE(fs::exists(recording->folder() / session_trace::summary_file));

  const auto sessions = session_trace::list(folder);
  ASSERT_EQ(sessions.size(), 1);
  EXPECT_EQ(sessions[0].summary["matched_frames"], 1);
}

TEST_F(SessionSummaryFolderTest, ListingSummarizesOlderSessions) {
  const auto session = folder / "20260101-000000-a-11111111";
  fs::create_directories(session);
  std::ofstream {session / "host-frames.csv", std::ios::binary} << host_header << host_row(1000, 1, 2, 3);
  std::ofstream {session / "client-pacing.csv", std::ios::binary} << client_header << client_row(1, 1000, 100, 0, 0, 0, 0, 1100);
  const auto host_only = folder / "20260102-000000-b-22222222";
  fs::create_directories(host_only);
  std::ofstream {host_only / "host-frames.csv", std::ios::binary} << host_header;

  const auto sessions = session_trace::list(folder);
  ASSERT_EQ(sessions.size(), 2);
  EXPECT_TRUE(sessions[0].summary.empty());
  EXPECT_FALSE(fs::exists(host_only / session_trace::summary_file));
  EXPECT_EQ(sessions[1].summary["matched_frames"], 1);
  EXPECT_TRUE(fs::exists(session / session_trace::summary_file));
}
