/**
 * @file tests/unit/test_process.cpp
 * @brief Test src/process.* functions.
 */
// test includes
#include "../tests_common.h"

// standard includes
#include <algorithm>
#include <chrono>
#include <filesystem>
#include <format>
#include <fstream>
#include <future>
#include <memory>
#include <string>
#include <thread>
#include <vector>

// lib includes
#include <boost/algorithm/string/trim.hpp>

// local includes
#include <src/config.h>
#include <src/process.h>

namespace fs = std::filesystem;

class ProcessPNGTest: public BaseTest {
protected:
  void SetUp() override {
    BaseTest::SetUp();
    // Create test directory
    test_dir = fs::temp_directory_path() / "sunshine_process_png_test";  // NOSONAR(cpp:S5443): safe for tests
    fs::create_directories(test_dir);
  }

  void TearDown() override {
    // Clean up test directory
    if (fs::exists(test_dir)) {
      fs::remove_all(test_dir);
    }
    BaseTest::TearDown();
  }

  // Helper function to create a file with specific content
  void createTestFile(const fs::path &path, const std::vector<unsigned char> &content) const {
    std::ofstream file(path, std::ios::binary);
    file.write(reinterpret_cast<const char *>(content.data()), content.size());
    file.close();
  }

  fs::path test_dir;
};

// Tests for check_valid_png function
TEST_F(ProcessPNGTest, CheckValidPNG_ValidSignature) {
  // Valid PNG signature
  const std::vector<unsigned char> valid_png_data = {
    0x89,
    0x50,
    0x4E,
    0x47,
    0x0D,
    0x0A,
    0x1A,
    0x0A,  // PNG signature
    // Add some dummy data to make it more realistic
    0x00,
    0x00,
    0x00,
    0x0D,
    0x49,
    0x48,
    0x44,
    0x52
  };

  const fs::path test_file = test_dir / "valid.png";
  createTestFile(test_file, valid_png_data);

  EXPECT_TRUE(proc::check_valid_png(test_file));
}

TEST_F(ProcessPNGTest, CheckValidPNG_WrongSignature) {
  // Invalid PNG signature (wrong magic bytes)
  const std::vector<unsigned char> invalid_png_data = {
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00
  };

  const fs::path test_file = test_dir / "invalid.png";
  createTestFile(test_file, invalid_png_data);

  EXPECT_FALSE(proc::check_valid_png(test_file));
}

TEST_F(ProcessPNGTest, CheckValidPNG_TooShort) {
  // File too short (less than 8 bytes)
  const std::vector<unsigned char> short_data = {
    0x89,
    0x50,
    0x4E,
    0x47
  };

  const fs::path test_file = test_dir / "short.png";
  createTestFile(test_file, short_data);

  EXPECT_FALSE(proc::check_valid_png(test_file));
}

TEST_F(ProcessPNGTest, CheckValidPNG_EmptyFile) {
  // Empty file
  const std::vector<unsigned char> empty_data = {};

  const fs::path test_file = test_dir / "empty.png";
  createTestFile(test_file, empty_data);

  EXPECT_FALSE(proc::check_valid_png(test_file));
}

TEST_F(ProcessPNGTest, CheckValidPNG_NonExistentFile) {
  // File doesn't exist
  const fs::path test_file = test_dir / "nonexistent.png";

  EXPECT_FALSE(proc::check_valid_png(test_file));
}

TEST_F(ProcessPNGTest, CheckValidPNG_RealFile) {
  // Test with the actual sunshine.png from the project root

  // Only run this test if the file exists
  if (const fs::path sunshine_png = fs::path(SUNSHINE_SOURCE_DIR) / "sunshine.png"; fs::exists(sunshine_png)) {
    EXPECT_TRUE(proc::check_valid_png(sunshine_png));
  } else {
    GTEST_SKIP() << "sunshine.png not found in project root";
  }
}

TEST_F(ProcessPNGTest, CheckValidPNG_JPEGFile) {
  // JPEG signature (not PNG)
  const std::vector<unsigned char> jpeg_data = {
    0xFF,
    0xD8,
    0xFF,
    0xE0,
    0x00,
    0x10,
    0x4A,
    0x46
  };

  const fs::path test_file = test_dir / "fake.png";
  createTestFile(test_file, jpeg_data);

  EXPECT_FALSE(proc::check_valid_png(test_file));
}

TEST_F(ProcessPNGTest, CheckValidPNG_PartialSignature) {
  // Partial PNG signature (first 4 bytes correct, rest wrong)
  const std::vector<unsigned char> partial_png_data = {
    0x89,
    0x50,
    0x4E,
    0x47,
    0x00,
    0x00,
    0x00,
    0x00
  };

  const fs::path test_file = test_dir / "partial.png";
  createTestFile(test_file, partial_png_data);

  EXPECT_FALSE(proc::check_valid_png(test_file));
}

