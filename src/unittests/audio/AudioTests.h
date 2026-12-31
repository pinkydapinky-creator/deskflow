/*
 * Deskflow -- mouse and keyboard sharing utility
 * SPDX-FileCopyrightText: (C) 2026 Deskflow Developers
 * SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
 */

#pragma once

#include <QObject>

class AudioTests : public QObject
{
  Q_OBJECT

private Q_SLOTS:
  void isValid_data();
  void isValid();
  void pull_beforeTarget_isSilent();
  void pull_steadyStream_keepsToneIntact();
  void pull_clockDrift_data();
  void pull_clockDrift();
  void pull_gapInSound_growsReserve();
  void pull_afterSilence_isNotAnInterruption();
  void push_lateBurst_isTrimmed();
};
