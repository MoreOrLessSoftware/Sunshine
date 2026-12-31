/**
 * @file tests/unit/test_pyrowave_records.cpp
 * @brief Test src/pyrowave_records.h.
 */

// test includes
#include "../tests_common.h"

// standard includes
#include <algorithm>
#include <array>
#include <cstdint>
#include <numeric>
#include <random>
#include <span>
#include <utility>
#include <vector>

// local includes
#include <src/pyrowave_records.h>

namespace {
  namespace records = pyrowave::records;

  constexpr std::size_t payload = 1392 - 16;  ///< Frame bytes per packet for the usual packet size.
  constexpr std::uint32_t width = 1920;  ///< Width of the test frames.
  constexpr std::uint32_t height = 1080;  ///< Height of the test frames.
  constexpr std::uint32_t sequence = 5;  ///< Sequence number of the test frames.

  /**
   * @brief Append a little-endian word.
   *
   * @param out Bytes to append to.
   * @param value Word to append.
   */
  void append_u32(std::vector<std::uint8_t> &out, std::uint32_t value) {
    for (int i = 0; i < 4; i++) {
      out.push_back(std::uint8_t(value >> (8 * i)));
    }
  }

  /**
   * @brief Read a little-endian word.
   *
   * @param p Where it is.
   * @return The word.
   */
  std::uint32_t read_u32(const std::uint8_t *p) {
    return std::uint32_t(p[0]) | (std::uint32_t(p[1]) << 8) | (std::uint32_t(p[2]) << 16) | (std::uint32_t(p[3]) << 24);
  }

  /**
   * @brief A frame in the form PyroWave's encoder leaves it, owning its data.
   */
  struct test_frame_t {
    std::vector<std::uint8_t> bitstream;  ///< The blocks' records.
    std::vector<records::raw_block_t> blocks;  ///< Where each block is, by index.
    bool yuv444 = false;  ///< Whether it's 4:4:4.

    /**
     * @brief View the frame as write_record_frame() takes it.
     *
     * @return The view.
     */
    records::raw_frame_t raw() const {
      return {bitstream, blocks, width, height, yuv444};
    }
  };

  /**
   * @brief Make a frame as PyroWave encodes it, with its blocks in no particular order in memory.
   *
   * @param sizes Size of each block in bytes, a multiple of four and at least 8, or 0 for a block
   *              with nothing in it.
   * @return The frame.
   */
  test_frame_t make_frame(const std::vector<std::size_t> &sizes) {
    test_frame_t frame;
    frame.blocks.resize(sizes.size(), {0, 0});
    std::vector<std::uint32_t> order(sizes.size());
    std::iota(order.begin(), order.end(), 0u);
    std::shuffle(order.begin(), order.end(), std::mt19937 {42});
    for (const auto i : order) {
      if (sizes[i] == 0) {
        continue;
      }
      frame.blocks[i] = {std::uint32_t(frame.bitstream.size() / 4), std::uint32_t(sizes[i] / 4)};
      append_u32(frame.bitstream, (std::uint32_t(sizes[i] / 4) << 16) | (sequence << 28));
      append_u32(frame.bitstream, i << 8);
      for (std::size_t w = 2; w < sizes[i] / 4; w++) {
        append_u32(frame.bitstream, i * 7919 + std::uint32_t(w));
      }
    }
    // PyroWave's buffer is larger than what it holds
    frame.bitstream.resize(frame.bitstream.size() + 256, 0xcd);
    return frame;
  }

  /**
   * @brief Block sizes like a real frame's: mostly small, some spanning packets.
   *
   * @param count Blocks.
   * @param seed Random seed.
   * @param empties Whether some blocks have nothing in them.
   * @return Sizes in bytes.
   */
  std::vector<std::size_t> block_sizes(std::size_t count, unsigned seed, bool empties = false) {
    std::mt19937 rng {seed};
    std::vector<std::size_t> sizes;
    for (std::size_t i = 0; i < count; i++) {
      const auto words = i % 37 == 0 ? 360 + rng() % 600 : 2 + rng() % 150;
      sizes.push_back(empties && i % 5 == 3 ? 0 : words * 4);
    }
    return sizes;
  }

  /**
   * @brief A record of a laid out frame.
   */
  struct record_t {
    std::size_t offset;  ///< Where it starts in the frame.
    std::size_t size;  ///< Its size in bytes.
    bool padding;  ///< Whether it's a padding record.
    std::uint32_t block_index;  ///< Its block index, for a block.
  };