// Tests for validate_app_image_path function
TEST_F(ProcessPNGTest, ValidateAppImagePath_EmptyPath) {
  // Empty path should return default
  const std::string result = proc::validate_app_image_path("");
  EXPECT_EQ(result, DEFAULT_APP_IMAGE_PATH);
}

TEST_F(ProcessPNGTest, ValidateAppImagePath_NonPNGExtension) {
  // Non-PNG extension should return default
  const std::string result = proc::validate_app_image_path("image.jpg");
  EXPECT_EQ(result, DEFAULT_APP_IMAGE_PATH);
}

TEST_F(ProcessPNGTest, ValidateAppImagePath_CaseInsensitiveExtension) {
  // Test that .PNG (uppercase) is recognized
  // Create a valid PNG file
  const std::vector<unsigned char> valid_png_data = {
    0x89,
    0x50,
    0x4E,
    0x47,
    0x0D,
    0x0A,
    0x1A,
    0x0A,
    0x00,
    0x00,
    0x00,
    0x0D,
    0x49,
    0x48,
    0x44,
    0x52
  };

  const fs::path test_file = test_dir / "test.PNG";
  createTestFile(test_file, valid_png_data);

  const std::string result = proc::validate_app_image_path(test_file.string());
  // Should accept uppercase .PNG extension
  EXPECT_NE(result, DEFAULT_APP_IMAGE_PATH);
}

TEST_F(ProcessPNGTest, ValidateAppImagePath_NonExistentFile) {
  // Non-existent PNG file should return default
  const std::string result = proc::validate_app_image_path("/nonexistent/path/image.png");
  EXPECT_EQ(result, DEFAULT_APP_IMAGE_PATH);
}

TEST_F(ProcessPNGTest, ValidateAppImagePath_InvalidPNGSignature) {
  // File with .png extension but invalid signature should return default
  const std::vector<unsigned char> invalid_data = {
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00
  };

  const fs::path test_file = test_dir / "invalid.png";
  createTestFile(test_file, invalid_data);

  const std::string result = proc::validate_app_image_path(test_file.string());
  EXPECT_EQ(result, DEFAULT_APP_IMAGE_PATH);
}

TEST_F(ProcessPNGTest, ValidateAppImagePath_ValidPNG) {
  // Valid PNG file should return the path
  const std::vector<unsigned char> valid_png_data = {
    0x89,
    0x50,
    0x4E,
    0x47,
    0x0D,
    0x0A,
    0x1A,
    0x0A,
    0x00,
    0x00,
    0x00,
    0x0D,
    0x49,
    0x48,
    0x44,
    0x52
  };

  const fs::path test_file = test_dir / "valid.png";
  createTestFile(test_file, valid_png_data);

  const std::string result = proc::validate_app_image_path(test_file.string());
  EXPECT_EQ(result, test_file.string());
}

TEST_F(ProcessPNGTest, ValidateAppImagePath_OldSteamDefault) {
  // Test the special case for old steam image path
  const std::string result = proc::validate_app_image_path("./assets/steam.png");
  EXPECT_EQ(result, SUNSHINE_ASSETS_DIR "/steam.png");
}

namespace {
#ifdef _WIN32
  /**
   * @brief Build a command that prints a line to the app's output.
   *
   * @param text The line to print.
   * @return The command line.
   */
  std::string echo_cmd(std::string_view text) {
    return std::format("cmd /c echo {}", text);
  }

  constexpr auto FAIL_CMD = "cmd /c exit 1";  ///< A command that exits with code 1.
  constexpr auto HANG_CMD = "powershell -NoProfile -NonInteractive -Command Start-Sleep 30";  ///< A command that runs for half a minute, printing nothing.

  /**
   * @brief Build a command that creates a file.
   *
   * @param file The file to create.
   * @return The command line.
   */
  std::string touch_cmd(const fs::path &file) {
    return std::format("cmd /c echo flag> \"{}\"", file.string());
  }

