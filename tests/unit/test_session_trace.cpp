/**
 * @file tests/unit/test_session_trace.cpp
 * @brief Test src/session_trace.*.
 */
// test includes
#include "../tests_common.h"

// standard includes
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <filesystem>
#include <format>
#include <fstream>
#include <mutex>
#include <sstream>
#include <string>
#include <string_view>

// lib includes
#include <boost/property_tree/ptree.hpp>
#include <zlib.h>

// local includes
#include <src/nvhttp.h>
#include <src/rtsp.h>
#include <src/session_trace.h>
#include <src/stream.h>

namespace fs = std::filesystem;
using namespace std::chrono_literals;
using session_trace::part_e;
using session_trace::upload_result_e;

namespace {
  /**
   * @brief A folder of its own for each test, removed afterwards.
   */
  class SessionTraceTest: public ::testing::Test {
  protected:
    void SetUp() override {
      const auto *info = ::testing::UnitTest::GetInstance()->current_test_info();
      root = fs::temp_directory_path() / "sunshine-session-trace-tests" / info->name();
      fs::remove_all(root);
      fs::create_directories(root);
      session_trace::reset_store();
    }

    void TearDown() override {
      session_trace::reset_store();
      std::error_code ec;
      fs::remove_all(root, ec);
    }

    /**
     * @brief Start tracing a session of a client.
     *
     * @param cert The client's certificate.
     * @return The trace.
     */
    std::shared_ptr<session_trace::recording_t> start(const std::string &cert = "cert-a") {
      session_trace::start_info_t info;
      info.client_name = "nr200";
      info.client_uuid = "uuid-1";
      info.client_cert = cert;
      info.appid = 7;
      info.app_name = "Desktop";
      info.width = 2560;
      info.height = 1440;
      info.fps = 120;
      info.client_requested = true;
      info.host_version = "1.2.3";
      return session_trace::begin(root, info, 2);
    }

    fs::path root;  ///< Folder the sessions are kept in.
  };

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
   * @brief Read a session's description.
   *
   * @param folder The session's folder.
   * @return The description.
   */
  nlohmann::json manifest(const fs::path &folder) {
    return nlohmann::json::parse(read(folder / session_trace::manifest_file));
  }

  /**
   * @brief Compress data as a zlib or gzip stream.
   *
   * @param data The data.
   * @param gzip Whether to write a gzip header instead of a zlib one.
   * @return The stream.
   */
  std::string compress(std::string_view data, bool gzip = false) {
    z_stream stream {};
    deflateInit2(&stream, Z_DEFAULT_COMPRESSION, Z_DEFLATED, gzip ? MAX_WBITS + 16 : MAX_WBITS, 8, Z_DEFAULT_STRATEGY);
    std::string out(deflateBound(&stream, static_cast<uLong>(data.size())) + 32, '\0');
    stream.next_in = reinterpret_cast<Bytef *>(const_cast<char *>(data.data()));
    stream.avail_in = static_cast<uInt>(data.size());
    stream.next_out = reinterpret_cast<Bytef *>(out.data());
    stream.avail_out = static_cast<uInt>(out.size());
    deflate(&stream, Z_FINISH);
    out.resize(stream.total_out);
    deflateEnd(&stream);
    return out;
  }

  /**
   * @brief Read a little-endian number.
   *
   * @param data Where it is.
   * @param bytes How many bytes it takes.
   * @return The number.
   */
  std::uint32_t le(const char *data, int bytes) {
    std::uint32_t value = 0;
    for (int i = bytes - 1; i >= 0; --i) {
      value = (value << 8) | static_cast<unsigned char>(data[i]);
    }
    return value;
  }

  /**
   * @brief Find a file in a zip file and decompress it.
   *
   * @param zip The zip file.
   * @param name The file's name.
   * @return Its contents, or nothing if it isn't there.
   */
  std::optional<std::string> unzip(const std::string &zip, std::string_view name) {
    std::size_t offset = 0;
    while (offset + 30 <= zip.size() && le(zip.data() + offset, 4) == 0x04034b50) {
      const auto compressed = le(zip.data() + offset + 18, 4);
      const auto size = le(zip.data() + offset + 22, 4);
      const auto name_size = le(zip.data() + offset + 26, 2);
      const auto entry_name = zip.substr(offset + 30, name_size);
      const auto data_offset = offset + 30 + name_size;
      if (entry_name == name) {
        std::string out(size, '\0');
        z_stream stream {};
        inflateInit2(&stream, -MAX_WBITS);
        stream.next_in = reinterpret_cast<Bytef *>(const_cast<char *>(zip.data() + data_offset));
        stream.avail_in = compressed;
        stream.next_out = reinterpret_cast<Bytef *>(out.data());
        stream.avail_out = size;
        inflate(&stream, Z_FINISH);
        inflateEnd(&stream);
        return out;
      }
      offset = data_offset + compressed;
    }
    return std::nullopt;
  }

