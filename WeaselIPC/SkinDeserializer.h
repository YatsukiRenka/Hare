// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Yatsuki Renka

#pragma once

#include "Deserializer.h"

namespace weasel {

class SkinDeserializer : public Deserializer {
 public:
  SkinDeserializer(ResponseParser* pTarget);
  virtual ~SkinDeserializer();

  virtual void Store(Deserializer::KeyType const& key,
                     std::wstring const& value);

  static Deserializer::Ptr Create(ResponseParser* pTarget);
};

}  // namespace weasel