  /**
   * @brief Build a command that waits up to 10 seconds for a file, then prints whether it appeared.
   *
   * @param file The file to wait for.
   * @return The command line, which prints `saw-flag` or `no-flag`.
   */
  std::string wait_for_cmd(const fs::path &file) {
    return std::format(
      "powershell.exe -NoProfile -NonInteractive -Command \"$d = (Get-Date).AddSeconds(10); "
      "while (-not (Test-Path '{0}') -and (Get-Date) -lt $d) {{ Start-Sleep -Milliseconds 50 }}; "
      "if (Test-Path '{0}') {{ 'saw-flag' }} else {{ 'no-flag' }}\"",
      file.string()
    );
  }
  constexpr auto SHORT_APP_CMD = "cmd /c ping -n 3 127.0.0.1 >nul";  ///< An app that ends by itself after two seconds.
  constexpr auto ECHO_CLIENT_CMD = "cmd /c echo client=%SUNSHINE_CLIENT_NAME%";  ///< Prints the client name variable.
  constexpr auto ECHO_EXTRA_CMD = "cmd /c echo extra=%SUNSHINE_TEST_EXTRA%";  ///< Prints a variable set on the command only.
  constexpr auto ECHO_FPS_LIMIT_CMD = "cmd /c if defined SUNSHINE_CLIENT_FPS_LIMIT_X1000 (echo limit=%SUNSHINE_CLIENT_FPS_LIMIT_X1000%) else (echo no limit)";  ///< Prints the frame rate limit variable, or that there is none.
#else
  /**
   * @brief Build a command that prints a line to the app's output.
   *
   * @param text The line to print.
   * @return The command line.
   */
  std::string echo_cmd(std::string_view text) {
    return std::format("sh -c \"echo {}\"", text);
  }

  constexpr auto FAIL_CMD = "sh -c \"exit 1\"";  ///< A command that exits with code 1.
  constexpr auto HANG_CMD = "sleep 30";  ///< A command that runs for half a minute.

  /**
   * @brief Build a command that creates a file.
   *
   * @param file The file to create.
   * @return The command line.
   */
  std::string touch_cmd(const fs::path &file) {
    return std::format("sh -c \"touch '{}'\"", file.string());
  }

  /**
   * @brief Build a command that waits up to 10 seconds for a file, then prints whether it appeared.
   *
   * @param file The file to wait for.
   * @return The command line, which prints `saw-flag` or `no-flag`.
   */
  std::string wait_for_cmd(const fs::path &file) {
    return std::format(
      "sh -c \"i=0; while [ ! -f '{0}' ] && [ $i -lt 200 ]; do sleep 0.05; i=$((i+1)); done; "
      "if [ -f '{0}' ]; then echo saw-flag; else echo no-flag; fi\"",
      file.string()
    );
  }
  constexpr auto SHORT_APP_CMD = "sleep 2";  ///< An app that ends by itself after two seconds.
  constexpr auto ECHO_CLIENT_CMD = "sh -c \"echo client=$SUNSHINE_CLIENT_NAME\"";  ///< Prints the client name variable.
  constexpr auto ECHO_EXTRA_CMD = "sh -c \"echo extra=$SUNSHINE_TEST_EXTRA\"";  ///< Prints a variable set on the command only.
  constexpr auto ECHO_FPS_LIMIT_CMD = "sh -c \"env | grep -q ^SUNSHINE_CLIENT_FPS_LIMIT_X1000= && echo limit=$SUNSHINE_CLIENT_FPS_LIMIT_X1000 || echo no limit\"";  ///< Prints the frame rate limit variable, or that there is none.
#endif

  /**
   * @brief Build a connect prep command.
   *
   * @param do_cmd Command run when a client resumes.
   * @param undo_cmd Command run when the last client leaves.
   * @return The prep command.
   */
  proc::cmd_t connect_cmd(std::string do_cmd, std::string undo_cmd) {
    return proc::cmd_t {std::move(do_cmd), std::move(undo_cmd), false, proc::cmd_t::type_e::connect};
  }

  /**
   * @brief Build an app prep command that may run alongside the others.
   *
   * @param do_cmd Command run when the app starts.
   * @param undo_cmd Command run when it stops.
   * @return The prep command.
   */
  proc::cmd_t parallel_cmd(std::string do_cmd, std::string undo_cmd) {
    proc::cmd_t cmd {std::move(do_cmd), std::move(undo_cmd), false};
    cmd.parallel = true;
    return cmd;
  }

  /**
   * @brief Give a prep command a time limit, as plugins' commands have, shorter than theirs but long enough for a
   *        quick command on a busy machine.
   *
   * @param cmd The prep command.
   * @return The command, whose Do and Undo commands may each run for 3 seconds.
   */
  proc::cmd_t timed(proc::cmd_t cmd) {
    cmd.timeout = std::chrono::seconds {3};
    return cmd;
  }

  /**
   * @brief Sort lines whose order depends on which command finishes first.
   *
   * @param lines The lines.
   * @return The lines, sorted.
   */
  std::vector<std::string> sorted(std::vector<std::string> lines) {
    std::ranges::sort(lines);
    return lines;
  }

  /**
   * @brief Build a launch session for a named client.
   *
   * @param client_name The client's name.
   * @return The launch session.
   */
  std::shared_ptr<rtsp_stream::launch_session_t> make_session(const std::string &client_name) {
    auto session = std::make_shared<rtsp_stream::launch_session_t>();
    session->client_name = client_name;
    session->width = 1920;
    session->height = 1080;
    session->fps = 60;
    return session;
  }
}  // namespace