  /**
   * @brief Build the trace of a frame that was sent.
   *
   * @param index Frame index.
   * @return The trace.
   */
  frame_trace::trace_t sent_frame(std::int64_t index) {
    const auto start = frame_trace::trace_clock::now();
    frame_trace::trace_t trace;
    trace.frame_index = index;
    trace.rtp_timestamp = static_cast<std::uint32_t>(index * 750);
    for (std::size_t point = 0; point < static_cast<std::size_t>(frame_trace::point_e::count); ++point) {
      trace.at[point] = start + std::chrono::microseconds {point * 100};
    }
    return trace;
  }
}  // namespace

TEST(SessionTraceNamesTest, PartsHaveNamesAndFiles) {
  EXPECT_EQ(session_trace::parse_part("client-pacing"), part_e::client_pacing);
  EXPECT_EQ(session_trace::parse_part("client-log"), part_e::client_log);
  EXPECT_EQ(session_trace::parse_part("client-events"), part_e::client_events);
  EXPECT_EQ(session_trace::parse_part("host-frames"), std::nullopt);
  EXPECT_EQ(session_trace::parse_part(""), std::nullopt);

  EXPECT_EQ(session_trace::part_name(part_e::client_pacing), "client-pacing");
  EXPECT_EQ(session_trace::part_name(part_e::client_log), "client-log");
  EXPECT_EQ(session_trace::part_name(part_e::client_events), "client-events");
  EXPECT_EQ(session_trace::part_file_name(part_e::client_events), "client-events.csv");
  EXPECT_EQ(session_trace::part_file_name(part_e::client_events, 3), "client-events-3.csv");
  EXPECT_EQ(session_trace::part_file_name(part_e::client_pacing), "client-pacing.csv");
  EXPECT_EQ(session_trace::part_file_name(part_e::client_pacing, 2), "client-pacing-2.csv");
  EXPECT_EQ(session_trace::part_file_name(part_e::client_log), "client.log");
  EXPECT_EQ(session_trace::part_file_name(part_e::client_log, 3), "client.log");
}

TEST(SessionTraceNamesTest, OnlyPacingTracesHaveSegments) {
  EXPECT_TRUE(session_trace::is_valid_segment(part_e::client_pacing, 0));
  EXPECT_TRUE(session_trace::is_valid_segment(part_e::client_pacing, session_trace::max_segments - 1));
  EXPECT_FALSE(session_trace::is_valid_segment(part_e::client_pacing, session_trace::max_segments));
  EXPECT_TRUE(session_trace::is_valid_segment(part_e::client_log, 0));
  EXPECT_FALSE(session_trace::is_valid_segment(part_e::client_log, 1));
  EXPECT_TRUE(session_trace::is_valid_segment(part_e::client_events, session_trace::max_segments - 1));
  EXPECT_FALSE(session_trace::is_valid_segment(part_e::client_events, session_trace::max_segments));
}

TEST(SessionTraceNamesTest, SafeNameKeepsOnlyPlainCharacters) {
  EXPECT_EQ(session_trace::safe_name("nr200"), "nr200");
  EXPECT_EQ(session_trace::safe_name("Derek's PC/../x"), "Derek_s_PC____x");
  EXPECT_EQ(session_trace::safe_name(""), "client");
  EXPECT_EQ(session_trace::safe_name("abcdefgh", 4), "abcd");
}

TEST(SessionTraceNamesTest, FolderIsNamedForWhenWhoAndWhich) {
  const auto name = session_trace::folder_name(std::chrono::system_clock::now(), "My PC", "1a2b3c4d-5e6f");
  EXPECT_EQ(name.size(), std::string_view {"20261129-153012-My_PC-1a2b3c4d"}.size()) << name;
  EXPECT_TRUE(name.ends_with("-My_PC-1a2b3c4d")) << name;
  EXPECT_EQ(name[8], '-');
}

TEST(SessionTraceNamesTest, RootIsNextToTheLog) {
  EXPECT_EQ(session_trace::default_root().filename(), "traces");
}

