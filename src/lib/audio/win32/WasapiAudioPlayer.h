/*
 * Deskflow -- mouse and keyboard sharing utility
 * SPDX-FileCopyrightText: (C) 2026 Deskflow Developers
 * SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
 */

#pragma once

#include "audio/Audio.h"

#include <atomic>
#include <condition_variable>
#include <memory>
#include <mutex>
#include <thread>

struct IMMDeviceEnumerator;

namespace deskflow::audio {

class AudioJitterBuffer;

//! Plays audio on the default Windows output device, following it when it changes
class WasapiAudioPlayer : public IAudioPlayer
{
public:
  WasapiAudioPlayer();
  WasapiAudioPlayer(WasapiAudioPlayer const &) = delete;
  WasapiAudioPlayer(WasapiAudioPlayer &&) = delete;
  ~WasapiAudioPlayer() override;

  WasapiAudioPlayer &operator=(WasapiAudioPlayer const &) = delete;
  WasapiAudioPlayer &operator=(WasapiAudioPlayer &&) = delete;

  void play(const AudioPacket &packet) override;

private:
  void run();
  std::shared_ptr<AudioJitterBuffer> waitForAudio();
  bool render(IMMDeviceEnumerator *enumerator, const std::shared_ptr<AudioJitterBuffer> &buffer);
  bool isCurrent(const std::shared_ptr<AudioJitterBuffer> &buffer);

  std::mutex m_mutex;
  std::condition_variable m_wake;
  std::shared_ptr<AudioJitterBuffer> m_buffer;
  bool m_hasNewAudio = false;
  std::atomic_bool m_stop = false;
  std::atomic_bool m_deviceChanged = false;
  std::thread m_thread;
};

} // namespace deskflow::audio