/**
 * @brief Runs a desktop app whose prep commands print to an output file.
 */
class ProcessConnectCmdTest: public BaseTest {
protected:
  void SetUp() override {
    BaseTest::SetUp();
    output_file = fs::temp_directory_path() / "sunshine_process_connect_test.log";  // NOSONAR(cpp:S5443): safe for tests
    fs::remove(output_file);
  }

  void TearDown() override {
    if (process) {
      process->terminate();
    }
    fs::remove(output_file);
    BaseTest::TearDown();
  }

  /**
   * @brief Launch a desktop app with the given prep commands.
   *
   * @param prep_cmds Commands run on app start/stop.
   * @param connect_cmds Commands run on client resume/leave.
   */
  void launch(std::vector<proc::cmd_t> prep_cmds, std::vector<proc::cmd_t> connect_cmds) {
    ASSERT_EQ(0, try_launch(std::move(prep_cmds), std::move(connect_cmds)));
  }

  /**
   * @brief Launch a desktop app with the given prep commands, which may fail.
   *
   * @param prep_cmds Commands run on app start/stop.
   * @param connect_cmds Commands run on client resume/leave.
   * @param app_cmd Command line of the app, or empty for a desktop app.
   * @return What proc_t::execute() returned.
   */
  int try_launch(std::vector<proc::cmd_t> prep_cmds, std::vector<proc::cmd_t> connect_cmds = {}, const std::string &app_cmd = {}) {
    proc::ctx_t ctx {};
    ctx.name = "Desktop";
    ctx.id = "1";
    ctx.cmd = app_cmd;
    ctx.output = output_file.string();
    ctx.prep_cmds = std::move(prep_cmds);
    ctx.connect_cmds = std::move(connect_cmds);
    ctx.exit_timeout = std::chrono::seconds {1};

    std::vector<proc::ctx_t> apps;
    apps.emplace_back(std::move(ctx));
    process = std::make_unique<proc::proc_t>(boost::this_process::environment(), std::move(apps));
    return process->execute(1, make_session("launcher"));
  }

  /**
   * @brief Read what the commands printed since the last call.
   *
   * The file stays open for the app's commands, so it is read from where the last call stopped
   * rather than truncated.
   *
   * @return One entry per printed line.
   */
  std::vector<std::string> take_output() {
    std::vector<std::string> lines;
    std::ifstream file(output_file, std::ios::binary);
    file.seekg(read_offset);
    for (std::string line; std::getline(file, line);) {
      boost::trim_right(line);
      if (!line.empty()) {
        lines.push_back(line);
      }
    }
    file.clear();
    file.seekg(0, std::ios::end);
    if (const auto end = file.tellg(); end >= 0) {
      read_offset = end;
    }
    return lines;
  }

  fs::path output_file;  ///< Where the app's commands print.
  std::streamoff read_offset {};  ///< How much of the output take_output() has returned.
  std::unique_ptr<proc::proc_t> process;  ///< The process manager under test.
};

TEST_F(ProcessConnectCmdTest, FindsAnAppByItsId) {
  launch({}, {});
  ASSERT_TRUE(process->find_app("1"));
  EXPECT_EQ(process->find_app("1")->name, "Desktop");
  EXPECT_FALSE(process->find_app("2"));
  EXPECT_FALSE(process->find_app(""));
}

TEST_F(ProcessConnectCmdTest, ConnectCommandsRunOnlyOnResumeAndLeave) {
  launch(
    {proc::cmd_t {echo_cmd("app-do"), echo_cmd("app-undo"), false}},
    {connect_cmd(echo_cmd("connect-do-1"), echo_cmd("connect-undo-1")), connect_cmd(echo_cmd("connect-do-2"), echo_cmd("connect-undo-2"))}
  );
  EXPECT_EQ(take_output(), (std::vector<std::string> {"app-do"}));

  process->disconnect();
  EXPECT_EQ(take_output(), (std::vector<std::string> {"connect-undo-2", "connect-undo-1"}));

  // No client is streaming any more, so another leave has nothing to undo
  process->disconnect();
  EXPECT_TRUE(take_output().empty());

  process->connect(*make_session("resumer"));
  EXPECT_EQ(take_output(), (std::vector<std::string> {"connect-do-1", "connect-do-2"}));

  // The Do commands are already in effect
  process->connect(*make_session("resumer"));
  EXPECT_TRUE(take_output().empty());

  process->terminate();
  EXPECT_EQ(take_output(), (std::vector<std::string> {"app-undo"}));
}

