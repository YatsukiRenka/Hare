// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Yatsuki Renka

#pragma once

#include <HareSkinStyle.h>
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace weasel {

struct UIStyle;

// Active PipeChannel<DWORD, PipeMessage> response buffer capacity:
// 64 KiB total buffer minus 4-byte DWORD result header, measured in UTF-16
// code units.
constexpr size_t kSkinPipeBufferBytes = 64 * 1024;
constexpr size_t kSkinPipeResponseCapacityWchars =
    (kSkinPipeBufferBytes - sizeof(uint32_t)) / sizeof(wchar_t);

enum class SkinWireDecodeStatus {
  kCleared = 0,
  kSkin = 1,
  kInvalid = 2,
};

enum class SkinResponseAppendResult {
  kAppendedSkin = 0,
  kAppendedClear = 1,
  kOmittedNoSpace = 2,
};

// Encodes a SkinStylePtr into a single-line ASCII wire record (or "0" when
// null). Returns false if skin is non-null but fails validation or exceeds
// kSkinWireMaxLength UTF-16 code units.
bool EncodeSkinWireRecord(const SkinStylePtr& skin, std::wstring* out);

// Returns true iff skin is non-null and can be encoded into a valid IPC wire
// record using EncodeSkinWireRecord.
bool CanEncodeSkinWireRecord(const SkinStylePtr& skin);

// Decodes a single-line ASCII skin wire record. Always clears *out on kCleared
// or kInvalid.
SkinWireDecodeStatus DecodeSkinWireRecord(const std::wstring& record,
                                          SkinStylePtr* out);

struct SkinSyncPlan {
  bool effective_inline_preedit = false;
  SkinResponseAppendResult append_result =
      SkinResponseAppendResult::kAppendedClear;
  bool skin_transmitted = false;
  bool skin_overflowed = false;
};

// Appends "config.inline_preedit=<0|1>\n" and, when syncing_style is true,
// "style=...\n" and the optional "skin=...\n" action atomically so that
// config.inline_preedit ALWAYS matches whether the skin record actually fit in
// the IPC response buffer.
SkinSyncPlan AppendConfigAndStyleResponseActions(
    std::vector<const char*>& actions,
    std::wstring& body,
    const UIStyle& style,
    const std::wstring& serialized_style,
    bool syncing_style,
    bool last_synced_skin_active,
    size_t max_response_wchars = kSkinPipeResponseCapacityWchars);

// Computes the exact total response size in UTF-16 code units given the action
// list and body (excluding the final ".\n", which this helper accounts for).
size_t ComputeResponseLengthWchars(const std::vector<const char*>& actions,
                                   const std::wstring& body,
                                   const char* extra_action = nullptr,
                                   size_t extra_body_wchars = 0);

// Attempts to append the optional "skin" action and "skin=<record>\n" line to
// an in-progress server response while strictly respecting max_response_wchars.
// If adding the skin record would overflow, falls back to clearing the skin
// (emitting "skin=0\n" if it fits, or omitting it so Styler's clear stands)
// without ever truncating candidates or commit text.
SkinResponseAppendResult TryAppendSkinResponseAction(
    std::vector<const char*>& actions,
    std::wstring& body,
    const SkinStylePtr& skin,
    size_t max_response_wchars = kSkinPipeResponseCapacityWchars);

}  // namespace weasel
