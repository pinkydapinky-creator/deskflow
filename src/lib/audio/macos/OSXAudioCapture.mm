/*
 * Deskflow -- mouse and keyboard sharing utility
 * SPDX-FileCopyrightText: (C) 2026 Deskflow Developers
 * SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
 */

#include "audio/macos/OSXAudioCapture.h"

#include "base/Log.h"

#import <CoreAudio/AudioHardwareTapping.h>
#import <CoreAudio/CATapDescription.h>
#import <CoreAudio/CoreAudio.h>
#import <Foundation/Foundation.h>

#include <algorithm>
#include <cmath>
#include <mutex>

namespace deskflow::audio {

namespace {

constexpr AudioObjectPropertyAddress s_defaultOutput = {
    kAudioHardwarePropertyDefaultOutputDevice, kAudioObjectPropertyScopeGlobal, kAudioObjectPropertyElementMain
};
constexpr AudioObjectPropertyAddress s_tapFormat = {
    kAudioTapPropertyFormat, kAudioObjectPropertyScopeGlobal, kAudioObjectPropertyElementMain
};

bool failed(OSStatus status, const char *what)
{
  if (status == noErr) {
    return false;
  }
  LOG_WARN("audio capture: %s failed, error %d", what, static_cast<int>(status));
  return true;
}

//! Core Audio can block for up to a minute on the permission prompt
/*!
All setup and cleanup runs here, in order, so that the prompt never stops the
mouse and keyboard.
*/
dispatch_queue_t controlQueue()
{
  static dispatch_queue_t queue = dispatch_queue_create("org.deskflow.audio.control", DISPATCH_QUEUE_SERIAL);
  return queue;
}

} // namespace

class OSXAudioCapture::Session : public std::enable_shared_from_this<OSXAudioCapture::Session>
{
public:
  explicit Session(AudioCaptureCallback callback)
      : m_callback(std::move(callback)),
        m_ioQueue(dispatch_queue_create(
            "org.deskflow.audio.io",
            dispatch_queue_attr_make_with_qos_class(DISPATCH_QUEUE_SERIAL, QOS_CLASS_USER_INTERACTIVE, 0)
        ))
  {
  }

  void start()
  {
    auto self = shared_from_this();
    dispatch_async(controlQueue(), ^{
      if (!self->isActive()) {
        return;
      }
      self->watchDefaultOutput();
      self->open();
    });
  }

  //! After this returns the callback is never called again
  void stop()
  {
    {
      std::scoped_lock lock{m_mutex};
      m_callback = nullptr;
    }
    auto self = shared_from_this();
    dispatch_async(controlQueue(), ^{
      self->unwatchDefaultOutput();
      self->close();
    });
  }

private:
  bool isActive()
  {
    std::scoped_lock lock{m_mutex};
    return static_cast<bool>(m_callback);
  }

  void watchDefaultOutput()
  {
    std::weak_ptr<Session> weak = weak_from_this();
    m_listener = ^(UInt32, const AudioObjectPropertyAddress *) {
      auto self = weak.lock();
      if (self && self->isActive()) {
        LOG_DEBUG("audio capture: default output changed, restarting");
        self->close();
        self->open();
      }
    };
    failed(
        AudioObjectAddPropertyListenerBlock(kAudioObjectSystemObject, &s_defaultOutput, controlQueue(), m_listener),
        "watching the default output"
    );
  }

  void unwatchDefaultOutput()
  {
    if (m_listener != nil) {
      AudioObjectRemovePropertyListenerBlock(kAudioObjectSystemObject, &s_defaultOutput, controlQueue(), m_listener);
      m_listener = nil;
    }
  }

  void open()
  {
    if (@available(macOS 14.2, *)) {
      if (!createDevice()) {
        close();
      }
    }
  }

