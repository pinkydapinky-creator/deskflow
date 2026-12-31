/*
 * Deskflow -- mouse and keyboard sharing utility
 * SPDX-FileCopyrightText: (C) 2015 - 2021 Synergy App Ltd
 * SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
 */

#pragma once

#include "audio/Audio.h"
#include "server/ClientProxy1_7.h"

#include <memory>

class ClientProxy1_8 : public ClientProxy1_7
{
public:
  ClientProxy1_8(const std::string &name, deskflow::IStream *adoptedStream, Server *server, IEventQueue *events);
  ~ClientProxy1_8() override = default;

  void keyDown(KeyID, KeyModifierMask, KeyButton, const std::string &) override;
  void keyRepeat(KeyID, KeyModifierMask, int32_t count, KeyButton, const std::string &) override;

protected:
  bool parseMessage(const uint8_t *code) override;
  virtual void playAudio(const deskflow::audio::AudioPacket &packet);

private:
  void synchronizeLanguages() const;
  bool recvAudio();

  std::unique_ptr<deskflow::audio::IAudioPlayer> m_audioPlayer;
};