  /**
   * @brief Walk a laid out frame's records, after its sequence header.
   *
   * @param frame The frame.
   * @return Its records, in order.
   */
  std::vector<record_t> walk(const std::vector<std::uint8_t> &frame) {
    std::vector<record_t> out;
    for (std::size_t position = records::header_bytes; position < frame.size();) {
      const auto word0 = read_u32(frame.data() + position);
      if (word0 == records::padding_magic) {
        const auto size = records::header_bytes + std::size_t(read_u32(frame.data() + position + 4)) * 4;
        out.push_back({position, size, true, 0});
      } else {
        out.push_back({position, std::size_t((word0 >> 16) & 0xfff) * 4, false, read_u32(frame.data() + position + 4) >> 8});
      }
      position += out.back().size;
    }
    return out;
  }
}  // namespace

TEST(PyroWaveRecordsTest, LaysRecordsOutOnlyOnPacketsTheyLineUpWith) {
  EXPECT_EQ(records::packet_payload_bytes(1392), 1376u);
  EXPECT_EQ(records::packet_payload_bytes(1390), 0u);
  EXPECT_EQ(records::packet_payload_bytes(16), 0u);
  EXPECT_EQ(records::packet_payload_bytes(32), 0u);
}

TEST(PyroWaveRecordsTest, CountsTheCoarsestBlocks) {
  EXPECT_EQ(records::coarse_block_count(1920, 1080), 48u);
  EXPECT_EQ(records::coarse_block_count(64, 64), 12u);
  EXPECT_EQ(records::coarse_block_count(3840, 2160), 144u);
}

TEST(PyroWaveRecordsTest, RejectsWhatIsNotAFrame) {
  std::vector<std::uint8_t> out;
  records::layout_t layout;
  const auto rejects = [&](const test_frame_t &frame) {
    return !records::write_record_frame(frame.raw(), payload, out, layout);
  };
  const auto valid = make_frame({64, 64});
  ASSERT_FALSE(rejects(valid));

  auto no_blocks = valid;
  no_blocks.blocks.clear();
  EXPECT_TRUE(rejects(no_blocks));

  auto no_bitstream = valid;
  no_bitstream.bitstream.clear();
  no_bitstream.blocks = {{0, 0}, {0, 0}};
  EXPECT_TRUE(rejects(no_bitstream));

  auto truncated = valid;
  truncated.bitstream.resize(124);
  EXPECT_TRUE(rejects(truncated));

  auto starts_past_the_end = valid;
  starts_past_the_end.blocks[1].offset_words = 0xffffffff;
  EXPECT_TRUE(rejects(starts_past_the_end));

  auto smaller_than_its_header = valid;
  smaller_than_its_header.blocks[1].words = 1;
  EXPECT_TRUE(rejects(smaller_than_its_header));

  auto larger_than_its_header_can_say = valid;
  larger_than_its_header_can_say.bitstream.resize(0x1000 * 8);
  larger_than_its_header_can_say.blocks[1].words = 0x1000;
  EXPECT_TRUE(rejects(larger_than_its_header_can_say));
}

TEST(PyroWaveRecordsTest, WritesTheSequenceHeaderAsPyroWaveDoes) {
  auto frame = make_frame({64, 0, 32});
  std::vector<std::uint8_t> out;
  records::layout_t layout;
  ASSERT_TRUE(records::write_record_frame(frame.raw(), payload, out, layout));
  EXPECT_EQ(read_u32(out.data()), 0x80000000u | (sequence << 28) | ((height - 1) << 14) | (width - 1));
  // Only blocks that are sent count
  EXPECT_EQ(read_u32(out.data() + 4), 2u);

  frame.yuv444 = true;
  ASSERT_TRUE(records::write_record_frame(frame.raw(), payload, out, layout));
  EXPECT_EQ(read_u32(out.data() + 4), 2u | (1u << 26));
}

TEST(PyroWaveRecordsTest, SendsOnlyTheSequenceHeaderOfAFrameWithNothingInIt) {
  const auto frame = make_frame({0, 0, 0});
  std::vector<std::uint8_t> out;
  records::layout_t layout;
  ASSERT_TRUE(records::write_record_frame(frame.raw(), payload, out, layout));
  EXPECT_EQ(out.size(), records::header_bytes);
  EXPECT_EQ(layout.padding_bytes, 0u);
}