TEST_F(SessionTraceTest, BeginWritesTheSessionsDescription) {
  const auto recording = start();
  ASSERT_TRUE(recording);
  EXPECT_FALSE(recording->id().empty());
  EXPECT_EQ(recording->folder().parent_path(), root);

  const auto description = manifest(recording->folder());
  EXPECT_EQ(description["id"], recording->id());
  EXPECT_EQ(description["client"]["name"], "nr200");
  EXPECT_EQ(description["client"]["uuid"], "uuid-1");
  EXPECT_EQ(description["app"]["name"], "Desktop");
  EXPECT_EQ(description["requested"]["fps"], 120);
  EXPECT_EQ(description["host_version"], "1.2.3");
  EXPECT_TRUE(description["client_requested"]);
  EXPECT_FALSE(description.contains("ended"));
  EXPECT_TRUE(fs::exists(recording->folder() / "host-frames.csv"));
}

TEST_F(SessionTraceTest, BeginFailsWithoutAFolder) {
  // A file where the root should be
  const auto file = root / "file";
  std::ofstream {file} << "x";
  session_trace::start_info_t info;
  EXPECT_EQ(session_trace::begin(file, info, 2), nullptr);
}

TEST_F(SessionTraceTest, WritesFramesAndFinishesOnce) {
  auto recording = start();
  ASSERT_TRUE(recording);
  recording->stream_started({{"codec", "HEVC"}});
  for (int i = 0; i < 130; ++i) {
    recording->add_frame(sent_frame(i));
  }
  recording->finish();
  // Nothing more is written once finished
  recording->add_frame(sent_frame(999));
  recording->finish();

  const auto csv = read(recording->folder() / "host-frames.csv");
  EXPECT_TRUE(csv.starts_with(frame_trace::csv_header()));
  EXPECT_EQ(std::ranges::count(csv, '\n'), 131);

  const auto description = manifest(recording->folder());
  EXPECT_EQ(description["stream"]["codec"], "HEVC");
  EXPECT_EQ(description["host_frames"], 130);
  EXPECT_TRUE(description.contains("ended"));
  EXPECT_TRUE(description.contains("ended_unix_ms"));

  EXPECT_FALSE(read(recording->folder() / "host-latency.log").empty());
}

TEST_F(SessionTraceTest, FinishesWhenTheLastReferenceGoes) {
  auto recording = start();
  ASSERT_TRUE(recording);
  const auto folder = recording->folder();
  recording.reset();
  EXPECT_TRUE(manifest(folder).contains("ended"));
}

TEST_F(SessionTraceTest, CopiesTheLogWhileTheSessionLasts) {
  auto recording = start();
  ASSERT_TRUE(recording);
  BOOST_LOG(info) << "session-trace-test during the session";
  recording->finish();
  BOOST_LOG(info) << "session-trace-test after the session";

  const auto log = read(recording->folder() / "host.log");
  EXPECT_NE(log.find("during the session"), std::string::npos);
  EXPECT_EQ(log.find("after the session"), std::string::npos);
}

TEST_F(SessionTraceTest, StoresTheClientsParts) {
  const auto recording = start();
  ASSERT_TRUE(recording);

  EXPECT_EQ(session_trace::store_upload(recording->id(), "cert-a", part_e::client_pacing, 0, "a,b\n1,2\n", ""), upload_result_e::stored);
  EXPECT_EQ(session_trace::store_upload(recording->id(), "cert-a", part_e::client_log, 0, compress("client log line\n"), "deflate"), upload_result_e::stored);

  EXPECT_EQ(session_trace::store_upload(recording->id(), "cert-a", part_e::client_pacing, 1, "c\n", ""), upload_result_e::stored);

  EXPECT_EQ(read(recording->folder() / "client-pacing.csv"), "a,b\n1,2\n");
  EXPECT_EQ(read(recording->folder() / "client-pacing-1.csv"), "c\n");
  EXPECT_EQ(read(recording->folder() / "client.log"), "client log line\n");

  const auto parts = manifest(recording->folder())["parts"];
  EXPECT_EQ(parts["client-pacing"]["bytes"], 8);
  EXPECT_EQ(parts["client-log"]["file"], "client.log");
  EXPECT_EQ(parts["client-pacing-1"]["file"], "client-pacing-1.csv");
}

TEST_F(SessionTraceTest, StoresTheClientsEventsWithoutCompletingTheTrace) {
  const auto recording = start();
  ASSERT_TRUE(recording);

  EXPECT_EQ(session_trace::store_upload(recording->id(), "cert-a", part_e::client_events, 0, compress("C,mode=1\n"), "deflate"), upload_result_e::stored);
  EXPECT_EQ(session_trace::store_upload(recording->id(), "cert-a", part_e::client_events, 2, "F,1\n", ""), upload_result_e::stored);
  EXPECT_EQ(read(recording->folder() / "client-events.csv"), "C,mode=1\n");
  EXPECT_EQ(read(recording->folder() / "client-events-2.csv"), "F,1\n");

  const auto parts = manifest(recording->folder())["parts"];
  EXPECT_EQ(parts["client-events"]["file"], "client-events.csv");
  EXPECT_EQ(parts["client-events-2"]["file"], "client-events-2.csv");

  // Only the log, the last part, completes it: the log can still come
  EXPECT_EQ(session_trace::store_upload(recording->id(), "cert-a", part_e::client_log, 0, "log\n", ""), upload_result_e::stored);
  EXPECT_EQ(read(recording->folder() / "client.log"), "log\n");
}

