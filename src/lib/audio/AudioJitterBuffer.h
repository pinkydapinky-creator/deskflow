/*
 * Deskflow -- mouse and keyboard sharing utility
 * SPDX-FileCopyrightText: (C) 2026 Deskflow Developers
 * SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
 */

#pragma once

#include "audio/Audio.h"

#include <cstddef>
#include <cstdint>
#include <mutex>
#include <vector>

namespace deskflow::audio {

//! Smooths out network timing between the capture and playback devices
/*!
Packets arrive in bursts, and the two sound cards never run at exactly the
same speed. This keeps a small reserve of audio, resamples by a fraction of a
percent to hold the reserve steady, and grows the reserve when the network
proves too uneven for it. Safe to push and pull from different threads.
*/
class AudioJitterBuffer
{
public:
  AudioJitterBuffer(uint32_t sampleRate, uint32_t channels);

  //! Add a packet, which must match the format of this buffer
  void push(const AudioPacket &packet);

  //! Fill \p out with \p frames interleaved frames, silence if none are ready
  void pull(float *out, size_t frames);

  //! True when nothing has arrived for a while
  bool isIdle() const;

  //! Audio waiting to be played, in milliseconds
  double bufferedMs() const;

  //! Current size of the reserve, in milliseconds
  double targetMs() const;

  //! How many times playback ran dry in the middle of a sound
  size_t underruns() const;

  uint32_t sampleRate() const
  {
    return m_sampleRate;
  }

  uint32_t channels() const
  {
    return m_channels;
  }

private:
  size_t toFrames(double ms) const;
  size_t level() const;
  void drop(size_t frames);
  void trimTo(size_t level);
  void startPlaying();
  void handleUnderrun();
  void updateRatio(size_t frames);
  void renderFrame(float *out);

  const uint32_t m_sampleRate;
  const uint32_t m_channels;

  mutable std::mutex m_mutex;
  std::vector<float> m_ring;
  size_t m_capacity = 0;
  size_t m_head = 0;
  size_t m_count = 0;

  bool m_playing = false;
  size_t m_target = 0;
  double m_averageLevel = 0.0;
  double m_ratio = 1.0;
  double m_phase = 0.0;

  size_t m_fadeIn = 0;
  size_t m_silentFrames = 0;
  size_t m_steadyFrames = 0;
  size_t m_framesSincePush = 0;
  size_t m_underruns = 0;
};

} // namespace deskflow::audio
