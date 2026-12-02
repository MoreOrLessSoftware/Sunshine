/**
 * @file tests/unit/test_remote_menu.cpp
 * @brief Test src/remote_menu.* and the Windows pipe server.
 */
// test includes
#include "../tests_common.h"

// standard includes
#include <chrono>
#include <string>
#include <vector>

#ifdef _WIN32
  // platform includes
  #include <Windows.h>
#endif

// local includes
#include <src/remote_menu.h>

using namespace std::literals;

namespace {
  /**
   * @brief Starts each test with no sessions or listeners, and leaves none behind.
   */
  class RemoteMenuTest: public ::testing::Test {
  protected:
    void SetUp() override {
      remote_menu::reset();
    }

    void TearDown() override {
      remote_menu::reset();
    }

    /**
     * @brief A session's queue.
     *
     * @return The queue.
     */
    static remote_menu::queue_t make_queue() {
      return std::make_shared<safe::queue_t<remote_menu::message_t>>(32);
    }

    /**
     * @brief Every message waiting in a queue.
     *
     * @param queue The queue.
     * @return The messages, oldest first.
     */
    static std::vector<remote_menu::message_t> drain(const remote_menu::queue_t &queue) {
      std::vector<remote_menu::message_t> messages;
      while (queue->peek()) {
        messages.push_back(*queue->pop());
      }
      return messages;
    }

    int session_a = 0;  ///< A session's key.
    int session_b = 0;  ///< Another session's key.
  };
}  // namespace

TEST_F(RemoteMenuTest, NoSessionIsUnavailable) {
  EXPECT_EQ(remote_menu::state(), (remote_menu::state_t {false, false}));
  EXPECT_FALSE(remote_menu::send({remote_menu::action_e::toggle, 0, 0, 0}));
}

TEST_F(RemoteMenuTest, ToggleGoesToTheMostRecentSession) {
  auto queue_a = make_queue();
  auto queue_b = make_queue();
  remote_menu::session_started(&session_a, queue_a);
  remote_menu::session_started(&session_b, queue_b);

  EXPECT_TRUE(remote_menu::send({remote_menu::action_e::toggle, 0x1000, 5, -6}));
  EXPECT_TRUE(drain(queue_a).empty());
  const auto messages = drain(queue_b);
  ASSERT_EQ(messages.size(), 1u);
  EXPECT_EQ(messages[0].action, remote_menu::action_e::toggle);
  EXPECT_EQ(messages[0].buttons, 0x1000u);
  EXPECT_EQ(messages[0].left_stick_x, 5);
  EXPECT_EQ(messages[0].left_stick_y, -6);

  // Once that one ends, the earlier one is the target again
  remote_menu::session_ended(&session_b);
  EXPECT_TRUE(remote_menu::send({remote_menu::action_e::toggle, 0, 0, 0}));
  EXPECT_EQ(drain(queue_a).size(), 1u);
}

TEST_F(RemoteMenuTest, StartingAgainMakesASessionTheTarget) {
  auto queue_a = make_queue();
  auto queue_b = make_queue();
  remote_menu::session_started(&session_a, queue_a);
  remote_menu::session_started(&session_b, queue_b);
  remote_menu::session_started(&session_a, queue_a);

  EXPECT_TRUE(remote_menu::send({remote_menu::action_e::toggle, 0, 0, 0}));
  EXPECT_EQ(drain(queue_a).size(), 1u);
  EXPECT_TRUE(drain(queue_b).empty());

  // Only one entry for it, so ending it leaves the other
  remote_menu::session_ended(&session_a);
  EXPECT_EQ(remote_menu::state(), (remote_menu::state_t {true, false}));
}

TEST_F(RemoteMenuTest, InputAndCloseOnlyWhileTheMenuIsOpen) {
  auto queue = make_queue();
  remote_menu::session_started(&session_a, queue);

  EXPECT_FALSE(remote_menu::send({remote_menu::action_e::input, 1, 0, 0}));
  EXPECT_FALSE(remote_menu::send({remote_menu::action_e::close, 0, 0, 0}));
  EXPECT_TRUE(drain(queue).empty());

  remote_menu::set_menu_open(&session_a, true);
  EXPECT_TRUE(remote_menu::send({remote_menu::action_e::input, 0xFF001000, 0, 0}));
  EXPECT_TRUE(remote_menu::send({remote_menu::action_e::close, 0, 0, 0}));
  const auto messages = drain(queue);
  ASSERT_EQ(messages.size(), 2u);
  EXPECT_EQ(messages[0].buttons, 0x001000u);  // Only the 24 bits of button flags
  EXPECT_EQ(messages[1].action, remote_menu::action_e::close);
}