TEST_F(ProcessConnectCmdTest, ParallelCommandsRunAlongsideTheOthers) {
  const auto flag = fs::temp_directory_path() / "sunshine_process_parallel_flag";  // NOSONAR(cpp:S5443): safe for tests
  fs::remove(flag);

  // The first command only sees the flag if it's still running when the second, in turn, creates it
  launch({parallel_cmd(wait_for_cmd(flag), echo_cmd("wait-undo")), proc::cmd_t {touch_cmd(flag), echo_cmd("touch-undo"), false}}, {});
  EXPECT_EQ(take_output(), (std::vector<std::string> {"saw-flag"}));

  process->terminate();
  EXPECT_EQ(sorted(take_output()), (std::vector<std::string> {"touch-undo", "wait-undo"}));
  fs::remove(flag);
}

TEST_F(ProcessConnectCmdTest, CommandsInTurnUndoInReverseOrderAlongsideParallelOnes) {
  launch(
    {proc::cmd_t {echo_cmd("first-do"), echo_cmd("first-undo"), false},
     parallel_cmd("", echo_cmd("parallel-undo")),
     proc::cmd_t {echo_cmd("second-do"), echo_cmd("second-undo"), false}},
    {}
  );
  EXPECT_EQ(take_output(), (std::vector<std::string> {"first-do", "second-do"}));

  process->terminate();
  auto undo = take_output();
  EXPECT_EQ(std::erase(undo, "parallel-undo"), 1);
  EXPECT_EQ(undo, (std::vector<std::string> {"second-undo", "first-undo"}));
}

TEST_F(ProcessConnectCmdTest, FailedParallelCommandStopsTheLaunchAndUndoesTheOthers) {
  EXPECT_EQ(-1, try_launch({parallel_cmd(FAIL_CMD, echo_cmd("failed-undo")), proc::cmd_t {echo_cmd("other-do"), echo_cmd("other-undo"), false}}));
  EXPECT_EQ(take_output(), (std::vector<std::string> {"other-do", "other-undo"}));
}

TEST_F(ProcessConnectCmdTest, FailedCommandInTurnStopsTheRestButParallelOnesFinishAndUndo) {
  EXPECT_EQ(-1, try_launch({parallel_cmd(echo_cmd("parallel-do"), echo_cmd("parallel-undo")), proc::cmd_t {FAIL_CMD, echo_cmd("failed-undo"), false}, proc::cmd_t {echo_cmd("later-do"), echo_cmd("later-undo"), false}}));
  EXPECT_EQ(take_output(), (std::vector<std::string> {"parallel-do", "parallel-undo"}));
}

TEST_F(ProcessConnectCmdTest, CommandThatRunsPastItsTimeLimitIsEndedAndTheLaunchGoesOn) {
  const auto start = std::chrono::steady_clock::now();
  launch(
    {timed(proc::cmd_t {HANG_CMD, echo_cmd("hung-undo"), false}),
     timed(parallel_cmd(HANG_CMD, echo_cmd("parallel-hung-undo"))),
     proc::cmd_t {echo_cmd("later-do"), echo_cmd("later-undo"), false}},
    {}
  );
  EXPECT_LT(std::chrono::steady_clock::now() - start, std::chrono::seconds {10});
  EXPECT_EQ(take_output(), (std::vector<std::string> {"later-do"}));

  // It counts as having run, so its Undo command still runs
  process->terminate();
  auto undo = take_output();
  EXPECT_EQ(std::erase(undo, "parallel-hung-undo"), 1);
  EXPECT_EQ(undo, (std::vector<std::string> {"later-undo", "hung-undo"}));
}

TEST_F(ProcessConnectCmdTest, ConnectCommandThatRunsPastItsTimeLimitDoesNotSkipTheRest) {
  launch({}, {timed(connect_cmd(HANG_CMD, echo_cmd("hung-undo"))), connect_cmd(echo_cmd("connect-do-2"), echo_cmd("connect-undo-2"))});
  process->disconnect();
  take_output();

  process->connect(*make_session("resumer"));
  EXPECT_EQ(take_output(), (std::vector<std::string> {"connect-do-2"}));

  process->disconnect();
  EXPECT_EQ(take_output(), (std::vector<std::string> {"connect-undo-2", "hung-undo"}));
}

TEST_F(ProcessConnectCmdTest, LeaveAfterQuitRunsNoUndo) {
  launch({}, {connect_cmd(echo_cmd("connect-do"), echo_cmd("connect-undo"))});

  process->drop_connection();
  process->disconnect();
  EXPECT_TRUE(take_output().empty());
}

