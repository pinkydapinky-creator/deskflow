/*
 * Deskflow -- mouse and keyboard sharing utility
 * SPDX-FileCopyrightText: (C) 2026 Deskflow Developers
 * SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
 */

#pragma once

#include "audio/Audio.h"

#include <memory>

namespace deskflow::audio {

//! Captures all the sound of a Mac with a Core Audio tap, no driver needed
/*!
The Mac speakers are silent while the capture runs, and come back as soon as
it ends. macOS asks the user for permission the first time.
*/
class OSXAudioCapture : public IAudioCapture
{
public:
  explicit OSXAudioCapture(AudioCaptureCallback callback);
  OSXAudioCapture(OSXAudioCapture const &) = delete;
  OSXAudioCapture(OSXAudioCapture &&) = delete;
  ~OSXAudioCapture() override;

  OSXAudioCapture &operator=(OSXAudioCapture const &) = delete;
  OSXAudioCapture &operator=(OSXAudioCapture &&) = delete;

  static bool isSupported();

private:
  class Session;
  std::shared_ptr<Session> m_session;
};

} // namespace deskflow::audio