TEST_F(SessionTraceTest, AcceptsGzipAndIdentity) {
  const auto recording = start();
  ASSERT_TRUE(recording);
  EXPECT_EQ(session_trace::store_upload(recording->id(), "cert-a", part_e::client_log, 0, compress("zipped", true), "GZIP"), upload_result_e::stored);
  EXPECT_EQ(read(recording->folder() / "client.log"), "zipped");
  EXPECT_EQ(session_trace::store_upload(recording->id(), "cert-a", part_e::client_log, 0, "plain", "identity"), upload_result_e::stored);
  EXPECT_EQ(read(recording->folder() / "client.log"), "plain");
}

TEST_F(SessionTraceTest, RefusesPartsItShouldNotStore) {
  const auto recording = start();
  ASSERT_TRUE(recording);

  EXPECT_EQ(session_trace::store_upload("no-such-trace", "cert-a", part_e::client_log, 0, "x", ""), upload_result_e::unknown_trace);
  EXPECT_EQ(session_trace::store_upload(recording->id(), "cert-b", part_e::client_log, 0, "x", ""), upload_result_e::wrong_client);
  EXPECT_EQ(session_trace::store_upload(recording->id(), "cert-a", part_e::client_log, 0, "not deflated", "deflate"), upload_result_e::bad_encoding);
  EXPECT_EQ(session_trace::store_upload(recording->id(), "cert-a", part_e::client_log, 0, "x", "br"), upload_result_e::bad_encoding);
  EXPECT_FALSE(fs::exists(recording->folder() / "client.log"));
}

TEST_F(SessionTraceTest, RefusesAnyClientWhenTheSessionHasNoCertificate) {
  session_trace::start_info_t info;
  const auto recording = session_trace::begin(root, info, 2);
  ASSERT_TRUE(recording);
  EXPECT_EQ(session_trace::store_upload(recording->id(), "", part_e::client_log, 0, "x", ""), upload_result_e::wrong_client);
}

TEST_F(SessionTraceTest, ClosesAWhileAfterTheSessionEnds) {
  const auto recording = start();
  ASSERT_TRUE(recording);
  recording->finish();

  const auto now = std::chrono::steady_clock::now();
  EXPECT_EQ(session_trace::store_upload(recording->id(), "cert-a", part_e::client_log, 0, "x", "", now + session_trace::upload_window - 1s), upload_result_e::stored);
  EXPECT_EQ(session_trace::store_upload(recording->id(), "cert-a", part_e::client_log, 0, "x", "", now + session_trace::upload_window + 1min), upload_result_e::unknown_trace);
}

TEST(SessionTraceInflateTest, LimitsTheSize) {
  const std::string data(100000, 'a');
  bool too_large = true;
  EXPECT_EQ(session_trace::inflate_stream(compress(data), data.size(), &too_large), data);
  EXPECT_FALSE(too_large);

  EXPECT_EQ(session_trace::inflate_stream(compress(data), 1000, &too_large), std::nullopt);
  EXPECT_TRUE(too_large);

  EXPECT_EQ(session_trace::inflate_stream("junk", 1000, &too_large), std::nullopt);
  EXPECT_FALSE(too_large);

  // Cut short
  const auto whole = compress(data);
  EXPECT_EQ(session_trace::inflate_stream(std::string_view {whole}.substr(0, whole.size() / 2), data.size()), std::nullopt);
}