TEST_F(RemoteMenuTest, MenuStateIsTheTargetsOnly) {
  auto queue_a = make_queue();
  auto queue_b = make_queue();
  remote_menu::session_started(&session_a, queue_a);
  remote_menu::session_started(&session_b, queue_b);

  remote_menu::set_menu_open(&session_a, true);
  EXPECT_EQ(remote_menu::state(), (remote_menu::state_t {true, false}));
  EXPECT_FALSE(remote_menu::send({remote_menu::action_e::input, 1, 0, 0}));

  remote_menu::set_menu_open(&session_b, true);
  EXPECT_EQ(remote_menu::state(), (remote_menu::state_t {true, true}));

  // A session that isn't there is ignored
  int other = 0;
  remote_menu::set_menu_open(&other, false);
  EXPECT_EQ(remote_menu::state(), (remote_menu::state_t {true, true}));
}

TEST_F(RemoteMenuTest, ListenersHearEachChangeOnce) {
  std::vector<remote_menu::state_t> heard;
  const auto id = remote_menu::add_listener([&heard](const remote_menu::state_t &state) {
    heard.push_back(state);
  });

  auto queue = make_queue();
  remote_menu::session_started(&session_a, queue);
  remote_menu::set_menu_open(&session_a, true);
  remote_menu::set_menu_open(&session_a, true);  // No change
  remote_menu::set_menu_open(&session_a, false);
  remote_menu::session_ended(&session_a);
  remote_menu::session_ended(&session_a);  // Already gone

  const std::vector<remote_menu::state_t> expected {{true, false}, {true, true}, {true, false}, {false, false}};
  EXPECT_EQ(heard, expected);

  remote_menu::remove_listener(id);
  remote_menu::session_started(&session_a, queue);
  EXPECT_EQ(heard.size(), expected.size());
}

TEST_F(RemoteMenuTest, HandleLineSendsMessages) {
  auto queue = make_queue();
  remote_menu::session_started(&session_a, queue);

  EXPECT_EQ(remote_menu::handle_line(R"({"type":"toggle","buttons":4096,"lx":-32768,"ly":32767})"), "");
  remote_menu::set_menu_open(&session_a, true);
  EXPECT_EQ(remote_menu::handle_line(R"({"type":"input","buttons":1})"), "");
  EXPECT_EQ(remote_menu::handle_line(R"({"type":"close"})"), "");

  const auto messages = drain(queue);
  ASSERT_EQ(messages.size(), 3u);
  EXPECT_EQ(messages[0].action, remote_menu::action_e::toggle);
  EXPECT_EQ(messages[0].buttons, 4096u);
  EXPECT_EQ(messages[0].left_stick_x, -32768);
  EXPECT_EQ(messages[0].left_stick_y, 32767);
  EXPECT_EQ(messages[1].action, remote_menu::action_e::input);
  EXPECT_EQ(messages[1].buttons, 1u);
  EXPECT_EQ(messages[1].left_stick_x, 0);
  EXPECT_EQ(messages[2].action, remote_menu::action_e::close);
}

TEST_F(RemoteMenuTest, StreamMuteLineCallsTheHandler) {
  // Without a handler the line is still valid, and nothing happens
  EXPECT_EQ(remote_menu::handle_line(R"({"type":"stream_mute"})"), "");

  int calls = 0;
  remote_menu::set_stream_mute_handler([&calls]() {
    ++calls;
  });
  EXPECT_EQ(remote_menu::handle_line(R"({"type":"stream_mute"})"), "");
  EXPECT_EQ(remote_menu::handle_line(R"({"type":"stream_mute","muted":true})"), "");
  EXPECT_EQ(calls, 2);

  // It goes to no session's client
  auto queue = make_queue();
  remote_menu::session_started(&session_a, queue);
  EXPECT_EQ(remote_menu::handle_line(R"({"type":"stream_mute"})"), "");
  EXPECT_TRUE(drain(queue).empty());
  EXPECT_EQ(calls, 3);

  remote_menu::reset();
  EXPECT_EQ(remote_menu::handle_line(R"({"type":"stream_mute"})"), "");
  EXPECT_EQ(calls, 3);
}

TEST_F(RemoteMenuTest, HandleLineRejectsBadLines) {
  EXPECT_EQ(remote_menu::handle_line("not json"), "not a JSON object");
  EXPECT_EQ(remote_menu::handle_line("[1]"), "not a JSON object");
  EXPECT_EQ(remote_menu::handle_line("{}"), "no type");
  EXPECT_EQ(remote_menu::handle_line(R"({"type":1})"), "no type");
  EXPECT_EQ(remote_menu::handle_line(R"({"type":"jump"})"), "unknown type jump");
  EXPECT_NE(remote_menu::handle_line(R"({"type":"input","buttons":-1})"), "");
  EXPECT_NE(remote_menu::handle_line(R"({"type":"input","buttons":16777216})"), "");
  EXPECT_NE(remote_menu::handle_line(R"({"type":"input","buttons":"1"})"), "");
  EXPECT_NE(remote_menu::handle_line(R"({"type":"input","lx":32768})"), "");
  EXPECT_NE(remote_menu::handle_line(R"({"type":"input","ly":-32769})"), "");
  EXPECT_NE(remote_menu::handle_line(R"({"type":"input","ly":1.5})"), "");
}

