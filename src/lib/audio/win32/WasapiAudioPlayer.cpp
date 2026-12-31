/*
 * Deskflow -- mouse and keyboard sharing utility
 * SPDX-FileCopyrightText: (C) 2026 Deskflow Developers
 * SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
 */

#include "audio/win32/WasapiAudioPlayer.h"

#include "audio/AudioJitterBuffer.h"
#include "base/Log.h"

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <Windows.h>

#include <audioclient.h>
#include <avrt.h>
#include <mmdeviceapi.h>
#include <mmreg.h>
#include <wrl/client.h>

#include <chrono>

using Microsoft::WRL::ComPtr;

namespace deskflow::audio {

namespace {

constexpr REFERENCE_TIME s_deviceBuffer = 200000; // 20 ms in 100 ns units
constexpr DWORD s_deviceTimeoutMs = 500;
constexpr auto s_retryDelay = std::chrono::seconds(2);

//! Tells the player when the user picks another output device
class DeviceListener : public IMMNotificationClient
{
public:
  explicit DeviceListener(std::atomic_bool &changed) : m_changed(changed)
  {
  }
  virtual ~DeviceListener() = default;

  ULONG STDMETHODCALLTYPE AddRef() override
  {
    return ++m_references;
  }

  // owned by the playback thread, so not deleted here
  ULONG STDMETHODCALLTYPE Release() override
  {
    return --m_references;
  }

  HRESULT STDMETHODCALLTYPE QueryInterface(REFIID id, void **object) override
  {
    if (id == __uuidof(IUnknown) || id == __uuidof(IMMNotificationClient)) {
      *object = static_cast<IMMNotificationClient *>(this);
      AddRef();
      return S_OK;
    }
    *object = nullptr;
    return E_NOINTERFACE;
  }

  HRESULT STDMETHODCALLTYPE OnDefaultDeviceChanged(EDataFlow flow, ERole role, LPCWSTR) override
  {
    if (flow == eRender && role == eConsole) {
      m_changed = true;
    }
    return S_OK;
  }

  HRESULT STDMETHODCALLTYPE OnDeviceStateChanged(LPCWSTR, DWORD) override
  {
    return S_OK;
  }

  HRESULT STDMETHODCALLTYPE OnDeviceAdded(LPCWSTR) override
  {
    return S_OK;
  }

  HRESULT STDMETHODCALLTYPE OnDeviceRemoved(LPCWSTR) override
  {
    return S_OK;
  }

  HRESULT STDMETHODCALLTYPE OnPropertyValueChanged(LPCWSTR, const PROPERTYKEY) override
  {
    return S_OK;
  }

private:
  std::atomic_bool &m_changed;
  std::atomic<ULONG> m_references = 1;
};

class EventHandle
{
public:
  EventHandle() : m_handle(CreateEventW(nullptr, FALSE, FALSE, nullptr))
  {
  }
  EventHandle(const EventHandle &) = delete;
  EventHandle &operator=(const EventHandle &) = delete;
  ~EventHandle()
  {
    if (m_handle != nullptr) {
      CloseHandle(m_handle);
    }
  }
  HANDLE get() const
  {
    return m_handle;
  }

private:
  HANDLE m_handle;
};

bool failed(HRESULT result, const char *what)
{
  if (SUCCEEDED(result)) {
    return false;
  }
  LOG_WARN("audio playback: %s failed, error 0x%08lx", what, static_cast<unsigned long>(result));
  return true;
}

} // namespace

WasapiAudioPlayer::WasapiAudioPlayer() : m_thread([this] { run(); })
{
}

WasapiAudioPlayer::~WasapiAudioPlayer()
{
  {
    std::scoped_lock lock{m_mutex};
    m_stop = true;
  }
  m_wake.notify_all();
  m_thread.join();
}

void WasapiAudioPlayer::play(const AudioPacket &packet)
{
  if (!packet.isValid()) {
    return;
  }

  {
    std::scoped_lock lock{m_mutex};
    if (!m_buffer || m_buffer->sampleRate() != packet.sampleRate || m_buffer->channels() != packet.channels) {
      m_buffer = std::make_shared<AudioJitterBuffer>(packet.sampleRate, packet.channels);
    }
    m_buffer->push(packet);
    m_hasNewAudio = true;
  }
  m_wake.notify_all();
}

std::shared_ptr<AudioJitterBuffer> WasapiAudioPlayer::waitForAudio()
{
  std::unique_lock lock{m_mutex};
  m_wake.wait(lock, [this] { return m_stop || (m_hasNewAudio && !m_buffer->isIdle()); });
  m_hasNewAudio = false;
  return m_buffer;
}

bool WasapiAudioPlayer::isCurrent(const std::shared_ptr<AudioJitterBuffer> &buffer)
{
  std::scoped_lock lock{m_mutex};
  return m_buffer == buffer;
}

void WasapiAudioPlayer::run()
{
  if (failed(CoInitializeEx(nullptr, COINIT_MULTITHREADED), "starting COM")) {
    return;
  }

  {
    ComPtr<IMMDeviceEnumerator> enumerator;
    const auto result = CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, IID_PPV_ARGS(&enumerator));
    if (!failed(result, "finding audio devices")) {
      DeviceListener listener(m_deviceChanged);
      const bool listening = !failed(enumerator->RegisterEndpointNotificationCallback(&listener), "watching devices");

      while (!m_stop) {
        const auto buffer = waitForAudio();
        if (m_stop) {
          break;
        }
        if (!render(enumerator.Get(), buffer)) {
          // there may be no output device right now, try again later
          std::unique_lock lock{m_mutex};
          m_wake.wait_for(lock, s_retryDelay, [this] { return m_stop.load(); });
        }
      }

      if (listening) {
        enumerator->UnregisterEndpointNotificationCallback(&listener);
      }
    }
  }