TEST_F(SessionTraceTest, ListsFindsAndRemovesSessions) {
  fs::create_directories(root / "20260101-000000-a-11111111");
  fs::create_directories(root / "20260102-000000-b-22222222");
  std::ofstream {root / "20260102-000000-b-22222222" / "session.json"} << R"({"id":"b"})";
  std::ofstream {root / "20260102-000000-b-22222222" / "host.log"} << "12345";
  std::ofstream {root / "20260101-000000-a-11111111" / "session.json"} << "not json";
  fs::create_directories(root / "not a session");

  const auto sessions = session_trace::list(root);
  ASSERT_EQ(sessions.size(), 2);
  EXPECT_EQ(sessions[0].name, "20260102-000000-b-22222222");
  EXPECT_EQ(sessions[0].manifest["id"], "b");
  EXPECT_EQ(sessions[0].files, (std::vector<std::string> {"host.log", "session.json"}));
  EXPECT_EQ(sessions[0].bytes, 15);
  EXPECT_TRUE(sessions[1].manifest.is_object());
  EXPECT_TRUE(sessions[1].manifest.empty());

  EXPECT_EQ(session_trace::find(root, "20260101-000000-a-11111111"), root / "20260101-000000-a-11111111");
  EXPECT_EQ(session_trace::find(root, ".."), std::nullopt);
  EXPECT_EQ(session_trace::find(root, "../x"), std::nullopt);
  EXPECT_EQ(session_trace::find(root, "20990101-000000-x-00000000"), std::nullopt);
  EXPECT_EQ(session_trace::find(root, ""), std::nullopt);

  EXPECT_TRUE(session_trace::remove(root, "20260101-000000-a-11111111"));
  EXPECT_FALSE(session_trace::remove(root, "20260101-000000-a-11111111"));
  EXPECT_FALSE(session_trace::remove(root, ".."));
  EXPECT_EQ(session_trace::list(root).size(), 1);
}

TEST_F(SessionTraceTest, PrunesTheOldestBeyondTheCount) {
  for (int day = 1; day <= 5; ++day) {
    fs::create_directories(root / std::format("202601{:02}-000000-a-0000000{}", day, day));
  }
  session_trace::prune(root, 3, 1 << 20);

  const auto sessions = session_trace::list(root);
  ASSERT_EQ(sessions.size(), 3);
  EXPECT_EQ(sessions[0].name, "20260105-000000-a-00000005");
  EXPECT_EQ(sessions[2].name, "20260103-000000-a-00000003");
}

TEST_F(SessionTraceTest, PrunesTheOldestBeyondTheSizeButKeepsTheNewest) {
  for (int day = 1; day <= 3; ++day) {
    const auto folder = root / std::format("202601{:02}-000000-a-0000000{}", day, day);
    fs::create_directories(folder);
    std::ofstream {folder / "data"} << std::string(1000, 'x');
  }
  session_trace::prune(root, 10, 1500);
  ASSERT_EQ(session_trace::list(root).size(), 1);

  // The newest stays even when it alone is too large
  session_trace::prune(root, 10, 10);
  EXPECT_EQ(session_trace::list(root).size(), 1);
}

TEST_F(SessionTraceTest, ZipsTheFolder) {
  const auto folder = root / "20260101-000000-a-11111111";
  fs::create_directories(folder);
  const std::string csv(50000, 'c');
  std::ofstream {folder / "client-pacing.csv", std::ios::binary} << csv;
  std::ofstream {folder / "session.json", std::ios::binary} << "{}";
  std::ofstream {folder / "empty.log", std::ios::binary};

  const auto zip = session_trace::zip_folder(folder);
  ASSERT_TRUE(zip);
  EXPECT_LT(zip->size(), csv.size());
  EXPECT_EQ(unzip(*zip, "client-pacing.csv"), csv);
  EXPECT_EQ(unzip(*zip, "session.json"), "{}");
  EXPECT_EQ(unzip(*zip, "empty.log"), "");

  // End of central directory: three entries
  ASSERT_GE(zip->size(), 22);
  const auto *end = zip->data() + zip->size() - 22;
  EXPECT_EQ(le(end, 4), 0x06054b50u);
  EXPECT_EQ(le(end + 10, 2), 3u);

  EXPECT_EQ(session_trace::zip_folder(root / "missing"), std::nullopt);
}

TEST(SessionTraceStreamTest, DescribesTheStream) {
  stream::config_t config {};
  config.monitor.videoFormat = 1;
  config.monitor.width = 2560;
  config.monitor.height = 1440;
  config.monitor.framerate = 120;
  config.monitor.bitrate = 150000;
  config.monitor.dynamicRange = 1;
  config.monitor.chromaSamplingType = 1;
  config.packetsize = 1392;
  config.fecPercentage = 20;

  const auto description = stream::stream_description(config);
  EXPECT_EQ(description["codec"], "HEVC");
  EXPECT_EQ(description["width"], 2560);
  EXPECT_EQ(description["fps"], 120);
  EXPECT_EQ(description["bitrate_kbps"], 150000);
  EXPECT_EQ(description["bit_depth"], 10);
  EXPECT_EQ(description["chroma"], "4:4:4");
  EXPECT_EQ(description["packet_size"], 1392);
  EXPECT_EQ(description["fec_percent"], 20);

  config.monitor.videoFormat = 9;
  config.monitor.dynamicRange = 0;
  config.monitor.chromaSamplingType = 0;
  const auto other = stream::stream_description(config);
  EXPECT_EQ(other["codec"], "unknown");
  EXPECT_EQ(other["bit_depth"], 8);
  EXPECT_EQ(other["chroma"], "4:2:0");
}