TEST_F(RemoteMenuTest, StateLine) {
  EXPECT_EQ(remote_menu::state_line({true, false}), "{\"available\":true,\"open\":false,\"type\":\"state\"}\n");
}

#ifdef _WIN32
namespace {
  /**
   * @brief A producer's end of the pipe.
   */
  class pipe_client_t {
  public:
    /**
     * @brief Connect to a pipe, retrying while the server makes its next instance.
     *
     * @param name The pipe's name.
     */
    explicit pipe_client_t(const wchar_t *name) {
      for (int i = 0; i < 100 && _handle == INVALID_HANDLE_VALUE; i++) {
        _handle = CreateFileW(name, GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, 0, nullptr);
        if (_handle == INVALID_HANDLE_VALUE) {
          WaitNamedPipeW(name, 50);
        }
      }
    }

    ~pipe_client_t() {
      if (_handle != INVALID_HANDLE_VALUE) {
        CloseHandle(_handle);
      }
    }

    pipe_client_t(const pipe_client_t &) = delete;
    pipe_client_t &operator=(const pipe_client_t &) = delete;

    /**
     * @brief Whether it connected.
     *
     * @return True when connected.
     */
    bool connected() const {
      return _handle != INVALID_HANDLE_VALUE;
    }

    /**
     * @brief Write a line.
     *
     * @param line The line, with its newline.
     */
    void write(const std::string &line) {
      DWORD written = 0;
      WriteFile(_handle, line.data(), (DWORD) line.size(), &written, nullptr);
    }

    /**
     * @brief Read one line.
     *
     * @return The line without its newline, or empty when the pipe closed.
     */
    std::string read_line() {
      std::string line;
      char c;
      DWORD read = 0;
      while (ReadFile(_handle, &c, 1, &read, nullptr) && read == 1) {
        if (c == '\n') {
          return line;
        }
        line += c;
      }
      return {};
    }

  private:
    HANDLE _handle = INVALID_HANDLE_VALUE;  ///< The pipe.
  };

  /**
   * @brief Wait for a queue to have a message.
   *
   * @param queue The queue.
   * @return The message, or nothing after a second.
   */
  std::optional<remote_menu::message_t> wait_for(const remote_menu::queue_t &queue) {
    auto message = queue->pop(1s);
    if (!message) {
      return std::nullopt;
    }
    return *message;
  }
}  // namespace

TEST_F(RemoteMenuTest, PipeServerServesProducers) {
  constexpr auto name = L"\\\\.\\pipe\\Sunshine.RemoteMenu.Test";
  auto server = remote_menu::start_pipe_server(name);
  ASSERT_NE(server, nullptr);

  // A second server can't take the same name
  EXPECT_EQ(remote_menu::start_pipe_server(name), nullptr);

  pipe_client_t producer {name};
  ASSERT_TRUE(producer.connected());
  EXPECT_EQ(producer.read_line(), R"({"available":false,"open":false,"type":"state"})");

  // Told when a session that takes the input starts, and when its menu opens
  auto queue = make_queue();
  remote_menu::session_started(&session_a, queue);
  EXPECT_EQ(producer.read_line(), R"({"available":true,"open":false,"type":"state"})");

  producer.write("{\"type\":\"toggle\",\"buttons\":0}\r\n");
  auto message = wait_for(queue);
  ASSERT_TRUE(message);
  EXPECT_EQ(message->action, remote_menu::action_e::toggle);

  remote_menu::set_menu_open(&session_a, true);
  EXPECT_EQ(producer.read_line(), R"({"available":true,"open":true,"type":"state"})");

  // A bad line is ignored, and the next still works
  producer.write("nonsense\n\n{\"type\":\"input\",\"buttons\":8192}\n");
  message = wait_for(queue);
  ASSERT_TRUE(message);
  EXPECT_EQ(message->action, remote_menu::action_e::input);
  EXPECT_EQ(message->buttons, 8192u);

  // Several producers at once
  pipe_client_t second {name};
  ASSERT_TRUE(second.connected());
  EXPECT_EQ(second.read_line(), R"({"available":true,"open":true,"type":"state"})");
  remote_menu::set_menu_open(&session_a, false);
  EXPECT_EQ(producer.read_line(), R"({"available":true,"open":false,"type":"state"})");
  EXPECT_EQ(second.read_line(), R"({"available":true,"open":false,"type":"state"})");

  // A line that's too long disconnects that producer
  second.write(std::string(5000, 'x'));
  EXPECT_EQ(second.read_line(), "");

  // Stopping the server disconnects the rest
  server.reset();
  EXPECT_EQ(producer.read_line(), "");
}
#endif