TEST_F(ProcessConnectCmdTest, AnAppThatEndedIsCleanedUpAfterItsClientsLeft) {
  ASSERT_EQ(0, try_launch({proc::cmd_t {echo_cmd("app-do"), echo_cmd("app-undo"), false}}, {}, SHORT_APP_CMD));
  EXPECT_EQ(process->running(), 1);
  EXPECT_FALSE(process->ended());

  const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds {30};
  while (!process->ended() && std::chrono::steady_clock::now() < deadline) {
    std::this_thread::sleep_for(std::chrono::milliseconds {50});
  }
  ASSERT_TRUE(process->ended());
  EXPECT_EQ(take_output(), (std::vector<std::string> {"app-do"}));

  // However many threads notice, the Undo commands run once
  std::vector<std::future<int>> callers;
  for (int i = 0; i < 4; ++i) {
    callers.push_back(std::async(std::launch::async, [this] {
      return process->running();
    }));
  }
  for (auto &caller : callers) {
    EXPECT_EQ(caller.get(), 0);
  }
  process->wait_for_cleanup();
  EXPECT_TRUE(process->ended());
  EXPECT_EQ(take_output(), (std::vector<std::string> {"app-undo"}));
}

TEST_F(ProcessConnectCmdTest, FailedConnectSkipsTheRestAndUndoesWhatRan) {
  launch(
    {},
    {connect_cmd(echo_cmd("connect-do-1"), echo_cmd("connect-undo-1")),
     connect_cmd(FAIL_CMD, echo_cmd("connect-undo-2")),
     connect_cmd(echo_cmd("connect-do-3"), echo_cmd("connect-undo-3"))}
  );
  process->disconnect();
  take_output();

  process->connect(*make_session("resumer"));
  EXPECT_EQ(take_output(), (std::vector<std::string> {"connect-do-1"}));

  process->disconnect();
  EXPECT_EQ(take_output(), (std::vector<std::string> {"connect-undo-1"}));
}

TEST_F(ProcessConnectCmdTest, EmptyCommandsAreSkipped) {
  launch({}, {connect_cmd("", echo_cmd("connect-undo")), connect_cmd(echo_cmd("connect-do"), "")});

  process->disconnect();
  EXPECT_EQ(take_output(), (std::vector<std::string> {"connect-undo"}));

  process->connect(*make_session("resumer"));
  EXPECT_EQ(take_output(), (std::vector<std::string> {"connect-do"}));
}

TEST_F(ProcessConnectCmdTest, ResumeSeesTheResumingClient) {
  launch({}, {connect_cmd(ECHO_CLIENT_CMD, ECHO_CLIENT_CMD)});

  process->disconnect();
  EXPECT_EQ(take_output(), (std::vector<std::string> {"client=launcher"}));

  process->connect(*make_session("resumer"));
  EXPECT_EQ(take_output(), (std::vector<std::string> {"client=resumer"}));
}

TEST_F(ProcessConnectCmdTest, CommandsSeeTheFrameRateLimitOnlyWhenTheClientSentOne) {
  launch({}, {connect_cmd(ECHO_FPS_LIMIT_CMD, "")});
  process->disconnect();

  auto session = make_session("resumer");
  session->fps_limit_x1000 = 97000;
  process->connect(*session);
  EXPECT_EQ(take_output(), (std::vector<std::string> {"limit=97000"}));
  process->disconnect();

  // The next client's launch doesn't keep the limit of the one before it
  process->connect(*make_session("resumer"));
  EXPECT_EQ(take_output(), (std::vector<std::string> {"no limit"}));
}

TEST_F(ProcessConnectCmdTest, CommandsSeeTheirOwnVariables) {
  auto cmd = connect_cmd(ECHO_EXTRA_CMD, ECHO_EXTRA_CMD);
  cmd.env = {{"SUNSHINE_TEST_EXTRA", "plugin"}};
  launch({}, {std::move(cmd)});

  process->disconnect();
  EXPECT_EQ(take_output(), (std::vector<std::string> {"extra=plugin"}));

  process->connect(*make_session("resumer"));
  EXPECT_EQ(take_output(), (std::vector<std::string> {"extra=plugin"}));
}

TEST_F(ProcessConnectCmdTest, CommandThatCannotStartCountsAsFailed) {
  launch({}, {connect_cmd("sunshine-test-command-that-does-not-exist", ""), connect_cmd(echo_cmd("connect-do-2"), "")});
  process->disconnect();

  process->connect(*make_session("resumer"));
  EXPECT_TRUE(take_output().empty());
}

TEST(PrepCmdTypeTest, ParsesType) {
  EXPECT_EQ(proc::cmd_t::type_e::connect, proc::cmd_t::parse_type("connect"));
  EXPECT_EQ(proc::cmd_t::type_e::app, proc::cmd_t::parse_type("app"));
  EXPECT_EQ(proc::cmd_t::type_e::app, proc::cmd_t::parse_type(""));
  EXPECT_EQ(proc::cmd_t::type_e::app, proc::cmd_t::parse_type("unknown"));
}