TEST(SessionTraceLaunchTest, IsRequestedWithSessionTrace) {
  SimpleWeb::CaseInsensitiveMultimap args;
  EXPECT_FALSE(nvhttp::session_trace_requested(args));
  args.emplace("sessionTrace", "0");
  EXPECT_FALSE(nvhttp::session_trace_requested(args));
  args.clear();
  args.emplace("sessionTrace", "1");
  EXPECT_TRUE(nvhttp::session_trace_requested(args));
}

TEST(SessionTraceLaunchTest, TracesOnlyWhenAskedOrAlways) {
  session_trace::reset_store();
  const auto latency_log = config::sunshine.latency_log;
  config::sunshine.latency_log = false;

  rtsp_stream::launch_session_t launch_session {};
  launch_session.client_name = "test client";
  launch_session.client_cert = "cert";
  SimpleWeb::CaseInsensitiveMultimap args;

  nvhttp::start_session_trace(args, launch_session, 0, false);
  EXPECT_EQ(launch_session.trace, nullptr);

  boost::property_tree::ptree tree;
  nvhttp::put_session_trace_id(tree, args, launch_session);
  EXPECT_FALSE(tree.get_optional<std::string>("root.sessionTraceId"));

  // Every session is traced, but the client didn't ask, so it isn't told
  config::sunshine.latency_log = true;
  nvhttp::start_session_trace(args, launch_session, 0, true);
  ASSERT_NE(launch_session.trace, nullptr);
  nvhttp::put_session_trace_id(tree, args, launch_session);
  EXPECT_FALSE(tree.get_optional<std::string>("root.sessionTraceId"));
  auto folder = launch_session.trace->folder();
  EXPECT_TRUE(manifest(folder)["resume"]);
  launch_session.trace.reset();
  fs::remove_all(folder);

  config::sunshine.latency_log = false;
  args.emplace("sessionTrace", "1");
  nvhttp::start_session_trace(args, launch_session, 0, false);
  ASSERT_NE(launch_session.trace, nullptr);
  nvhttp::put_session_trace_id(tree, args, launch_session);
  EXPECT_EQ(tree.get<std::string>("root.sessionTraceId"), launch_session.trace->id());
  folder = launch_session.trace->folder();
  EXPECT_EQ(manifest(folder)["client"]["name"], "test client");
  launch_session.trace.reset();
  fs::remove_all(folder);

  config::sunshine.latency_log = latency_log;
  session_trace::reset_store();
}

namespace {
  /**
   * @brief Collects the sessions whose traces are complete, as the callback reports them.
   */
  class completions_t {
  public:
    completions_t() {
      session_trace::set_complete_callback([this](const fs::path &folder, const std::string &id) {
        std::lock_guard lock {mutex};
        calls.emplace_back(folder, id);
        cv.notify_all();
      });
    }

    ~completions_t() {
      session_trace::set_complete_callback({});
      session_trace::set_completion_delay_for_testing(session_trace::upload_window);
    }

    /**
     * @brief Wait for a number of completions.
     *
     * @param count How many.
     * @param timeout How long to wait.
     * @return The completions so far.
     */
    std::vector<std::pair<fs::path, std::string>> wait(std::size_t count, std::chrono::milliseconds timeout = 5s) {
      std::unique_lock lock {mutex};
      cv.wait_for(lock, timeout, [&] {
        return calls.size() >= count;
      });
      return calls;
    }

  private:
    std::mutex mutex;  ///< Guards `calls`.
    std::condition_variable cv;  ///< Signalled with each completion.
    std::vector<std::pair<fs::path, std::string>> calls;  ///< Each completion's folder and ID.
  };
}  // namespace

TEST_F(SessionTraceTest, IsCompleteWhenTheSessionEndsIfTheClientSendsNothing) {
  completions_t completions;
  session_trace::start_info_t info;
  info.client_cert = "cert-a";
  const auto recording = session_trace::begin(root, info, 2);
  ASSERT_TRUE(recording);
  recording->finish();

  const auto calls = completions.wait(1);
  ASSERT_EQ(calls.size(), 1);
  EXPECT_EQ(calls[0].first, recording->folder());
  EXPECT_EQ(calls[0].second, recording->id());
}