  bool createDevice() API_AVAILABLE(macos(14.2))
  {
    CATapDescription *description = [[CATapDescription alloc] initStereoGlobalTapButExcludeProcesses:@[]];
    [description setName:@"Deskflow"];
    [description setPrivate:YES];
    // the sound moves to the server, and returns here if this process ends
    [description setMuteBehavior:CATapMutedWhenTapped];

    if (failed(AudioHardwareCreateProcessTap(description, &m_tap), "creating the tap")) {
      m_tap = kAudioObjectUnknown;
      return false;
    }

    UInt32 size = sizeof(m_format);
    if (failed(AudioObjectGetPropertyData(m_tap, &s_tapFormat, 0, nullptr, &size, &m_format), "reading the format")) {
      return false;
    }
    const bool isFloat = m_format.mFormatID == kAudioFormatLinearPCM &&
                         (m_format.mFormatFlags & kAudioFormatFlagIsFloat) != 0 && m_format.mBitsPerChannel == 32;
    if (!isFloat || m_format.mChannelsPerFrame == 0) {
      LOG_WARN("audio capture: unexpected sample format");
      return false;
    }

    NSDictionary *properties = @{
      @kAudioAggregateDeviceNameKey : @"Deskflow",
      @kAudioAggregateDeviceUIDKey : [[NSUUID UUID] UUIDString],
      @kAudioAggregateDeviceIsPrivateKey : @YES,
      @kAudioAggregateDeviceTapAutoStartKey : @NO,
      @kAudioAggregateDeviceTapListKey : @[ @{
        @kAudioSubTapUIDKey : [[description UUID] UUIDString],
        @kAudioSubTapDriftCompensationKey : @YES,
      } ],
    };
    if (failed(
            AudioHardwareCreateAggregateDevice((__bridge CFDictionaryRef)properties, &m_device), "creating the device"
        )) {
      m_device = kAudioObjectUnknown;
      return false;
    }

    // this is where macOS asks for permission the first time
    std::weak_ptr<Session> weak = weak_from_this();
    const auto status = AudioDeviceCreateIOProcIDWithBlock(
        &m_ioProc, m_device, m_ioQueue,
        ^(const AudioTimeStamp *, const AudioBufferList *input, const AudioTimeStamp *, AudioBufferList *,
          const AudioTimeStamp *) {
          if (auto self = weak.lock()) {
            self->handleInput(input);
          }
        }
    );
    if (failed(status, "requesting access to the system sound")) {
      m_ioProc = nullptr;
      return false;
    }
    if (failed(AudioDeviceStart(m_device, m_ioProc), "starting")) {
      return false;
    }

    LOG_INFO("sending the sound of this computer to the server at %.0f Hz", m_format.mSampleRate);
    return true;
  }

  void close()
  {
    if (m_ioProc != nullptr) {
      AudioDeviceStop(m_device, m_ioProc);
      AudioDeviceDestroyIOProcID(m_device, m_ioProc);
      m_ioProc = nullptr;
      // wait for a callback that is still running
      dispatch_sync(
          m_ioQueue,
          ^{
          }
      );
    }
    if (m_device != kAudioObjectUnknown) {
      AudioHardwareDestroyAggregateDevice(m_device);
      m_device = kAudioObjectUnknown;
    }
    if (m_tap != kAudioObjectUnknown) {
      if (@available(macOS 14.2, *)) {
        AudioHardwareDestroyProcessTap(m_tap);
      }
      m_tap = kAudioObjectUnknown;
    }
    m_silentFrames = 0;
  }

  void handleInput(const AudioBufferList *input)
  {
    if (input == nullptr || input->mNumberBuffers == 0 || input->mBuffers[0].mData == nullptr) {
      return;
    }

    // one buffer holds all channels, unless the format has one buffer for each
    const AudioBuffer &first = input->mBuffers[0];
    const UInt32 stride = std::max<UInt32>(first.mNumberChannels, 1);
    const bool split = input->mNumberBuffers > 1 && stride == 1 && input->mBuffers[1].mData != nullptr;
    const auto *left = static_cast<const float *>(first.mData);
    const auto *right = split ? static_cast<const float *>(input->mBuffers[1].mData) : left + (stride > 1 ? 1 : 0);
    const size_t frames = first.mDataByteSize / (sizeof(float) * stride);

    AudioPacket packet;
    packet.sampleRate = static_cast<uint32_t>(std::lround(m_format.mSampleRate));
    packet.channels = 2;
    packet.pcm.resize(frames * 4);

    bool silent = true;
    auto *out = reinterpret_cast<uint8_t *>(packet.pcm.data());
    const auto append = [&out, &silent](float value) {
      const auto sample = static_cast<int16_t>(std::lround(std::clamp(value, -1.0F, 1.0F) * 32767.0F));
      const auto bits = static_cast<uint16_t>(sample);
      silent = silent && sample == 0;
      *out++ = static_cast<uint8_t>(bits & 0xff);
      *out++ = static_cast<uint8_t>(bits >> 8);
    };
    for (size_t frame = 0; frame < frames; ++frame) {
      append(left[frame * stride]);
      append(right[frame * stride]);
    }

    // stop using the network after a second without sound
    m_silentFrames = silent ? m_silentFrames + frames : 0;
    if (frames == 0 || m_silentFrames > packet.sampleRate) {
      return;
    }

    std::scoped_lock lock{m_mutex};
    if (m_callback) {
      m_callback(std::move(packet));
    }
  }

  std::mutex m_mutex;
  AudioCaptureCallback m_callback;
  dispatch_queue_t m_ioQueue;
  AudioObjectPropertyListenerBlock m_listener = nil;
  AudioObjectID m_tap = kAudioObjectUnknown;
  AudioObjectID m_device = kAudioObjectUnknown;
  AudioDeviceIOProcID m_ioProc = nullptr;
  AudioStreamBasicDescription m_format{};
  // start out quiet, so that nothing is sent until there is sound
  size_t m_silentFrames = 0;
};

OSXAudioCapture::OSXAudioCapture(AudioCaptureCallback callback)
    : m_session(std::make_shared<Session>(std::move(callback)))
{
  m_session->start();
}

OSXAudioCapture::~OSXAudioCapture()
{
  m_session->stop();
}

bool OSXAudioCapture::isSupported()
{
  if (@available(macOS 14.2, *)) {
    return true;
  }
  return false;
}

} // namespace deskflow::audio