/**
 * @brief Applies configuration text and restores the global configuration afterwards.
 */
class GlobalPrepCmdConfigTest: public BaseTest {
protected:
  void SetUp() override {
    BaseTest::SetUp();
    // Applying configuration needs an apps file to exist
    config::stream.file_apps = SUNSHINE_SOURCE_DIR "/tests/unit/test_process.cpp";
    config::sunshine.prep_cmds.clear();
  }

  void TearDown() override {
    config::video = original_video;
    config::audio = original_audio;
    config::stream = original_stream;
    config::nvhttp = original_nvhttp;
    config::input = original_input;
    config::sunshine = original_sunshine;
    config::modified_config_settings = original_modified_config_settings;
    BaseTest::TearDown();
  }

  config::video_t original_video {config::video};  ///< Video configuration restored after the test.
  config::audio_t original_audio {config::audio};  ///< Audio configuration restored after the test.
  config::stream_t original_stream {config::stream};  ///< Stream configuration restored after the test.
  config::nvhttp_t original_nvhttp {config::nvhttp};  ///< HTTP configuration restored after the test.
  config::input_t original_input {config::input};  ///< Input configuration restored after the test.
  config::sunshine_t original_sunshine {config::sunshine};  ///< Core configuration restored after the test.
  decltype(config::modified_config_settings) original_modified_config_settings {config::modified_config_settings};  ///< Modified settings restored after the test.
};

TEST_F(GlobalPrepCmdConfigTest, ReadsType) {
  config::apply_config_for_test(R"(global_prep_cmd = [{"do":"a","undo":"b"},{"do":"c","undo":"d","elevated":true,"type":"connect"}])");

  const auto &parsed = config::sunshine.prep_cmds;
  ASSERT_EQ(2U, parsed.size());
  EXPECT_EQ(proc::cmd_t::type_e::app, parsed[0].type);
  EXPECT_EQ("c", parsed[1].do_cmd);
  EXPECT_TRUE(parsed[1].elevated);
  EXPECT_EQ(proc::cmd_t::type_e::connect, parsed[1].type);
}

TEST(PrepCmdTypeTest, ParseSplitsAppAndConnectCommands) {
  const auto saved = config::sunshine.prep_cmds;
  config::sunshine.prep_cmds.clear();
  config::sunshine.prep_cmds.emplace_back("global-app-do", "global-app-undo", false);
  config::sunshine.prep_cmds.emplace_back("global-connect-do", "global-connect-undo", true, proc::cmd_t::type_e::connect);

  const auto apps_file = fs::temp_directory_path() / "sunshine_process_prep_type_apps.json";  // NOSONAR(cpp:S5443): safe for tests
  {
    std::ofstream file(apps_file);
    file << R"({
      "env": {},
      "apps": [
        {
          "name": "With global",
          "prep-cmd": [
            {"do": "app-do", "undo": "app-undo"},
            {"do": "connect-do", "undo": "connect-undo", "type": "connect", "elevated": true}
          ]
        },
        {
          "name": "Without global",
          "exclude-global-prep-cmd": true,
          "prep-cmd": [{"do": "connect-do", "type": "connect"}]
        }
      ]
    })";
  }

  auto parsed = proc::parse(apps_file.string());
  fs::remove(apps_file);
  config::sunshine.prep_cmds = saved;

  ASSERT_TRUE(parsed);
  auto &apps = parsed->get_apps();
  ASSERT_EQ(2U, apps.size());

  ASSERT_EQ(2U, apps[0].prep_cmds.size());
  EXPECT_EQ("global-app-do", apps[0].prep_cmds[0].do_cmd);
  EXPECT_EQ("app-do", apps[0].prep_cmds[1].do_cmd);
  ASSERT_EQ(2U, apps[0].connect_cmds.size());
  EXPECT_EQ("global-connect-do", apps[0].connect_cmds[0].do_cmd);
  EXPECT_TRUE(apps[0].connect_cmds[0].elevated);
  EXPECT_EQ("connect-do", apps[0].connect_cmds[1].do_cmd);
  EXPECT_EQ("connect-undo", apps[0].connect_cmds[1].undo_cmd);
  EXPECT_TRUE(apps[0].connect_cmds[1].elevated);

  EXPECT_TRUE(apps[1].prep_cmds.empty());
  ASSERT_EQ(1U, apps[1].connect_cmds.size());
  EXPECT_EQ("", apps[1].connect_cmds[0].undo_cmd);
  EXPECT_EQ(proc::cmd_t::type_e::connect, apps[1].connect_cmds[0].type);
}