TEST_F(SessionTraceTest, IsCompleteOnceTheClientsLogArrives) {
  completions_t completions;
  session_trace::set_completion_delay_for_testing(1h);
  const auto recording = start();
  ASSERT_TRUE(recording);
  recording->finish();
  EXPECT_EQ(session_trace::store_upload(recording->id(), "cert-a", part_e::client_pacing, 0, "a\n", ""), upload_result_e::stored);
  EXPECT_TRUE(completions.wait(1, 100ms).empty());

  EXPECT_EQ(session_trace::store_upload(recording->id(), "cert-a", part_e::client_log, 0, "log", ""), upload_result_e::stored);
  EXPECT_EQ(completions.wait(1).size(), 1);
  // Only once
  EXPECT_EQ(session_trace::store_upload(recording->id(), "cert-a", part_e::client_log, 0, "log", ""), upload_result_e::stored);
  EXPECT_EQ(completions.wait(2, 100ms).size(), 1);
}

TEST_F(SessionTraceTest, WaitsForTheSessionsEndWhenTheClientSendsFirst) {
  // A client can stop the stream and send its parts before the host sees the stream end, while frames are still
  // being logged: the summary and completion wait for the end, so they have every frame
  completions_t completions;
  session_trace::set_completion_delay_for_testing(1h);
  const auto recording = start();
  ASSERT_TRUE(recording);
  for (int i = 0; i < 5; ++i) {
    recording->add_frame(sent_frame(i));
  }
  EXPECT_EQ(session_trace::store_upload(recording->id(), "cert-a", part_e::client_pacing, 0, "frame,host_us\n1,0\n", ""), upload_result_e::stored);
  EXPECT_EQ(session_trace::store_upload(recording->id(), "cert-a", part_e::client_log, 0, "log", ""), upload_result_e::stored);
  EXPECT_FALSE(fs::exists(recording->folder() / "summary.json"));
  EXPECT_TRUE(completions.wait(1, 100ms).empty());

  for (int i = 5; i < 8; ++i) {
    recording->add_frame(sent_frame(i));
  }
  recording->finish();

  // At once, not after the upload window: the client's log already came
  const auto calls = completions.wait(1);
  ASSERT_EQ(calls.size(), 1);
  EXPECT_EQ(calls[0].second, recording->id());
  std::ifstream file {recording->folder() / "summary.json", std::ios::binary};
  ASSERT_TRUE(file);
  EXPECT_EQ(nlohmann::json::parse(file)["host_frames"], 8);
}

TEST_F(SessionTraceTest, IsCompleteAfterTheUploadWindowWithoutTheClientsLog) {
  completions_t completions;
  session_trace::set_completion_delay_for_testing(10ms);
  const auto recording = start();
  ASSERT_TRUE(recording);
  recording->finish();
  const auto calls = completions.wait(1);
  ASSERT_EQ(calls.size(), 1);
  EXPECT_EQ(calls[0].second, recording->id());
}

TEST_F(SessionTraceTest, AttachesWhatAPluginWrote) {
  const auto recording = start();
  ASSERT_TRUE(recording);
  const auto source = root / "plugin-output";
  fs::create_directories(source / "Run_1");
  std::ofstream {source / "Run_1" / "Run_1.report.html", std::ios::binary} << "<p>report</p>";
  std::ofstream {source / "summary.json", std::ios::binary} << "{}";
  std::ofstream {source / "bad name.txt", std::ios::binary} << "skipped";
  std::ofstream {source / ".hidden", std::ios::binary} << "skipped";

  const auto files = session_trace::attach(recording->folder(), "latency-test", source, {{"title", "Latency test"}, {"items", nlohmann::json::array()}});
  EXPECT_EQ(files, (std::vector<std::string> {"Run_1/Run_1.report.html", "summary.json"}));
  EXPECT_EQ(read(recording->folder() / "attachments" / "latency-test" / "Run_1" / "Run_1.report.html"), "<p>report</p>");

  const auto attached = manifest(recording->folder())["attachments"]["latency-test"];
  EXPECT_EQ(attached["title"], "Latency test");
  EXPECT_EQ(attached["files"].size(), 2);

  // Again, replacing what it attached before, after the session has left the store
  session_trace::reset_store();
  fs::remove_all(source / "Run_1");
  EXPECT_EQ(session_trace::attach(recording->folder(), "latency-test", source, "not an object"), std::vector<std::string> {"summary.json"});
  EXPECT_FALSE(fs::exists(recording->folder() / "attachments" / "latency-test" / "Run_1"));
  const auto description = manifest(recording->folder());
  EXPECT_EQ(description["attachments"]["latency-test"]["files"], nlohmann::json::array({"summary.json"}));
  EXPECT_FALSE(description["attachments"]["latency-test"].contains("title"));
  EXPECT_EQ(description["id"], recording->id());

  // Nothing written
  EXPECT_TRUE(session_trace::attach(recording->folder(), "other", root / "missing", nlohmann::json::object()).empty());
  EXPECT_TRUE(manifest(recording->folder())["attachments"].contains("other"));
}

