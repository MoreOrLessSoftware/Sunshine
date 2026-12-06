/**
 * @file src/nvenc/nvenc_encoder.h
 * @brief Declarations for the SDK-neutral NVENC encoder interface.
 */
#pragma once

// standard includes
#include <cstdint>

// local includes
#include "nvenc_config.h"
#include "nvenc_encoded_frame.h"

namespace platf {
  enum class pix_fmt_e;
}

namespace video {
  struct config_t;
  struct sunshine_colorspace_t;
}  // namespace video

namespace nvenc {

  /**
   * @brief SDK-neutral standalone NVENC encoder interface.
   */
  class nvenc_encoder {
  public:
    /**
     * @brief Destroy the SDK-neutral encoder interface.
     */
    virtual ~nvenc_encoder() = default;

    /**
     * @brief Create the encoder.
     *
     * @param config NVENC encoder configuration.
     * @param client_config Stream configuration requested by the client.
     * @param colorspace Sunshine colorspace metadata.
     * @param buffer_format Platform-agnostic input surface format.
     * @return `true` on success, `false` on error.
     */
    virtual bool create_encoder(
      const nvenc_config &config,
      const video::config_t &client_config,
      const video::sunshine_colorspace_t &colorspace,
      platf::pix_fmt_e buffer_format
    ) = 0;

    /**
     * @brief Destroy the encoder.
     */
    virtual void destroy_encoder() = 0;

    /**
     * @brief Encode the next frame using the platform-specific input surface.
     *
     * @param frame_index Frame index that uniquely identifies the frame.
     * @param force_idr Whether to encode the frame as a forced IDR.
     * @param on_subframe Optional. Called as slices finish when the encoder hands them over early.
     * @return Encoded frame.
     */
    virtual nvenc_encoded_frame encode_frame(std::uint64_t frame_index, bool force_idr, const nvenc_subframe_callback &on_subframe = {}) = 0;

    /**
     * @brief Start encoding the next frame, without waiting for it. Collect it with finish_frame().
     *
     * @details Frames submitted to several encoders on one GPU are encoded in the order they
     *          were submitted, so a frame split into halves is submitted to both encoders before
     *          either is waited for. See video_split.h.
     *
     * @param frame_index Frame index that uniquely identifies the frame.
     * @param force_idr Whether to encode the frame as a forced IDR.
     * @return `true` on success, `false` on error.
     */
    virtual bool submit_frame(std::uint64_t frame_index, bool force_idr) = 0;

    /**
     * @brief Wait for the frame submit_frame() started.
     *
     * @param on_subframe Optional. Called as slices finish when the encoder hands them over early.
     * @return Encoded frame, empty on error or when no frame was submitted.
     */
    virtual nvenc_encoded_frame finish_frame(const nvenc_subframe_callback &on_subframe = {}) = 0;

    /**
     * @brief Invalidate reference frames in the requested range.
     *
     * @param first_frame First frame index of the invalidation range.
     * @param last_frame Last frame index of the invalidation range.
     * @return `true` on success, `false` on error.
     */
    virtual bool invalidate_ref_frames(std::uint64_t first_frame, std::uint64_t last_frame) = 0;

    /**
     * @brief Change the bitrate while streaming, keeping the stream's frame rate.
     *
     * @details Each frame's share of the bitrate is still worked out from the stream's frame
     *          rate, so this is how frames are given more room when they come slower.
     *
     * @param bitrate_kbps New bitrate in kilobits per second.
     * @return The bitrate the encoder now targets, lower than asked for when the stream's level
     *         doesn't allow more, or 0 if the encoder can't change its bitrate.
     */
    virtual std::uint32_t set_bitrate(std::uint32_t bitrate_kbps) = 0;
  };

}  // namespace nvenc
