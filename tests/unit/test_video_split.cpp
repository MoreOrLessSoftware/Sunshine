/**
 * @file tests/unit/test_video_split.cpp
 * @brief Test src/video_split.h.
 */

// test includes
#include "../tests_common.h"

// local includes
#include <src/video_split.h>

namespace {
  /**
   * @brief Build a 4K HEVC configuration from a client that can take split frames.
   *
   * @return The configuration.
   */
  video::config_t split_client() {
    video::config_t config {};
    config.width = 3840;
    config.height = 2160;
    config.framerate = 120;
    config.bitrate = 200'000;
    config.slicesPerFrame = 1;
    config.videoFormat = 1;
    config.chromaSamplingType = 0;
    config.splitFrame = true;
    return config;
  }

  constexpr auto halves = nvenc::nvenc_split_frame_encoding::sequential;  ///< The setting that splits frames into halves.
}  // namespace

TEST(VideoSplitTest, SplitsH264AndHevcForClientsThatAskWhenSetTo) {
  auto config = split_client();
  EXPECT_TRUE(video::split::used(config, halves));
  config.videoFormat = 0;
  EXPECT_TRUE(video::split::used(config, halves));
}

TEST(VideoSplitTest, SendsWholeFramesUnlessSetToSequential) {
  const auto config = split_client();
  EXPECT_FALSE(video::split::used(config, nvenc::nvenc_split_frame_encoding::disabled));
  EXPECT_FALSE(video::split::used(config, nvenc::nvenc_split_frame_encoding::driver_decides));
  EXPECT_FALSE(video::split::used(config, nvenc::nvenc_split_frame_encoding::force_enabled));
}

TEST(VideoSplitTest, SendsWholeFramesToClientsThatDontAsk) {
  auto config = split_client();
  config.splitFrame = false;
  EXPECT_FALSE(video::split::used(config, halves));
}

TEST(VideoSplitTest, SendsWholeFramesForOtherCodecsAnd444) {
  auto config = split_client();
  config.videoFormat = 2;
  EXPECT_FALSE(video::split::used(config, halves));
  config.videoFormat = 3;
  EXPECT_FALSE(video::split::used(config, halves));

  config = split_client();
  config.chromaSamplingType = 1;
  EXPECT_FALSE(video::split::used(config, halves));
}

TEST(VideoSplitTest, SendsWholeFramesWhenTheHalvesCantSplitTheChromaEvenly) {
  auto config = split_client();
  config.height = 1082;
  EXPECT_FALSE(video::split::used(config, halves));
  config.height = 4;
  EXPECT_FALSE(video::split::used(config, halves));
  config.height = 1080;
  EXPECT_TRUE(video::split::used(config, halves));
}

TEST(VideoSplitTest, EncodesEachHalfAtHalfTheHeightAndBitrate) {
  const auto half = video::split::half_config(split_client());
  EXPECT_EQ(half.width, 3840);
  EXPECT_EQ(half.height, 1080);
  EXPECT_EQ(half.bitrate, 100'000);
  EXPECT_EQ(half.framerate, 120);
  EXPECT_EQ(half.videoFormat, 1);
}

TEST(VideoSplitTest, GivesEachHalfAtLeastOneKbps) {
  auto config = split_client();
  config.bitrate = 1;
  EXPECT_EQ(video::split::half_config(config).bitrate, 1);
}

TEST(VideoSplitTest, SendsTheTopHalfInTheFirstTwoBlocksAndTheBottomInTheRest) {
  EXPECT_EQ(video::split::last_block(0), 1u);
  EXPECT_EQ(video::split::last_block(1), video::subframe::blocks - 1);
}

TEST(VideoSplitTest, SendsAHalfsEarlyPartOnceHalfItsSlicesAreDone) {
  EXPECT_FALSE(video::split::early_part_ready(0, 8));
  EXPECT_FALSE(video::split::early_part_ready(3, 8));
  EXPECT_TRUE(video::split::early_part_ready(4, 8));
  EXPECT_TRUE(video::split::early_part_ready(7, 8));
}

TEST(VideoSplitTest, KeepsAHalfsLastPartForWhenItFinishes) {
  EXPECT_FALSE(video::split::early_part_ready(8, 8));
  EXPECT_FALSE(video::split::early_part_ready(1, 1));
  EXPECT_FALSE(video::split::early_part_ready(0, 0));
}