// What the layout gave when it read PyroWave's packetized frames, in two copies. Clients see no
// difference as long as these hold.
TEST(PyroWaveRecordsTest, LaysFramesOutAsItDidFromPacketizedFrames) {
  struct expected_t {
    std::size_t blocks;
    unsigned seed;
    bool empties;
    std::size_t payload;
    std::size_t size;
    std::size_t critical_bytes;
    std::size_t padding_bytes;
    std::uint64_t hash;
  };

  constexpr std::array expected {
    expected_t {1000, 1, false, 1376, 368976, 18984, 3888, 0x2f95a1de83cc173dull},
    expected_t {1000, 1, false, 1008, 372160, 19548, 7072, 0xabbb5709b034aa3dull},
    expected_t {5000, 2, true, 1376, 1485424, 17596, 12632, 0x9adb92f8cbf2d63eull},
    expected_t {5000, 3, true, 1440, 1496040, 17612, 9616, 0x18edb5100b46a1ull},
    expected_t {30, 4, true, 1376, 10020, 10020, 724, 0x93d8d2cbbf9457dcull},
  };
  // Reused from frame to frame, as buffers are when streaming
  std::vector<std::uint8_t> out;
  for (const auto &e : expected) {
    const auto frame = make_frame(block_sizes(e.blocks, e.seed, e.empties));
    records::layout_t layout;
    ASSERT_TRUE(records::write_record_frame(frame.raw(), e.payload, out, layout));

    // FNV-1a
    std::uint64_t hash = 14695981039346656037ull;
    for (const auto byte : out) {
      hash = (hash ^ byte) * 1099511628211ull;
    }
    EXPECT_EQ(out.size(), e.size) << "seed " << e.seed;
    EXPECT_EQ(layout.critical_bytes, e.critical_bytes) << "seed " << e.seed;
    EXPECT_EQ(layout.padding_bytes, e.padding_bytes) << "seed " << e.seed;
    EXPECT_EQ(hash, e.hash) << "seed " << e.seed;
  }
}

TEST(PyroWaveRecordsTest, KeepsEveryBlockAndLinesThemUpWithPackets) {
  const auto sizes = block_sizes(1000, 1);
  const auto frame = make_frame(sizes);
  std::vector<std::uint8_t> out;
  records::layout_t layout;
  ASSERT_TRUE(records::write_record_frame(frame.raw(), payload, out, layout));

  // Every block once, as encoded
  std::vector<bool> seen(sizes.size(), false);
  std::size_t padding = 0;
  bool fine_seen = false;
  const auto coarse = records::coarse_block_count(width, height);
  for (const auto &record : walk(out)) {
    const auto first_packet = (record.offset + records::frame_header_bytes) / payload;
    const auto last_packet = (record.offset + record.size - 1 + records::frame_header_bytes) / payload;
    if (record.padding) {
      padding += record.size;
      EXPECT_EQ(first_packet, last_packet) << "padding crosses a packet boundary";
      continue;
    }
    ASSERT_LT(record.block_index, sizes.size());
    EXPECT_FALSE(seen[record.block_index]);
    seen[record.block_index] = true;
    EXPECT_EQ(record.size, sizes[record.block_index]);
    EXPECT_TRUE(std::equal(out.begin() + record.offset, out.begin() + record.offset + record.size, frame.bitstream.begin() + frame.blocks[record.block_index].offset_words * 4));
    if (record.size + records::header_bytes <= payload) {
      EXPECT_EQ(first_packet, last_packet) << "block " << record.block_index << " crosses a packet boundary";
    }

    // The coarsest level first, through the critical bytes
    if (record.block_index < coarse) {
      EXPECT_FALSE(fine_seen);
      EXPECT_LE(record.offset + record.size, layout.critical_bytes);
    } else {
      fine_seen = true;
      EXPECT_GE(record.offset, layout.critical_bytes);
    }
  }
  EXPECT_TRUE(std::all_of(seen.begin(), seen.end(), [](bool b) {
    return b;
  }));
  EXPECT_EQ(padding, layout.padding_bytes);
  const auto encoded_size = std::accumulate(sizes.begin(), sizes.end(), records::header_bytes);
  EXPECT_EQ(out.size(), encoded_size + layout.padding_bytes);

  // Packing first-fit leaves little to pad (about 1% with these sizes, against about 20% when
  // records keep their order)
  EXPECT_LT(layout.padding_bytes * 50, encoded_size);
}

TEST(PyroWaveRecordsTest, FlagsThePacketsThatStartWithARecord) {
  const auto frame = make_frame(block_sizes(1000, 2));
  std::vector<std::uint8_t> out;
  records::layout_t layout;
  ASSERT_TRUE(records::write_record_frame(frame.raw(), payload, out, layout));

  const auto starts = records::record_start_packets(out, payload);
  ASSERT_EQ(starts.size(), records::packets_for(out.size(), payload));
  EXPECT_TRUE(starts[0]);

  // Each packet that starts with a record is flagged, which is most of them: all but those
  // inside a record too large for one packet
  std::vector<bool> expected(starts.size(), false);
  expected[0] = true;
  for (const auto &record : walk(out)) {
    if ((record.offset + records::frame_header_bytes) % payload == 0) {
      expected[(record.offset + records::frame_header_bytes) / payload] = true;
    }
  }
  EXPECT_EQ(starts, expected);
  EXPECT_GT(std::count(starts.begin(), starts.end(), true) * 4, (std::ptrdiff_t) starts.size() * 3);
}

