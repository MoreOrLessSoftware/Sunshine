/**
 * @file src/video_split.h
 * @brief Declarations for encoding each video frame as a top half and a bottom half.
 */
#pragma once

// standard includes
#include <algorithm>
#include <cstdint>

// local includes
#include "nvenc/nvenc_config.h"
#include "video.h"
#include "video_subframe.h"

/**
 * @brief Encoding each frame as two halves, top and bottom, on two encoders.
 *
 * @details A client decodes a frame only once all of it has arrived. With the frame encoded as
 *          two independent halves, a client with two decoders starts on the top half while the
 *          bottom half is still being encoded and sent, and the frame is decoded sooner. On a
 *          GPU with one NVENC engine, the two halves of a frame submitted together are encoded
 *          one after the other, the top half first, in the time one whole frame takes: on an RTX
 *          3080 at 4K, 2.6 ms and 5.4 ms after submission, against 5.4 ms for a whole frame. On a
 *          Radeon 780M decoding 4K HEVC, the bottom half was decoded 4 ms after it arrived when
 *          the top half came 3 ms earlier, against 6.3 ms for a whole frame.
 *
 *          Each half is its own H.264 or HEVC stream, with its own parameter sets and reference
 *          frames, encoded by its own NVENC session. Both are forced to IDR together, invalidate
 *          the same reference frames, and carry the frame's index. A frame is sent in parts as it
 *          encodes, always in all 4 FEC blocks: the top half in blocks 0 and 1, after the frame
 *          header, and the bottom half in blocks 2 and 3. Every packet carries `extra_flag`. Each
 *          half takes one early block once half of its slices are done, and its last block when
 *          it finishes. The client's FEC queue hands blocks 0 and 1 to its depacketizer as soon
 *          as they are complete, which delivers the top half on its own.
 *
 *          Only for clients that ask for it (x-ml-video.splitFrame), with `nvenc_split_encode`
 *          set to `sequential`, and for H.264 and HEVC in 4:2:0.
 */
namespace video::split {
  constexpr std::uint8_t extra_flag = 0x40;  ///< Set in NV_VIDEO_PACKET::extraFlags on every packet of a split frame.
  constexpr std::uint32_t top_last_block = 1;  ///< The top half's last FEC block. The bottom half takes the rest.

  /**
   * @brief Work out whether a stream's frames are encoded as halves.
   *
   * @param client_config Stream configuration the client asked for.
   * @param setting The host's `nvenc_split_encode` setting.
   * @return Whether the client can take split frames, the host is set to send them, and the
   *         stream is H.264 or HEVC in 4:2:0, at least 2 pixels high in each half's chroma.
   */
  inline bool used(const config_t &client_config, nvenc::nvenc_split_frame_encoding setting) {
    return setting == nvenc::nvenc_split_frame_encoding::sequential && client_config.splitFrame &&
           (client_config.videoFormat == 0 || client_config.videoFormat == 1) &&
           client_config.chromaSamplingType == 0 && client_config.height >= 8 && client_config.height % 4 == 0;
  }

  /**
   * @brief Work out the stream configuration each half is encoded with.
   *
   * @param client_config Stream configuration the client asked for.
   * @return The same, half as high and with half the bitrate.
   */
  inline config_t half_config(const config_t &client_config) {
    auto half = client_config;
    half.height = client_config.height / 2;
    half.bitrate = std::max(1, client_config.bitrate / 2);
    return half;
  }

  /**
   * @brief Work out the last FEC block a half of a split frame is sent in.
   *
   * @param half 0 for the top half, 1 for the bottom half.
   * @return The block's index.
   */
  inline std::uint32_t last_block(int half) {
    return half == 0 ? top_last_block : subframe::blocks - 1;
  }

  /**
   * @brief Work out whether enough of a half is encoded to send its early block.
   *
   * @param slices_done Slices of the half encoded so far.
   * @param slices_total Slices in the half.
   * @return Whether at least half of them are done, and not all: the last part is sent when the
   *         half finishes.
   */
  inline bool early_part_ready(std::uint32_t slices_done, std::uint32_t slices_total) {
    return slices_total > 1 && slices_done < slices_total && slices_done * 2 >= slices_total;
  }
}  // namespace video::split