class RunCmdAndWaitTest: public BaseTest {
protected:
  void SetUp() override {
    BaseTest::SetUp();
    runs_file = fs::temp_directory_path() / "sunshine_process_run_cmd_test.log";  // NOSONAR(cpp:S5443): safe for tests
    fs::remove(runs_file);
  }

  void TearDown() override {
    fs::remove(runs_file);
    BaseTest::TearDown();
  }

  /**
   * @brief A command that records each run in `runs_file`, then exits with a code.
   *
   * @param code Exit code.
   * @return The command line.
   */
  std::string counting_cmd(long long code) const {
#ifdef _WIN32
    return std::format("cmd /c echo run>>{}& exit /b {}", runs_file.string(), code);
#else
    return std::format("sh -c \"echo run >> '{}'; exit {}\"", runs_file.string(), code);
#endif
  }

  /**
   * @brief Count the runs recorded in `runs_file`.
   *
   * @return Number of runs.
   */
  int runs() const {
    std::ifstream in(runs_file);
    int count = 0;
    for (std::string line; std::getline(in, line);) {
      ++count;
    }
    return count;
  }

  /**
   * @brief Run a command with run_cmd_and_wait().
   *
   * @param cmd The command line.
   * @param ec Set when it couldn't run.
   * @param timeout How long it may run, or zero for no limit.
   * @return Its exit code.
   */
  static int run(const std::string &cmd, std::error_code &ec, std::chrono::milliseconds timeout = std::chrono::milliseconds::zero()) {
    boost::filesystem::path working_dir = boost::filesystem::temp_directory_path();
    const boost::process::v1::environment env = boost::this_process::environment();
    return proc::run_cmd_and_wait(false, cmd, working_dir, env, nullptr, ec, timeout);
  }

  fs::path runs_file;  ///< File each run of the counting command appends a line to.
};

TEST_F(RunCmdAndWaitTest, ReturnsTheExitCodeAfterOneRun) {
  std::error_code ec;
  EXPECT_EQ(3, run(counting_cmd(3), ec));
  EXPECT_FALSE(ec);
  EXPECT_EQ(1, runs());
}

TEST_F(RunCmdAndWaitTest, ReturnsTheExitCodeOfACommandThatFinishesInTime) {
  std::error_code ec;
  EXPECT_EQ(4, run(counting_cmd(4), ec, std::chrono::seconds {30}));
  EXPECT_FALSE(ec);
  EXPECT_EQ(1, runs());
}

TEST_F(RunCmdAndWaitTest, EndsACommandThatRunsPastItsTimeLimit) {
#ifdef _WIN32
  const std::string slow = "powershell -NoProfile -NonInteractive -Command Start-Sleep 30";
#else
  const std::string slow = "sleep 30";
#endif
  std::error_code ec;
  const auto start = std::chrono::steady_clock::now();
  EXPECT_EQ(-1, run(slow, ec, std::chrono::milliseconds {500}));
  EXPECT_EQ(std::make_error_code(std::errc::timed_out), ec);
  EXPECT_LT(std::chrono::steady_clock::now() - start, std::chrono::seconds {10});
}

TEST_F(RunCmdAndWaitTest, ReportsACommandThatCannotStart) {
  std::error_code ec;
  EXPECT_EQ(-1, run("sunshine-test-command-that-does-not-exist", ec));
  EXPECT_TRUE(ec);
}

#ifdef _WIN32
TEST_F(RunCmdAndWaitTest, StartsACommandAgainWhenItsDllsFailedToLoad) {
  constexpr auto dll_init_failed = static_cast<int>(0xC0000142);
  std::error_code ec;
  EXPECT_EQ(dll_init_failed, run(counting_cmd(dll_init_failed), ec));
  EXPECT_FALSE(ec);
  EXPECT_EQ(3, runs());
}

TEST_F(RunCmdAndWaitTest, StartsACommandAgainWhenItWasStoppedWhileStarting) {
  constexpr auto control_c_exit = static_cast<int>(0xC000013A);
  std::error_code ec;
  EXPECT_EQ(control_c_exit, run(counting_cmd(control_c_exit), ec));
  EXPECT_FALSE(ec);
  EXPECT_EQ(3, runs());
}

TEST_F(RunCmdAndWaitTest, DoesNotStartACommandAgainWhenItWasStoppedAfterStarting) {
  constexpr auto control_c_exit = static_cast<int>(0xC000013A);
  // Pinging 4 times takes about 3 seconds, past the time a command is taken to still be starting
  const auto slow = std::format("cmd /c echo run>>{}& ping -n 4 127.0.0.1 >nul& exit /b {}", runs_file.string(), control_c_exit);
  std::error_code ec;
  EXPECT_EQ(control_c_exit, run(slow, ec));
  EXPECT_FALSE(ec);
  EXPECT_EQ(1, runs());
}
#endif