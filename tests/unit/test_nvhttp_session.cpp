/**
 * @file tests/unit/test_nvhttp_session.cpp
 * @brief Test ending the current streaming session.
 */

#include "../tests_common.h"

// local includes
#include <src/nvhttp.h>
#include <src/process.h>
#include <src/rtsp.h>

TEST(NvhttpQuitSession, LeavesNothingRunningWhenIdle) {
  ASSERT_EQ(proc::proc.running(), 0);
  ASSERT_EQ(rtsp_stream::session_count(), 0);

  nvhttp::quit_session();

  EXPECT_EQ(proc::proc.running(), 0);
  EXPECT_EQ(rtsp_stream::session_count(), 0);
}

TEST(NvhttpEndSession, ReportsNothingToEndWhenIdle) {
  ASSERT_EQ(proc::proc.running(), 0);
  ASSERT_EQ(rtsp_stream::session_count(), 0);

  EXPECT_FALSE(nvhttp::end_session());
}

TEST(NvhttpFpsLimit, IsReadInThousandths) {
  const auto read = [](const std::string &value) {
    SimpleWeb::CaseInsensitiveMultimap args;
    args.emplace("fpsLimitX1000", value);
    return nvhttp::read_fps_limit_x1000(args);
  };

  EXPECT_EQ(read("97000"), 97000);
  EXPECT_EQ(read("78500"), 78500);
  EXPECT_EQ(read("1000"), 1000);
  EXPECT_EQ(read("1000000"), 1000000);
}

TEST(NvhttpFpsLimit, IsNoneWhenMissingOrNotValid) {
  EXPECT_EQ(nvhttp::read_fps_limit_x1000({}), 0);
  for (const auto *value : {"", "0", "-97000", "999", "1000001", "99999999999", "97.5", "97000x", "vrr"}) {
    SimpleWeb::CaseInsensitiveMultimap args;
    args.emplace("fpsLimitX1000", value);
    EXPECT_EQ(nvhttp::read_fps_limit_x1000(args), 0) << value;
  }
}

TEST(NvhttpLaunchArgs, AreReadIntoTheLaunchSession) {
  rtsp_stream::launch_session_t launch_session {};
  boost::property_tree::ptree tree;
  SimpleWeb::CaseInsensitiveMultimap args;

  EXPECT_TRUE(nvhttp::read_launch_args(tree, args, launch_session));
  EXPECT_EQ(launch_session.launch_args, nlohmann::json::object());

  args.emplace("launchArgs", R"({"playnite":{"game":"Tinykin"}})");
  EXPECT_TRUE(nvhttp::read_launch_args(tree, args, launch_session));
  EXPECT_EQ(launch_session.launch_args["playnite"]["game"], "Tinykin");
  EXPECT_TRUE(tree.empty());

  args.clear();
  args.emplace("launchArgs", "not json");
  EXPECT_FALSE(nvhttp::read_launch_args(tree, args, launch_session));
  EXPECT_EQ(tree.get<int>("root.<xmlattr>.status_code"), 400);
}

TEST(NvhttpLaunchArgs, ResumeNeedsNoneOrTheSameOnes) {
  const auto running = nlohmann::json::parse(R"({"p":{"a":1,"b":2}})");
  boost::property_tree::ptree tree;

  EXPECT_TRUE(nvhttp::can_resume_with(tree, nlohmann::json::object(), running));
  EXPECT_TRUE(nvhttp::can_resume_with(tree, nlohmann::json::parse(R"({"p":{"b":2,"a":1}})"), running));
  EXPECT_TRUE(tree.empty());

  EXPECT_FALSE(nvhttp::can_resume_with(tree, nlohmann::json::parse(R"({"p":{"a":2}})"), running));
  EXPECT_EQ(tree.get<int>("root.<xmlattr>.status_code"), 409);
}

TEST(NvhttpLaunchArgs, ServerInfoHasTheRunningOnes) {
  boost::property_tree::ptree tree;
  nvhttp::put_current_launch_args(tree, nlohmann::json::object());
  EXPECT_TRUE(tree.empty());
  nvhttp::put_current_launch_args(tree, nlohmann::json::parse(R"({"p":{"game":"x"}})"));
  EXPECT_EQ(tree.get<std::string>("root.MlCurrentLaunchArgs"), R"({"p":{"game":"x"}})");
}

TEST(NvhttpLaunchArgs, ClientsThatSentThemAreToldWhichPluginsGotThem) {
  rtsp_stream::launch_session_t launch_session {};
  launch_session.launch_args = nlohmann::json::object();
  boost::property_tree::ptree tree;

  nvhttp::put_launch_args_plugins(tree, launch_session, {});
  EXPECT_FALSE(tree.get_optional<std::string>("root.launchArgsPlugins"));

  launch_session.launch_args = nlohmann::json::parse(R"({"a":{},"b":{}})");
  nvhttp::put_launch_args_plugins(tree, launch_session, {});
  EXPECT_EQ(tree.get<std::string>("root.launchArgsPlugins"), "");
  nvhttp::put_launch_args_plugins(tree, launch_session, {"a", "b"});
  EXPECT_EQ(tree.get<std::string>("root.launchArgsPlugins"), "a,b");
}
