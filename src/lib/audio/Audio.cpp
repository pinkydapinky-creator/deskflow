/*
 * Deskflow -- mouse and keyboard sharing utility
 * SPDX-FileCopyrightText: (C) 2026 Deskflow Developers
 * SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
 */

#include "audio/Audio.h"

#if defined(_WIN32)
#include "audio/win32/WasapiAudioPlayer.h"
#elif defined(__APPLE__)
#include "audio/macos/OSXAudioCapture.h"
#endif

namespace deskflow::audio {

namespace {
constexpr uint32_t s_minSampleRate = 8000;
constexpr uint32_t s_maxSampleRate = 192000;
constexpr uint8_t s_maxChannels = 2;
constexpr size_t s_bytesPerSample = 2;
} // namespace

size_t AudioPacket::frames() const
{
  return channels == 0 ? 0 : pcm.size() / (s_bytesPerSample * channels);
}

bool AudioPacket::isValid() const
{
  if (sampleRate < s_minSampleRate || sampleRate > s_maxSampleRate) {
    return false;
  }
  if (channels == 0 || channels > s_maxChannels) {
    return false;
  }
  // more than a second in one packet is not live audio
  return !pcm.empty() && pcm.size() % (s_bytesPerSample * channels) == 0 && frames() <= sampleRate;
}

bool isCaptureSupported()
{
#if defined(__APPLE__)
  return OSXAudioCapture::isSupported();
#else
  return false;
#endif
}

bool isPlaybackSupported()
{
#if defined(_WIN32)
  return true;
#else
  return false;
#endif
}

std::unique_ptr<IAudioCapture> startCapture([[maybe_unused]] AudioCaptureCallback callback)
{
#if defined(__APPLE__)
  if (isCaptureSupported()) {
    return std::make_unique<OSXAudioCapture>(std::move(callback));
  }
#endif
  return nullptr;
}

std::unique_ptr<IAudioPlayer> createPlayer()
{
#if defined(_WIN32)
  return std::make_unique<WasapiAudioPlayer>();
#else
  return nullptr;
#endif
}

} // namespace deskflow::audio