TEST_F(SessionTraceTest, AttachesNoMoreThanTheLimit) {
  const auto recording = start();
  ASSERT_TRUE(recording);
  const auto source = root / "plugin-output";
  fs::create_directories(source);
  for (std::size_t i = 0; i <= session_trace::max_attachment_files; ++i) {
    std::ofstream {source / std::format("f{:03}.txt", i), std::ios::binary} << "x";
  }
  EXPECT_EQ(session_trace::attach(recording->folder(), "many", source, {}).size(), session_trace::max_attachment_files);
}

TEST_F(SessionTraceTest, FindsFilesOnlyInsideTheSession) {
  const auto folder = root / "20260101-000000-a-11111111";
  fs::create_directories(folder / "attachments" / "p");
  std::ofstream {folder / "attachments" / "p" / "report.html"} << "x";
  std::ofstream {folder / "session.json"} << "{}";

  EXPECT_EQ(session_trace::find_file(root, "20260101-000000-a-11111111", "attachments/p/report.html"), folder / "attachments" / "p" / "report.html");
  EXPECT_EQ(session_trace::find_file(root, "20260101-000000-a-11111111", "session.json"), folder / "session.json");
  EXPECT_EQ(session_trace::find_file(root, "20260101-000000-a-11111111", "attachments/p"), std::nullopt);
  EXPECT_EQ(session_trace::find_file(root, "20260101-000000-a-11111111", "../x"), std::nullopt);
  EXPECT_EQ(session_trace::find_file(root, "20260101-000000-a-11111111", "attachments/../session.json"), std::nullopt);
  EXPECT_EQ(session_trace::find_file(root, "20260101-000000-a-11111111", "attachments//p/report.html"), std::nullopt);
  EXPECT_EQ(session_trace::find_file(root, "20260101-000000-a-11111111", "/session.json"), std::nullopt);
  EXPECT_EQ(session_trace::find_file(root, "20260101-000000-a-11111111", "attachments/p/"), std::nullopt);
  EXPECT_EQ(session_trace::find_file(root, "20260101-000000-a-11111111", ""), std::nullopt);
  EXPECT_EQ(session_trace::find_file(root, "20260101-000000-a-11111111", "a\\b"), std::nullopt);
  EXPECT_EQ(session_trace::find_file(root, "..", "session.json"), std::nullopt);
  EXPECT_EQ(session_trace::find_file(root, "20260101-000000-a-11111111", "missing.txt"), std::nullopt);
}

TEST_F(SessionTraceTest, ZipsAndSizesAttachmentsToo) {
  const auto folder = root / "20260101-000000-a-11111111";
  fs::create_directories(folder / "attachments" / "p");
  std::ofstream {folder / "session.json", std::ios::binary} << "{}";
  std::ofstream {folder / "attachments" / "p" / "report.html", std::ios::binary} << "report";

  const auto zip = session_trace::zip_folder(folder);
  ASSERT_TRUE(zip);
  EXPECT_EQ(unzip(*zip, "attachments/p/report.html"), "report");
  EXPECT_EQ(unzip(*zip, "session.json"), "{}");

  const auto sessions = session_trace::list(root);
  ASSERT_EQ(sessions.size(), 1);
  EXPECT_EQ(sessions[0].bytes, 8);
  EXPECT_EQ(sessions[0].files, std::vector<std::string> {"session.json"});
}

TEST_F(SessionTraceTest, CompletesAgainWhenAsked) {
  const auto folder = root / "20260101-000000-a-11111111";
  fs::create_directories(folder);
  std::ofstream {folder / "session.json"} << R"({"id":"ABCD"})";
  fs::create_directories(root / "20260102-000000-b-22222222");

  // Nothing to call yet
  EXPECT_FALSE(session_trace::complete_again(root, "20260101-000000-a-11111111"));

  completions_t completions;
  EXPECT_TRUE(session_trace::complete_again(root, "20260101-000000-a-11111111"));
  EXPECT_TRUE(session_trace::complete_again(root, "20260101-000000-a-11111111"));
  const auto calls = completions.wait(2);
  ASSERT_EQ(calls.size(), 2);
  EXPECT_EQ(calls[0].first, folder);
  EXPECT_EQ(calls[0].second, "ABCD");

  // A session without an ID, or none at all
  EXPECT_FALSE(session_trace::complete_again(root, "20260102-000000-b-22222222"));
  EXPECT_FALSE(session_trace::complete_again(root, ".."));
  EXPECT_FALSE(session_trace::complete_again(root, "20990101-000000-x-00000000"));
}
