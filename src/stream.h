/**
 * @file src/stream.h
 * @brief Declarations for the streaming protocols.
 */
#pragma once

// standard includes
#include <utility>

// lib includes
#include <boost/asio.hpp>
#include <nlohmann/json.hpp>

// local includes
#include "audio.h"
#include "crypto.h"
#include "video.h"

namespace session_trace {
  class recording_t;
}

namespace stream {
  constexpr auto VIDEO_STREAM_PORT = 9;  ///< GameStream base-port offset used for the video UDP stream.
  constexpr auto CONTROL_PORT = 10;  ///< GameStream base-port offset used for the control channel.
  constexpr auto AUDIO_STREAM_PORT = 11;  ///< GameStream base-port offset used for the audio UDP stream.

  struct session_t;

  /**
   * @brief Stream configuration shared by capture and network senders.
   */
  struct config_t {
    audio::config_t audio;  ///< Audio capture configuration for the stream.
    video::config_t monitor;  ///< Video capture and encoder configuration for the selected monitor.

    int packetsize;  ///< Maximum payload size for network packets.
    int minRequiredFecPackets;  ///< Minimum recovery packets required before FEC is emitted.
    int fecPercentage;  ///< Percentage of FEC packets added to each video frame: the client's request, or the host's fec_percentage.
    int mlFeatureFlags;  ///< Moonlight feature flags negotiated for this session.
    int controlProtocolType;  ///< GameStream control protocol variant selected by the client.
    int audioQosType;  ///< Audio QoS type.
    int videoQosType;  ///< Video QoS type.

    uint32_t encryptionFlagsEnabled;  ///< Bitmask of GameStream encryption features enabled for the session.

    std::optional<int> gcmap;  ///< Optional game-controller mapping override from the launch request.
  };

  /**
   * @brief Choose the FEC percentage for a session.
   *
   * @param requested Percentage the client asked for, or a negative value if it didn't ask.
   * @param host_default The host's fec_percentage.
   * @return The client's request when it is from 0 to 255, otherwise the host's.
   */
  int session_fec_percentage(int requested, int host_default);

  /**
   * @brief Choose the video send rate for a session.
   *
   * @param requested Rate in Mbps the client asked for, or 0 if it didn't ask.
   * @param host_default The host's video_send_rate.
   * @return The client's request when it is in the range the host's own setting allows (100 to 100000), otherwise the host's.
   */
  int session_video_send_rate(int requested, int host_default);

  /**
   * @brief Describe how a stream is set up, for its session trace.
   *
   * @param config The stream's settings, as the client asked for them.
   * @return The codec, resolution, frame rate, bitrate, packet size and the like, as JSON.
   */
  nlohmann::json stream_description(const config_t &config);

  namespace session {
    /**
     * @brief Enumerates supported state options.
     */
    enum class state_e : int {
      STOPPED,  ///< The session is stopped
      STOPPING,  ///< The session is stopping
      STARTING,  ///< The session is starting
      RUNNING,  ///< The session is running
    };

    /**
     * @brief Allocate and initialize platform input state for a stream.
     *
     * @param config Configuration values to apply.
     * @param launch_session Launch session.
     * @return Allocated object or identifier, or an error value on failure.
     */
    std::shared_ptr<session_t> alloc(config_t &config, rtsp_stream::launch_session_t &launch_session);
    /**
     * @brief Start a streaming session for the supplied peer address.
     *
     * @param session Active streaming or pairing session for the request.
     * @param addr_string Addr string.
     * @return Start status.
     */
    int start(session_t &session, const std::string &addr_string);
    /**
     * @brief Stop a streaming session and prevent more packets from being queued.
     *
     * @param session Active streaming or pairing session for the request.
     */
    void stop(session_t &session);
    /**
     * @brief Wait for worker threads owned by the session to exit.
     *
     * @param session Active streaming or pairing session for the request.
     */
    void join(session_t &session);
    /**
     * @brief Platform handle returned from stream setup.
     *
     * @param session Active streaming or pairing session for the request.
     * @return Current lifecycle state for the stream session.
     */
    state_e state(session_t &session);
    /**
     * @brief Return the paired client certificate for a stream session.
     *
     * @param session Active streaming or pairing session for the request.
     * @return PEM certificate associated with the session's client.
     */
    const std::string &client_cert(session_t &session);

    /**
     * @brief Get the session's trace.
     *
     * @param session The session.
     * @return Its trace, or nullptr when it isn't traced. See session_trace.h.
     */
    std::shared_ptr<session_trace::recording_t> trace(session_t &session);
  }  // namespace session
}  // namespace stream
