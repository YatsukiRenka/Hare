// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Yatsuki Renka

#pragma once

#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace hare {

constexpr size_t kShortcutMaxKeyLen = 64u;
constexpr size_t kShortcutMaxOptionLen = 128u;
constexpr size_t kShortcutMaxSequenceBytes = 1024u;
constexpr size_t kShortcutMaxSequenceEvents = 128u;

// librime 1.19.0 32-bit modifier masks (rime/key_table.h).
constexpr uint32_t kRimeShiftMask = 1u << 0;
constexpr uint32_t kRimeLockMask = 1u << 1;
constexpr uint32_t kRimeControlMask = 1u << 2;
constexpr uint32_t kRimeAltMask = 1u << 3;
constexpr uint32_t kRimeMod2Mask = 1u << 4;
constexpr uint32_t kRimeMod3Mask = 1u << 5;
constexpr uint32_t kRimeMod4Mask = 1u << 6;
constexpr uint32_t kRimeMod5Mask = 1u << 7;
constexpr uint32_t kRimeSuperMask = 1u << 26;
constexpr uint32_t kRimeHyperMask = 1u << 27;
constexpr uint32_t kRimeMetaMask = 1u << 28;
constexpr uint32_t kRimeReleaseMask = 1u << 30;
constexpr uint32_t kRimeSupportedModMask =
    kRimeShiftMask | kRimeLockMask | kRimeControlMask | kRimeAltMask |
    kRimeMod2Mask | kRimeMod3Mask | kRimeMod4Mask | kRimeMod5Mask |
    kRimeSuperMask | kRimeHyperMask | kRimeMetaMask | kRimeReleaseMask;

enum class ShortcutKeyPurpose {
  kSwitcher = 0,
  kAccept,
  kSend,
  kProcessorMap,
  kComposerTap,
};

struct ShortcutKey {
  int keycode = 0;
  uint32_t modifiers = 0;
  std::string canonical;
  std::string original;
};

struct ShortcutKeyInput {
  std::string text;
  bool control = false;
  bool alt = false;
  bool shift = false;
  bool meta = false;
  bool altgr = false;
  bool repeat = false;
};

// Optional worker-only key-name resolver backed by librime's exported key
// table helpers in production adapters (never called on the Slint UI thread).
struct ShortcutKeyResolver {
  std::function<int(const char*)> get_keycode_by_name;
  std::function<int(const char*)> get_modifier_by_name;
  std::function<const char*(int)> get_key_name;
};

struct ShortcutKeyParseResult {
  bool ok = false;
  ShortcutKey key;
  std::string code;
  std::string diagnostic;
};

struct ShortcutKeyPair {
  ShortcutKey primary;
  std::optional<ShortcutKey> alternate;
  std::string pair_kind;
};

struct ShortcutValidationResult {
  bool ok = false;
  std::string code;
  std::string diagnostic;
  std::vector<ShortcutKey> parsed_events;
};

// Parses a Rime key specification into canonical keycode/modifiers/spelling.
ShortcutKeyParseResult ParseShortcutKey(
    std::string_view text,
    ShortcutKeyPurpose purpose,
    const ShortcutKeyResolver* resolver = nullptr);

// Normalizes a captured Slint KeyEvent payload into a canonical Rime key.
ShortcutKeyParseResult NormalizeCapturedShortcut(const ShortcutKeyInput& input);

// Returns the primary key and optional shifted/Tab compatibility partner.
ShortcutKeyPair GetShortcutCompatibilityPair(const ShortcutKey& key);

// Validates a Rime key sequence containing literal printable ASCII and braced
// key expressions such as "{Home}{Shift+Right}{1}".
ShortcutValidationResult ValidateShortcutSequence(
    std::string_view seq,
    const ShortcutKeyResolver* resolver = nullptr);

// Compares two parsed shortcut events by exact numeric keycode and modifiers.
bool SameShortcutEvent(const ShortcutKey& a, const ShortcutKey& b);

// Validates a Rime option identifier (<= 128 ASCII chars, safe syntax).
bool IsValidOptionIdentifier(std::string_view opt);

// Returns canonical Rime key name for a known keycode, or empty string.
std::string CanonicalShortcutKeyName(int keycode,
                                     const ShortcutKeyResolver* resolver = nullptr);

// Formats a canonical key string from keycode + modifier mask.
std::string FormatCanonicalShortcut(int keycode,
                                    uint32_t modifiers,
                                    const ShortcutKeyResolver* resolver = nullptr);

// Returns true iff keycode is one of the primary/advanced ascii_composer taps.
bool IsAsciiComposerTapKey(int keycode);

// Returns true iff the string is a recognized ascii_composer/switch_key key.
bool IsKnownAsciiComposerKeyName(std::string_view name);

}  // namespace hare
