// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Yatsuki Renka

#include "stdafx.h"
#include "SkinDeserializer.h"
#include <HareSkinWire.h>

namespace weasel {

SkinDeserializer::SkinDeserializer(ResponseParser* pTarget)
    : Deserializer(pTarget) {}

SkinDeserializer::~SkinDeserializer() {}

void SkinDeserializer::Store(Deserializer::KeyType const& key,
                             std::wstring const& value) {
  if (!m_pTarget || !m_pTarget->p_style || key.size() != 1)
    return;

  SkinStylePtr decoded;
  const SkinWireDecodeStatus status = DecodeSkinWireRecord(value, &decoded);
  if (status == SkinWireDecodeStatus::kSkin) {
    m_pTarget->p_style->skin = std::move(decoded);
  } else {
    // Both explicit "skin=0" and malformed/unknown-version records disable the
    // skin without failing the rest of the response.
    m_pTarget->p_style->skin.reset();
  }
}

Deserializer::Ptr SkinDeserializer::Create(ResponseParser* pTarget) {
  return Deserializer::Ptr(new SkinDeserializer(pTarget));
}

}  // namespace weasel
