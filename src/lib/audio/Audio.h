/*
 * Deskflow -- mouse and keyboard sharing utility
 * SPDX-FileCopyrightText: (C) 2026 Deskflow Developers
 * SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
 */

#pragma once

#include <cstdint>
#include <functional>
#include <memory>
#include <string>

namespace deskflow::audio {

//! A block of interleaved signed 16 bit little endian PCM
struct AudioPacket
{
  uint32_t sampleRate = 0;
  uint8_t channels = 0;
  std::string pcm;

  //! Number of sample frames, only meaningful when isValid()
  size_t frames() const;

  //! Check a packet that came from the network before using it
  bool isValid() const;
};

//! Captures the sound that this computer is playing
class IAudioCapture
{
public:
  virtual ~IAudioCapture() = default;
};

//! Plays audio packets on the default output device of this computer
class IAudioPlayer
{
public:
  virtual ~IAudioPlayer() = default;

  //! Queue a packet, never blocks on the audio device
  virtual void play(const AudioPacket &packet) = 0;
};

using AudioCaptureCallback = std::function<void(AudioPacket &&)>;

//! True when this platform can capture its own sound
bool isCaptureSupported();

//! True when this platform can play the sound of another computer
bool isPlaybackSupported();

//! Start capturing until the returned object is destroyed
/*!
The \p callback runs on an internal thread. It is never called once the
returned object has been destroyed. Returns null when not supported.
*/
std::unique_ptr<IAudioCapture> startCapture(AudioCaptureCallback callback);

//! Create a player, returns null when not supported
std::unique_ptr<IAudioPlayer> createPlayer();

} // namespace deskflow::audio
