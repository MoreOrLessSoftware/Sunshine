/**
 * @file tests/unit/test_config.cpp
 * @brief Tests for Sunshine configuration helpers.
 */

// test includes
#include "../tests_common.h"

// standard includes
#include <string>
#include <string_view>
#include <utility>

// local includes
#include <src/config.h>

using namespace std::literals;

using NvencPresetNameParam = std::pair<int, std::string_view>;

/**
 * @brief Parameterized coverage for FFmpeg's symbolic NVENC preset names.
 */
struct NvencPresetNameTest: testing::TestWithParam<NvencPresetNameParam> {};

TEST_P(NvencPresetNameTest, UsesStableSymbolicName) {
  const auto &[quality_preset, expected] = GetParam();

  EXPECT_EQ(expected, config::nv::ffmpeg_preset_from_quality(quality_preset));
}

INSTANTIATE_TEST_SUITE_P(
  NvencQualityPresets,
  NvencPresetNameTest,
  testing::Values(
    NvencPresetNameParam {1, "p1"sv},
    NvencPresetNameParam {2, "p2"sv},
    NvencPresetNameParam {3, "p3"sv},
    NvencPresetNameParam {4, "p4"sv},
    NvencPresetNameParam {5, "p5"sv},
    NvencPresetNameParam {6, "p6"sv},
    NvencPresetNameParam {7, "p7"sv}
  )
);

TEST(ConfigSetOption, ReplacesTheOptionAndKeepsOtherLines) {
  const auto content = "# comment\nwebui_trust_ca = enabled\nport = 47989\n"sv;
  EXPECT_EQ(config::set_option(content, "webui_trust_ca", "disabled"), "# comment\nwebui_trust_ca = disabled\nport = 47989\n");
}

TEST(ConfigSetOption, MatchesSpacingAndRemovesLaterCopies) {
  const auto content = "  webui_trust_ca\t=enabled\nport = 1\nwebui_trust_ca = enabled\n"sv;
  EXPECT_EQ(config::set_option(content, "webui_trust_ca", "disabled"), "webui_trust_ca = disabled\nport = 1\n");
}

TEST(ConfigSetOption, LeavesOptionsThatOnlyStartWithTheName) {
  const auto content = "webui_trust_ca_extra = 1\nwebui_trust_ca\n"sv;
  EXPECT_EQ(config::set_option(content, "webui_trust_ca", "disabled"), "webui_trust_ca_extra = 1\nwebui_trust_ca\nwebui_trust_ca = disabled\n");
}

TEST(ConfigSetOption, AddsTheOptionWhenMissing) {
  EXPECT_EQ(config::set_option("", "webui_trust_ca", "disabled"), "webui_trust_ca = disabled\n");
  EXPECT_EQ(config::set_option("port = 1", "webui_trust_ca", "disabled"), "port = 1\nwebui_trust_ca = disabled\n");
  EXPECT_EQ(config::set_option("port = 1\r\n", "webui_trust_ca", "disabled"), "port = 1\r\nwebui_trust_ca = disabled\r\n");
}

TEST(ConfigSetOption, KeepsWindowsLineEndingsAndALastLineWithoutOne) {
  EXPECT_EQ(config::set_option("port = 1\r\nwebui_trust_ca = enabled\r\n", "webui_trust_ca", "disabled"), "port = 1\r\nwebui_trust_ca = disabled\r\n");
  EXPECT_EQ(config::set_option("webui_trust_ca = enabled", "webui_trust_ca", "disabled"), "webui_trust_ca = disabled");
}

TEST(ConfigSetOption, ParsesBackToTheNewValue) {
  const auto content = config::set_option("webui_trust_ca = enabled\n", "webui_trust_ca", "disabled");
  EXPECT_EQ(config::parse_config(content).at("webui_trust_ca"), "disabled");
}
