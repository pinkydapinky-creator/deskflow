/*
 * Deskflow -- mouse and keyboard sharing utility
 * SPDX-FileCopyrightText: (C) 2026 Deskflow Developers
 * SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
 */

#include "audio/AudioJitterBuffer.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <numbers>

namespace deskflow::audio {

namespace {

constexpr double s_initialTargetMs = 50.0;
constexpr double s_minTargetMs = 40.0;
constexpr double s_maxTargetMs = 150.0;
constexpr double s_targetGrowMs = 10.0;
constexpr double s_targetShrinkMs = 5.0;
constexpr double s_shrinkAfterMs = 30000.0;
constexpr double s_maxExcessMs = 100.0;
constexpr double s_idleAfterMs = 2000.0;
constexpr double s_endOfSoundMs = 100.0;

// a change of pitch below 0.5% is not noticeable
constexpr double s_maxCorrection = 0.005;
constexpr double s_correctionPerSecond = 0.1;

constexpr size_t s_fadeFrames = 64;
constexpr size_t s_taps = 32;
constexpr size_t s_phases = 256;

using FilterTable = std::array<std::array<float, s_taps>, s_phases + 1>;

//! Windowed sinc filters that delay by a fraction of a frame
FilterTable makeFilterTable()
{
  using std::numbers::pi;
  constexpr auto center = static_cast<double>(s_taps / 2 - 1);
  FilterTable table{};
  for (size_t phase = 0; phase <= s_phases; ++phase) {
    const double offset = center + static_cast<double>(phase) / s_phases;
    double sum = 0.0;
    std::array<double, s_taps> taps{};
    for (size_t i = 0; i < s_taps; ++i) {
      const double x = static_cast<double>(i) - offset;
      const double sinc = std::abs(x) < 1e-9 ? 1.0 : std::sin(pi * x) / (pi * x);
      const double w = x / (s_taps / 2.0);
      const double window = std::abs(w) >= 1.0 ? 0.0 : 0.42 + 0.5 * std::cos(pi * w) + 0.08 * std::cos(2.0 * pi * w);
      taps[i] = sinc * window;
      sum += taps[i];
    }
    for (size_t i = 0; i < s_taps; ++i) {
      table[phase][i] = static_cast<float>(taps[i] / sum);
    }
  }
  return table;
}

const FilterTable &filterTable()
{
  static const FilterTable table = makeFilterTable();
  return table;
}

} // namespace

AudioJitterBuffer::AudioJitterBuffer(uint32_t sampleRate, uint32_t channels)
    : m_sampleRate(sampleRate),
      m_channels(channels),
      m_capacity(static_cast<size_t>(sampleRate) * 2),
      m_target(toFrames(s_initialTargetMs))
{
  m_ring.resize(m_capacity * m_channels);
  (void)filterTable();
}

void AudioJitterBuffer::push(const AudioPacket &packet)
{
  const size_t frames = packet.frames();
  std::scoped_lock lock{m_mutex};
  m_framesSincePush = 0;

  if (m_count + frames > m_capacity) {
    drop(m_count + frames - m_capacity);
  }

  const auto *bytes = reinterpret_cast<const uint8_t *>(packet.pcm.data());
  for (size_t frame = 0; frame < frames; ++frame) {
    const size_t slot = (m_head + m_count) % m_capacity;
    for (size_t channel = 0; channel < m_channels; ++channel) {
      const auto sample = static_cast<int16_t>(static_cast<uint16_t>(bytes[0] | (bytes[1] << 8)));
      m_ring[slot * m_channels + channel] = static_cast<float>(sample) / 32768.0F;
      bytes += 2;
    }
    ++m_count;
  }

  // late audio that piles up would turn into a permanent delay
  if (m_playing && level() > m_target + toFrames(s_maxExcessMs)) {
    trimTo(m_target);
    m_averageLevel = static_cast<double>(m_target);
    m_fadeIn = 0;
  }
}

void AudioJitterBuffer::pull(float *out, size_t frames)
{
  std::scoped_lock lock{m_mutex};
  m_framesSincePush += frames;

  if (!m_playing && level() >= m_target) {
    startPlaying();
  }

  size_t rendered = 0;
  if (m_playing) {
    updateRatio(frames);

    const auto available = static_cast<size_t>(std::max(0.0, (static_cast<double>(level()) - m_phase) / m_ratio));
    const bool runsDry = available < frames;
    const size_t playable = std::min(available, frames);
    const size_t fadeOut = runsDry ? std::min(playable, s_fadeFrames) : 0;

    for (; rendered < playable; ++rendered) {
      float *frame = out + rendered * m_channels;
      renderFrame(frame);

      float gain = 1.0F;
      if (m_fadeIn < s_fadeFrames) {
        gain = static_cast<float>(++m_fadeIn) / s_fadeFrames;
      }
      if (const size_t left = playable - rendered; left <= fadeOut) {
        gain *= static_cast<float>(left - 1) / static_cast<float>(fadeOut);
      }
      for (size_t channel = 0; channel < m_channels; ++channel) {
        frame[channel] *= gain;
      }
    }

    if (runsDry) {
      handleUnderrun();
    }
  }

  std::fill(out + rendered * m_channels, out + frames * m_channels, 0.0F);

  if (!m_playing && m_framesSincePush > toFrames(s_idleAfterMs)) {
    drop(m_count);
  }
}

bool AudioJitterBuffer::isIdle() const
{
  std::scoped_lock lock{m_mutex};
  return !m_playing && m_framesSincePush > toFrames(s_idleAfterMs);
}

double AudioJitterBuffer::bufferedMs() const
{
  std::scoped_lock lock{m_mutex};
  return 1000.0 * static_cast<double>(level()) / m_sampleRate;
}

double AudioJitterBuffer::targetMs() const
{
  std::scoped_lock lock{m_mutex};
  return 1000.0 * static_cast<double>(m_target) / m_sampleRate;
}

size_t AudioJitterBuffer::underruns() const
{
  std::scoped_lock lock{m_mutex};
  return m_underruns;
}

size_t AudioJitterBuffer::toFrames(double ms) const
{
  return static_cast<size_t>(ms * m_sampleRate / 1000.0);
}

//! Frames that can be played, the filter needs to see a few more than that
size_t AudioJitterBuffer::level() const
{
  return m_count > s_taps ? m_count - s_taps : 0;
}

void AudioJitterBuffer::drop(size_t frames)
{
  frames = std::min(frames, m_count);
  m_head = (m_head + frames) % m_capacity;
  m_count -= frames;
}

void AudioJitterBuffer::trimTo(size_t wanted)
{
  if (const size_t current = level(); current > wanted) {
    drop(current - wanted);
  }
}

void AudioJitterBuffer::startPlaying()
{
  trimTo(m_target);
  m_playing = true;
  m_averageLevel = static_cast<double>(m_target);
  m_ratio = 1.0;
  m_phase = 0.0;
  m_fadeIn = 0;
  m_silentFrames = 0;
  m_steadyFrames = 0;
}

void AudioJitterBuffer::handleUnderrun()
{
  m_playing = false;

  // the sender goes quiet after a stretch of silence, that is not a problem
  if (m_silentFrames >= toFrames(s_endOfSoundMs)) {
    return;
  }

  ++m_underruns;
  m_target = std::min(m_target + toFrames(s_targetGrowMs), toFrames(s_maxTargetMs));
}

void AudioJitterBuffer::updateRatio(size_t frames)
{
  // average over about a second, so single packets do not matter
  const double weight = std::min(1.0, static_cast<double>(frames) / m_sampleRate);
  m_averageLevel += (static_cast<double>(level()) - m_averageLevel) * weight;

  const double excessSeconds = (m_averageLevel - static_cast<double>(m_target)) / m_sampleRate;
  m_ratio = 1.0 + std::clamp(excessSeconds * s_correctionPerSecond, -s_maxCorrection, s_maxCorrection);

  m_steadyFrames += frames;
  if (m_steadyFrames >= toFrames(s_shrinkAfterMs)) {
    m_steadyFrames = 0;
    const size_t step = toFrames(s_targetShrinkMs);
    m_target = std::max(m_target - std::min(step, m_target), toFrames(s_minTargetMs));
  }
}

void AudioJitterBuffer::renderFrame(float *out)
{
  const double position = m_phase * s_phases;
  const auto index = std::min(static_cast<size_t>(position), s_phases - 1);
  const auto blend = static_cast<float>(position - static_cast<double>(index));
  const auto &a = filterTable()[index];
  const auto &b = filterTable()[index + 1];

  std::fill(out, out + m_channels, 0.0F);
  for (size_t tap = 0; tap < s_taps; ++tap) {
    const float coefficient = a[tap] + (b[tap] - a[tap]) * blend;
    const float *frame = &m_ring[((m_head + tap) % m_capacity) * m_channels];
    for (size_t channel = 0; channel < m_channels; ++channel) {
      out[channel] += frame[channel] * coefficient;
    }
  }

  const float *current = &m_ring[((m_head + s_taps / 2 - 1) % m_capacity) * m_channels];
  const bool silent = std::all_of(current, current + m_channels, [](float sample) { return sample == 0.0F; });
  m_silentFrames = silent ? m_silentFrames + 1 : 0;

  m_phase += m_ratio;
  const auto whole = static_cast<size_t>(m_phase);
  m_phase -= static_cast<double>(whole);
  drop(whole);
}

} // namespace deskflow::audio