  CoUninitialize();
}

//! Play until the sound ends or the device changes, returns false on errors
bool WasapiAudioPlayer::render(IMMDeviceEnumerator *enumerator, const std::shared_ptr<AudioJitterBuffer> &buffer)
{
  m_deviceChanged = false;

  ComPtr<IMMDevice> device;
  if (failed(enumerator->GetDefaultAudioEndpoint(eRender, eConsole, &device), "opening the default output")) {
    return false;
  }

  ComPtr<IAudioClient> client;
  if (failed(device->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr, &client), "activating the output")) {
    return false;
  }

  WAVEFORMATEX format{};
  format.wFormatTag = WAVE_FORMAT_IEEE_FLOAT;
  format.nChannels = static_cast<WORD>(buffer->channels());
  format.nSamplesPerSec = buffer->sampleRate();
  format.wBitsPerSample = 32;
  format.nBlockAlign = static_cast<WORD>(format.nChannels * sizeof(float));
  format.nAvgBytesPerSec = format.nSamplesPerSec * format.nBlockAlign;

  // let Windows convert to whatever rate and layout the device uses
  constexpr DWORD flags =
      AUDCLNT_STREAMFLAGS_EVENTCALLBACK | AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM | AUDCLNT_STREAMFLAGS_SRC_DEFAULT_QUALITY;
  if (failed(
          client->Initialize(AUDCLNT_SHAREMODE_SHARED, flags, s_deviceBuffer, 0, &format, nullptr),
          "setting up the output"
      )) {
    return false;
  }

  EventHandle ready;
  UINT32 deviceFrames = 0;
  ComPtr<IAudioRenderClient> renderer;
  if (failed(client->SetEventHandle(ready.get()), "setting the output event") ||
      failed(client->GetBufferSize(&deviceFrames), "reading the output size") ||
      failed(client->GetService(IID_PPV_ARGS(&renderer)), "opening the output stream")) {
    return false;
  }

  DWORD taskIndex = 0;
  const HANDLE task = AvSetMmThreadCharacteristicsW(L"Pro Audio", &taskIndex);

  const auto fill = [&] {
    UINT32 queued = 0;
    if (const auto result = client->GetCurrentPadding(&queued); FAILED(result)) {
      return result;
    }
    const UINT32 frames = deviceFrames - queued;
    if (frames == 0) {
      return S_OK;
    }
    BYTE *data = nullptr;
    if (const auto result = renderer->GetBuffer(frames, &data); FAILED(result)) {
      return result;
    }
    buffer->pull(reinterpret_cast<float *>(data), frames);
    return renderer->ReleaseBuffer(frames, 0);
  };

  LOG_INFO("playing audio from client at %u Hz", buffer->sampleRate());

  HRESULT result = fill();
  if (SUCCEEDED(result)) {
    result = client->Start();
  }
  bool timedOut = false;
  while (SUCCEEDED(result) && !timedOut && !m_stop && !m_deviceChanged && !buffer->isIdle() && isCurrent(buffer)) {
    timedOut = WaitForSingleObject(ready.get(), s_deviceTimeoutMs) != WAIT_OBJECT_0;
    if (!timedOut) {
      result = fill();
    }
  }
  client->Stop();

  if (task != nullptr) {
    AvRevertMmThreadCharacteristics(task);
  }

  LOG_DEBUG(
      "audio playback paused, reserve %.0f ms, interruptions: %u", buffer->targetMs(),
      static_cast<unsigned>(buffer->underruns())
  );

  // unplugging the device is expected, the next packet opens the new default
  if (result == AUDCLNT_E_DEVICE_INVALIDATED) {
    return true;
  }
  return !timedOut && !failed(result, "playing audio");
}

} // namespace deskflow::audio
