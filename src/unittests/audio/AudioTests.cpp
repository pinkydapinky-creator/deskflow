/*
 * Deskflow -- mouse and keyboard sharing utility
 * SPDX-FileCopyrightText: (C) 2026 Deskflow Developers
 * SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
 */

#include "AudioTests.h"

#include "audio/AudioJitterBuffer.h"

#include <QTest>

#include <algorithm>
#include <cmath>
#include <numbers>
#include <vector>

using namespace deskflow::audio;

namespace {

constexpr uint32_t kRate = 48000;
constexpr double kAmplitude = 0.5;

//! Makes a continuous 1 kHz stereo tone, one packet at a time
class Tone
{
public:
  AudioPacket next(size_t frames, double amplitude = kAmplitude)
  {
    AudioPacket packet;
    packet.sampleRate = kRate;
    packet.channels = 2;
    for (size_t i = 0; i < frames; ++i) {
      const double value =
          amplitude * std::sin(2.0 * std::numbers::pi * 1000.0 * static_cast<double>(m_frame++) / kRate);
      const auto bits = static_cast<uint16_t>(static_cast<int16_t>(std::lround(value * 32767.0)));
      for (int channel = 0; channel < 2; ++channel) {
        packet.pcm.push_back(static_cast<char>(bits & 0xff));
        packet.pcm.push_back(static_cast<char>(bits >> 8));
      }
    }
    return packet;
  }

private:
  size_t m_frame = 0;
};

double peak(const std::vector<float> &samples)
{
  double result = 0.0;
  for (const float sample : samples) {
    result = std::max(result, std::abs(static_cast<double>(sample)));
  }
  return result;
}

} // namespace

void AudioTests::isValid_data()
{
  QTest::addColumn<uint>("rate");
  QTest::addColumn<int>("channels");
  QTest::addColumn<int>("bytes");
  QTest::addColumn<bool>("expected");

  QTest::newRow("stereo") << 48000U << 2 << 1920 << true;
  QTest::newRow("mono") << 44100U << 1 << 882 << true;
  QTest::newRow("empty") << 48000U << 2 << 0 << false;
  QTest::newRow("no channels") << 48000U << 0 << 1920 << false;
  QTest::newRow("too many channels") << 48000U << 6 << 1920 << false;
  QTest::newRow("no rate") << 0U << 2 << 1920 << false;
  QTest::newRow("huge rate") << 4000000000U << 2 << 1920 << false;
  QTest::newRow("partial frame") << 48000U << 2 << 1921 << false;
  QTest::newRow("too long") << 8000U << 1 << 16002 << false;
}

void AudioTests::isValid()
{
  QFETCH(uint, rate);
  QFETCH(int, channels);
  QFETCH(int, bytes);
  QFETCH(bool, expected);

  const AudioPacket packet{rate, static_cast<uint8_t>(channels), std::string(static_cast<size_t>(bytes), 'a')};
  QCOMPARE(packet.isValid(), expected);
}

void AudioTests::pull_beforeTarget_isSilent()
{
  AudioJitterBuffer buffer(kRate, 2);
  Tone tone;
  buffer.push(tone.next(480));

  std::vector<float> out(960, 1.0F);
  buffer.pull(out.data(), 480);
  QCOMPARE(peak(out), 0.0);
  QCOMPARE(buffer.underruns(), static_cast<size_t>(0));
}

void AudioTests::pull_steadyStream_keepsToneIntact()
{
  AudioJitterBuffer buffer(kRate, 2);
  Tone tone;
  for (int i = 0; i < 8; ++i) {
    buffer.push(tone.next(480));
  }

  std::vector<float> all;
  std::vector<float> out(960);
  for (int i = 0; i < 500; ++i) {
    buffer.push(tone.next(480));
    buffer.pull(out.data(), 480);
    all.insert(all.end(), out.begin(), out.end());
  }

  QCOMPARE(buffer.underruns(), static_cast<size_t>(0));
  // a clean tone never moves between samples by more than its steepest slope
  const double steepest = kAmplitude * 2.0 * std::numbers::pi * 1000.0 / kRate * 1.05;
  double loudest = 0.0;
  for (size_t i = 2 * 1000; i < all.size(); i += 2) {
    QVERIFY(std::abs(all[i] - all[i - 2]) <= steepest);
    QCOMPARE(all[i], all[i + 1]);
    loudest = std::max(loudest, std::abs(static_cast<double>(all[i])));
  }
  QVERIFY(std::abs(loudest - kAmplitude) < 0.01);
}

void AudioTests::pull_clockDrift_data()
{
  QTest::addColumn<double>("speed");

  QTest::newRow("sender 0.1% fast") << 1.001;
  QTest::newRow("sender 0.1% slow") << 0.999;
}

void AudioTests::pull_clockDrift()
{
  QFETCH(double, speed);

  AudioJitterBuffer buffer(kRate, 2);
  Tone tone;
  double owed = 480 * 8;
  std::vector<float> out(960);
  // five minutes, enough to lose or gain 300 ms without a correction
  for (int i = 0; i < 30000; ++i) {
    owed += 480 * speed;
    const auto frames = static_cast<size_t>(owed);
    owed -= static_cast<double>(frames);
    buffer.push(tone.next(frames));
    buffer.pull(out.data(), 480);
  }

  QCOMPARE(buffer.underruns(), static_cast<size_t>(0));
  QVERIFY2(std::abs(buffer.bufferedMs() - buffer.targetMs()) < 25.0, qPrintable(QString::number(buffer.bufferedMs())));
}

void AudioTests::pull_gapInSound_growsReserve()
{
  AudioJitterBuffer buffer(kRate, 2);
  Tone tone;
  const double before = buffer.targetMs();
  buffer.push(tone.next(4800));

  std::vector<float> out(960);
  for (int i = 0; i < 20; ++i) {
    buffer.pull(out.data(), 480);
  }

  QCOMPARE(buffer.underruns(), static_cast<size_t>(1));
  QVERIFY(buffer.targetMs() > before);
  QCOMPARE(peak(out), 0.0);
}

void AudioTests::pull_afterSilence_isNotAnInterruption()
{
  AudioJitterBuffer buffer(kRate, 2);
  Tone tone;
  const double before = buffer.targetMs();
  std::vector<float> out(960);
  for (int i = 0; i < 100; ++i) {
    buffer.push(tone.next(480, 0.0));
    buffer.pull(out.data(), 480);
  }
  for (int i = 0; i < 300; ++i) {
    buffer.pull(out.data(), 480);
  }

  QCOMPARE(buffer.underruns(), static_cast<size_t>(0));
  QCOMPARE(buffer.targetMs(), before);
  QVERIFY(buffer.isIdle());

  buffer.push(tone.next(480));
  QVERIFY(!buffer.isIdle());
}

void AudioTests::push_lateBurst_isTrimmed()
{
  AudioJitterBuffer buffer(kRate, 2);
  Tone tone;
  buffer.push(tone.next(4800));
  std::vector<float> out(960);
  buffer.pull(out.data(), 480);

  // four seconds at once, more than fits
  for (int i = 0; i < 400; ++i) {
    buffer.push(tone.next(480));
  }
  QVERIFY(buffer.bufferedMs() <= buffer.targetMs() + 110.0);
}

QTEST_MAIN(AudioTests)