TEST(PyroWaveRecordsTest, FindsNoRecordStartsInWhatIsNotAFrame) {
  const std::vector<std::uint8_t> zeros(64, 0);
  EXPECT_TRUE(records::record_start_packets(zeros, payload).empty());
  EXPECT_TRUE(records::record_start_packets({}, payload).empty());
}

namespace {
  /**
   * @brief Describe FEC blocks for comparing them.
   *
   * @param blocks The blocks.
   * @return Each block's packets and percentage.
   */
  std::vector<std::pair<std::size_t, std::size_t>> describe(const std::vector<records::fec_block_t> &blocks) {
    std::vector<std::pair<std::size_t, std::size_t>> out;
    for (const auto &block : blocks) {
      out.emplace_back(block.packets, block.fec_percentage);
    }
    return out;
  }
}  // namespace

TEST(PyroWaveRecordsTest, LeavesFecAsItIsWhenItIsOffOrNothingIsCritical) {
  EXPECT_TRUE(records::critical_fec_blocks(250, 15, 0, 2).empty());
  EXPECT_TRUE(records::critical_fec_blocks(250, 0, 20, 2).empty());
  EXPECT_TRUE(records::critical_fec_blocks(10, 15, 20, 2).empty());
}

TEST(PyroWaveRecordsTest, GivesTheCriticalPacketsAllTheParity) {
  using blocks_t = std::vector<std::pair<std::size_t, std::size_t>>;
  EXPECT_EQ(describe(records::critical_fec_blocks(250, 15, 20, 2)), (blocks_t {{15, 20}, {235, 0}}));
  EXPECT_EQ(describe(records::critical_fec_blocks(15, 15, 20, 2)), (blocks_t {{15, 20}}));

  // The rest is split into blocks of a Reed-Solomon block's size where it can be
  EXPECT_EQ(describe(records::critical_fec_blocks(15 + 700, 15, 20, 2)), (blocks_t {{15, 20}, {234, 0}, {234, 0}, {232, 0}}));
  EXPECT_EQ(describe(records::critical_fec_blocks(15 + 2000, 15, 20, 2)), (blocks_t {{15, 20}, {667, 0}, {667, 0}, {666, 0}}));
}

TEST(PyroWaveRecordsTest, GivesTheCriticalPacketsWhatParityFits) {
  using blocks_t = std::vector<std::pair<std::size_t, std::size_t>>;
  // 240 packets would need 48 parity packets at 20%, but only 15 fit a Reed-Solomon block: 6% of
  // them, rounded up
  EXPECT_EQ(describe(records::critical_fec_blocks(400, 240, 20, 2)), (blocks_t {{240, 6}, {160, 0}}));
  EXPECT_EQ(describe(records::critical_fec_blocks(400, 250, 1, 2)), (blocks_t {{250, 1}, {150, 0}}));
}

TEST(PyroWaveRecordsTest, SendsWithoutParityWhenTheClientsMinimumDoesNotFit) {
  using blocks_t = std::vector<std::pair<std::size_t, std::size_t>>;
  // 5 parity packets fit with 250 critical packets, fewer than the client's minimum of 6
  EXPECT_EQ(describe(records::critical_fec_blocks(400, 250, 1, 6)), (blocks_t {{200, 0}, {200, 0}}));
  EXPECT_EQ(describe(records::critical_fec_blocks(300, 260, 20, 2)), (blocks_t {{150, 0}, {150, 0}}));
}

TEST(PyroWaveRecordsTest, LeavesFecAsItIsForFramesTooLargeForFourBlocks) {
  EXPECT_TRUE(records::critical_fec_blocks(15 + 3 * 1023 + 1, 15, 20, 2).empty());
  EXPECT_TRUE(records::critical_fec_blocks(4 * 1023 + 1, 260, 20, 2).empty());
}

TEST(PyroWaveRecordsTest, KeepsBackLessBitrateThanFecOverTheWholeFrame) {
  EXPECT_EQ(records::bitrate_overhead_percentage(0), 1);
  EXPECT_EQ(records::bitrate_overhead_percentage(20), 2);
}
