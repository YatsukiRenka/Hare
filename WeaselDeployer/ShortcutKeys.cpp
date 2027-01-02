// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Yatsuki Renka

#include "ShortcutKeys.h"

#include <algorithm>
#include <cctype>
#include <cstring>
#include <string>

namespace hare {

namespace {

struct KeysymEntry {
  const char* name;
  int code;
  bool is_canonical;
};

// Complete POD keysym table matching librime 1.19.0 key_table.cc (no dynamic
// initialization, safe under /Zc:threadSafeInit-).
static constexpr KeysymEntry kKeysyms[] = {
    // Whitespace & printable ASCII punctuation (canonical X11 names first)
    {"space", 0x0020, true},
    {"exclam", 0x0021, true},
    {"quotedbl", 0x0022, true},
    {"numbersign", 0x0023, true},
    {"dollar", 0x0024, true},
    {"percent", 0x0025, true},
    {"ampersand", 0x0026, true},
    {"apostrophe", 0x0027, true},
    {"quoteright", 0x0027, false},
    {"parenleft", 0x0028, true},
    {"parenright", 0x0029, true},
    {"asterisk", 0x002A, true},
    {"plus", 0x002B, true},
    {"comma", 0x002C, true},
    {"minus", 0x002D, true},
    {"period", 0x002E, true},
    {"slash", 0x002F, true},
    {"colon", 0x003A, true},
    {"semicolon", 0x003B, true},
    {"less", 0x003C, true},
    {"equal", 0x003D, true},
    {"greater", 0x003E, true},
    {"question", 0x003F, true},
    {"at", 0x0040, true},
    {"bracketleft", 0x005B, true},
    {"backslash", 0x005C, true},
    {"bracketright", 0x005D, true},
    {"asciicircum", 0x005E, true},
    {"underscore", 0x005F, true},
    {"grave", 0x0060, true},
    {"quoteleft", 0x0060, false},
    {"braceleft", 0x007B, true},
    {"bar", 0x007C, true},
    {"braceright", 0x007D, true},
    {"asciitilde", 0x007E, true},

    // Navigation, editing & control keys
    {"BackSpace", 0xFF08, true},
    {"Tab", 0xFF09, true},
    {"Linefeed", 0xFF0A, true},
    {"Clear", 0xFF0B, true},
    {"Return", 0xFF0D, true},
    {"Pause", 0xFF13, true},
    {"Scroll_Lock", 0xFF14, true},
    {"Sys_Req", 0xFF15, true},
    {"Escape", 0xFF1B, true},
    {"Delete", 0xFFFF, true},
    {"ISO_Left_Tab", 0xFE20, true},

    {"Home", 0xFF50, true},
    {"Left", 0xFF51, true},
    {"Up", 0xFF52, true},
    {"Right", 0xFF53, true},
    {"Down", 0xFF54, true},
    {"Page_Up", 0xFF55, true},
    {"Prior", 0xFF55, false},
    {"Page_Down", 0xFF56, true},
    {"Next", 0xFF56, false},
    {"End", 0xFF57, true},
    {"Begin", 0xFF58, true},

    {"Select", 0xFF60, true},
    {"Print", 0xFF61, true},
    {"Execute", 0xFF62, true},
    {"Insert", 0xFF63, true},
    {"Undo", 0xFF65, true},
    {"Redo", 0xFF66, true},
    {"Menu", 0xFF67, true},
    {"Find", 0xFF68, true},
    {"Cancel", 0xFF69, true},
    {"Help", 0xFF6A, true},
    {"Break", 0xFF6B, true},
    {"Mode_switch", 0xFF7E, true},
    {"script_switch", 0xFF7E, false},
    {"Num_Lock", 0xFF7F, true},

    // IME / Japanese keys
    {"Multi_key", 0xFF20, true},
    {"Kanji", 0xFF21, true},
    {"Muhenkan", 0xFF22, true},
    {"Henkan_Mode", 0xFF23, true},
    {"Henkan", 0xFF23, false},
    {"Romaji", 0xFF24, true},
    {"Hiragana", 0xFF25, true},
    {"Katakana", 0xFF26, true},
    {"Hiragana_Katakana", 0xFF27, true},
    {"Zenkaku", 0xFF28, true},
    {"Hankaku", 0xFF29, true},
    {"Zenkaku_Hankaku", 0xFF2A, true},
    {"Touroku", 0xFF2B, true},
    {"Massyo", 0xFF2C, true},
    {"Kana_Lock", 0xFF2D, true},
    {"Kana_Shift", 0xFF2E, true},
    {"Eisu_Shift", 0xFF2F, true},
    {"Eisu_toggle", 0xFF30, true},
    {"Codeinput", 0xFF37, true},
    {"Kanji_Bangou", 0xFF37, false},
    {"SingleCandidate", 0xFF3C, true},
    {"MultipleCandidate", 0xFF3D, true},
    {"Zen_Koho", 0xFF3D, false},
    {"PreviousCandidate", 0xFF3E, true},
    {"Mae_Koho", 0xFF3E, false},

    // Keypad
    {"KP_Space", 0xFF80, true},
    {"KP_Tab", 0xFF89, true},
    {"KP_Enter", 0xFF8D, true},
    {"KP_F1", 0xFF91, true},
    {"KP_F2", 0xFF92, true},
    {"KP_F3", 0xFF93, true},
    {"KP_F4", 0xFF94, true},
    {"KP_Home", 0xFF95, true},
    {"KP_Left", 0xFF96, true},
    {"KP_Up", 0xFF97, true},
    {"KP_Right", 0xFF98, true},
    {"KP_Down", 0xFF99, true},
    {"KP_Page_Up", 0xFF9A, true},
    {"KP_Prior", 0xFF9A, false},
    {"KP_Page_Down", 0xFF9B, true},
    {"KP_Next", 0xFF9B, false},
    {"KP_End", 0xFF9C, true},
    {"KP_Begin", 0xFF9D, true},
    {"KP_Insert", 0xFF9E, true},
    {"KP_Delete", 0xFF9F, true},
    {"KP_Multiply", 0xFFAA, true},
    {"KP_Add", 0xFFAB, true},
    {"KP_Separator", 0xFFAC, true},
    {"KP_Subtract", 0xFFAD, true},
    {"KP_Decimal", 0xFFAE, true},
    {"KP_Divide", 0xFFAF, true},
    {"KP_0", 0xFFB0, true},
    {"KP_1", 0xFFB1, true},
    {"KP_2", 0xFFB2, true},
    {"KP_3", 0xFFB3, true},
    {"KP_4", 0xFFB4, true},
    {"KP_5", 0xFFB5, true},
    {"KP_6", 0xFFB6, true},
    {"KP_7", 0xFFB7, true},
    {"KP_8", 0xFFB8, true},
    {"KP_9", 0xFFB9, true},
    {"KP_Equal", 0xFFBD, true},

    // Function keys F1..F35
    {"F1", 0xFFBE, true},  {"F2", 0xFFBF, true},  {"F3", 0xFFC0, true},
    {"F4", 0xFFC1, true},  {"F5", 0xFFC2, true},  {"F6", 0xFFC3, true},
    {"F7", 0xFFC4, true},  {"F8", 0xFFC5, true},  {"F9", 0xFFC6, true},
    {"F10", 0xFFC7, true}, {"F11", 0xFFC8, true}, {"L1", 0xFFC8, false},
    {"F12", 0xFFC9, true}, {"L2", 0xFFC9, false}, {"F13", 0xFFCA, true},
    {"L3", 0xFFCA, false}, {"F14", 0xFFCB, true}, {"L4", 0xFFCB, false},
    {"F15", 0xFFCC, true}, {"L5", 0xFFCC, false}, {"F16", 0xFFCD, true},
    {"L6", 0xFFCD, false}, {"F17", 0xFFCE, true}, {"L7", 0xFFCE, false},
    {"F18", 0xFFCF, true}, {"L8", 0xFFCF, false}, {"F19", 0xFFD0, true},
    {"L9", 0xFFD0, false}, {"F20", 0xFFD1, true}, {"L10", 0xFFD1, false},
    {"F21", 0xFFD2, true}, {"R1", 0xFFD2, false}, {"F22", 0xFFD3, true},
    {"R2", 0xFFD3, false}, {"F23", 0xFFD4, true}, {"R3", 0xFFD4, false},
    {"F24", 0xFFD5, true}, {"R4", 0xFFD5, false}, {"F25", 0xFFD6, true},
    {"R5", 0xFFD6, false}, {"F26", 0xFFD7, true}, {"R6", 0xFFD7, false},
    {"F27", 0xFFD8, true}, {"R7", 0xFFD8, false}, {"F28", 0xFFD9, true},
    {"R8", 0xFFD9, false}, {"F29", 0xFFDA, true}, {"R9", 0xFFDA, false},
    {"F30", 0xFFDB, true}, {"R10", 0xFFDB, false}, {"F31", 0xFFDC, true},
    {"R11", 0xFFDC, false}, {"F32", 0xFFDD, true}, {"R12", 0xFFDD, false},
    {"F33", 0xFFDE, true}, {"R13", 0xFFDE, false}, {"F34", 0xFFDF, true},
    {"R14", 0xFFDF, false}, {"F35", 0xFFE0, true}, {"R15", 0xFFE0, false},

    // Modifier keysyms
    {"Shift_L", 0xFFE1, true},
    {"Shift_R", 0xFFE2, true},
    {"Control_L", 0xFFE3, true},
    {"Control_R", 0xFFE4, true},
    {"Caps_Lock", 0xFFE5, true},
    {"Shift_Lock", 0xFFE6, true},
    {"Meta_L", 0xFFE7, true},
    {"Meta_R", 0xFFE8, true},
    {"Alt_L", 0xFFE9, true},
    {"Alt_R", 0xFFEA, true},
    {"Super_L", 0xFFEB, true},
    {"Super_R", 0xFFEC, true},
    {"Hyper_L", 0xFFED, true},
    {"Hyper_R", 0xFFEE, true},
};

struct ModifierEntry {
  const char* name;
  uint32_t mask;
};

static constexpr ModifierEntry kModifiers[] = {
    {"Shift", kRimeShiftMask},
    {"Lock", kRimeLockMask},
    {"Control", kRimeControlMask},
    {"Mod1", kRimeAltMask},
    {"Alt", kRimeAltMask},
    {"Mod2", kRimeMod2Mask},
    {"Mod3", kRimeMod3Mask},
    {"Mod4", kRimeMod4Mask},
    {"Mod5", kRimeMod5Mask},
    {"Super", kRimeSuperMask},
    {"Hyper", kRimeHyperMask},
    {"Meta", kRimeMetaMask},
    {"Release", kRimeReleaseMask},
};

struct ShiftedPairEntry {
  int base_code;
  int shifted_code;
  const char* kind;
};

static constexpr ShiftedPairEntry kShiftedPairs[] = {
    {'1', '!', "shifted_digit"},
    {'2', '@', "shifted_digit"},
    {'3', '#', "shifted_digit"},
    {'4', '$', "shifted_digit"},
    {'5', '%', "shifted_digit"},
    {'6', '^', "shifted_digit"},
    {'7', '&', "shifted_digit"},
    {'8', '*', "shifted_digit"},
    {'9', '(', "shifted_digit"},
    {'0', ')', "shifted_digit"},
    {'`', '~', "shifted_punct"},
    {'-', '_', "shifted_punct"},
    {'=', '+', "shifted_punct"},
    {'[', '{', "shifted_punct"},
    {']', '}', "shifted_punct"},
    {',', '<', "shifted_punct"},
    {'.', '>', "shifted_punct"},
    {'/', '?', "shifted_punct"},
};

bool LookupModifierMask(std::string_view token,
                        const ShortcutKeyResolver* resolver,
                        uint32_t* out_mask) {
  for (const auto& entry : kModifiers) {
    if (token == entry.name) {
      *out_mask = entry.mask;
      return true;
    }
  }
  if (resolver && resolver->get_modifier_by_name) {
    std::string z(token);
    const int m = resolver->get_modifier_by_name(z.c_str());
    if (m != 0) {
      *out_mask = static_cast<uint32_t>(m);
      return true;
    }
  }
  return false;
}

bool LookupKeycode(std::string_view token,
                   const ShortcutKeyResolver* resolver,
                   int* out_code) {
  if (token.size() == 1u) {
    const unsigned char c = static_cast<unsigned char>(token[0]);
    if (c >= 0x20u && c <= 0x7Eu) {
      *out_code = static_cast<int>(c);
      return true;
    }
    return false;
  }
  for (const auto& entry : kKeysyms) {
    if (token == entry.name) {
      *out_code = entry.code;
      return true;
    }
  }
  if (resolver && resolver->get_keycode_by_name) {
    std::string z(token);
    const int kc = resolver->get_keycode_by_name(z.c_str());
    if (kc != 0 && kc != 0xFFFFFF) {
      *out_code = kc;
      return true;
    }
  }
  return false;
}

bool IsPrintableAsciiString(std::string_view s) {
  for (unsigned char c : s) {
    if (c < 0x20u || c > 0x7Eu)
      return false;
  }
  return true;
}

bool IsAsciiAlnum(int code) {
  return (code >= '0' && code <= '9') || (code >= 'A' && code <= 'Z') ||
         (code >= 'a' && code <= 'z');
}

bool IsModifierKeycode(int code) {
  return code >= 0xFFE1 && code <= 0xFFEE;
}

bool DecodeFirstUtf8Codepoint(std::string_view s,
                              uint32_t* out_cp,
                              size_t* out_len) {
  if (s.empty())
    return false;
  const unsigned char b0 = static_cast<unsigned char>(s[0]);
  if (b0 < 0x80u) {
    *out_cp = b0;
    *out_len = 1u;
    return true;
  }
  if ((b0 & 0xE0u) == 0xC0u && s.size() >= 2u) {
    const unsigned char b1 = static_cast<unsigned char>(s[1]);
    if ((b1 & 0xC0u) != 0x80u)
      return false;
    const uint32_t cp =
        ((static_cast<uint32_t>(b0 & 0x1Fu)) << 6) | (b1 & 0x3Fu);
    if (cp < 0x80u)
      return false;
    *out_cp = cp;
    *out_len = 2u;
    return true;
  }
  if ((b0 & 0xF0u) == 0xE0u && s.size() >= 3u) {
    const unsigned char b1 = static_cast<unsigned char>(s[1]);
    const unsigned char b2 = static_cast<unsigned char>(s[2]);
    if ((b1 & 0xC0u) != 0x80u || (b2 & 0xC0u) != 0x80u)
      return false;
    const uint32_t cp = ((static_cast<uint32_t>(b0 & 0x0Fu)) << 12) |
                        ((static_cast<uint32_t>(b1 & 0x3Fu)) << 6) |
                        (b2 & 0x3Fu);
    if (cp < 0x800u || (cp >= 0xD800u && cp <= 0xDFFFu))
      return false;
    *out_cp = cp;
    *out_len = 3u;
    return true;
  }
  if ((b0 & 0xF8u) == 0xF0u && s.size() >= 4u) {
    const unsigned char b1 = static_cast<unsigned char>(s[1]);
    const unsigned char b2 = static_cast<unsigned char>(s[2]);
    const unsigned char b3 = static_cast<unsigned char>(s[3]);
    if ((b1 & 0xC0u) != 0x80u || (b2 & 0xC0u) != 0x80u ||
        (b3 & 0xC0u) != 0x80u) {
      return false;
    }
    const uint32_t cp = ((static_cast<uint32_t>(b0 & 0x07u)) << 18) |
                        ((static_cast<uint32_t>(b1 & 0x3Fu)) << 12) |
                        ((static_cast<uint32_t>(b2 & 0x3Fu)) << 6) |
                        (b3 & 0x3Fu);
    if (cp < 0x10000u || cp > 0x10FFFFu)
      return false;
    *out_cp = cp;
    *out_len = 4u;
    return true;
  }
  return false;
}

ShortcutKeyParseResult MakeParseError(std::string_view code,
                                      std::string_view diag) {
  ShortcutKeyParseResult r;
  r.ok = false;
  r.code = std::string(code);
  r.diagnostic = std::string(diag);
  return r;
}

bool ValidatePurpose(const ShortcutKey& key,
                     ShortcutKeyPurpose purpose,
                     std::string* out_code,
                     std::string* out_diag) {
  if (purpose == ShortcutKeyPurpose::kSwitcher) {
    if ((key.modifiers & kRimeReleaseMask) != 0) {
      if (out_code)
        *out_code = "invalid_key";
      if (out_diag)
        *out_diag = "Release modifier is not allowed in switcher/hotkeys";
      return false;
    }
    if (IsModifierKeycode(key.keycode)) {
      if (out_code)
        *out_code = "invalid_key";
      if (out_diag)
        *out_diag = "Modifier-only key is not allowed in switcher/hotkeys";
      return false;
    }
  } else if (purpose == ShortcutKeyPurpose::kComposerTap) {
    if (key.modifiers != 0 || !IsAsciiComposerTapKey(key.keycode)) {
      if (out_code)
        *out_code = "invalid_key";
      if (out_diag)
        *out_diag = "Unsupported ascii_composer/switch_key key";
      return false;
    }
  }
  return true;
}

}  // namespace

std::string CanonicalShortcutKeyName(int keycode,
                                     const ShortcutKeyResolver* resolver) {
  if (IsAsciiAlnum(keycode)) {
    return std::string(1, static_cast<char>(keycode));
  }
  for (const auto& entry : kKeysyms) {
    if (entry.is_canonical && entry.code == keycode) {
      return std::string(entry.name);
    }
  }
  if (resolver && resolver->get_key_name) {
    const char* name = resolver->get_key_name(keycode);
    if (name && name[0] != '\0') {
      if (std::strcmp(name, "Prior") == 0)
        return "Page_Up";
      if (std::strcmp(name, "Next") == 0)
        return "Page_Down";
      if (std::strcmp(name, "KP_Prior") == 0)
        return "KP_Page_Up";
      if (std::strcmp(name, "KP_Next") == 0)
        return "KP_Page_Down";
      return std::string(name);
    }
  }
  return {};
}

std::string FormatCanonicalShortcut(int keycode,
                                    uint32_t modifiers,
                                    const ShortcutKeyResolver* resolver) {
  const std::string key_name = CanonicalShortcutKeyName(keycode, resolver);
  if (key_name.empty())
    return {};
  std::string out;
  auto append_mod = [&out](const char* mod_name) {
    out += mod_name;
    out.push_back('+');
  };
  if (modifiers & kRimeReleaseMask)
    append_mod("Release");
  if (modifiers & kRimeControlMask)
    append_mod("Control");
  if (modifiers & kRimeAltMask)
    append_mod("Alt");
  if (modifiers & kRimeShiftMask)
    append_mod("Shift");
  if (modifiers & kRimeSuperMask)
    append_mod("Super");
  if (modifiers & kRimeMetaMask)
    append_mod("Meta");
  if (modifiers & kRimeHyperMask)
    append_mod("Hyper");
  if (modifiers & kRimeLockMask)
    append_mod("Lock");
  if (modifiers & kRimeMod2Mask)
    append_mod("Mod2");
  if (modifiers & kRimeMod3Mask)
    append_mod("Mod3");
  if (modifiers & kRimeMod4Mask)
    append_mod("Mod4");
  if (modifiers & kRimeMod5Mask)
    append_mod("Mod5");
  out += key_name;
  return out;
}

bool IsAsciiComposerTapKey(int keycode) {
  switch (keycode) {
    case 0xFFE1:  // Shift_L
    case 0xFFE2:  // Shift_R
    case 0xFFE3:  // Control_L
    case 0xFFE4:  // Control_R
    case 0xFFE5:  // Caps_Lock
    case 0xFF30:  // Eisu_toggle
    case 0xFFE9:  // Alt_L
    case 0xFFEA:  // Alt_R
    case 0xFFEB:  // Super_L
    case 0xFFEC:  // Super_R
      return true;
    default:
      return false;
  }
}

bool IsKnownAsciiComposerKeyName(std::string_view name) {
  return name == "Shift_L" || name == "Shift_R" || name == "Control_L" ||
         name == "Control_R" || name == "Caps_Lock" || name == "Eisu_toggle" ||
         name == "Alt_L" || name == "Alt_R" || name == "Super_L" ||
         name == "Super_R";
}

ShortcutKeyParseResult ParseShortcutKey(std::string_view text,
                                        ShortcutKeyPurpose purpose,
                                        const ShortcutKeyResolver* resolver) {
  if (text.empty()) {
    return MakeParseError("empty_key", "Shortcut key cannot be empty");
  }
  if (text.size() > kShortcutMaxKeyLen) {
    return MakeParseError("key_too_long",
                          "Shortcut key exceeds 64 ASCII characters");
  }
  if (!IsPrintableAsciiString(text)) {
    return MakeParseError("non_ascii_key",
                          "Shortcut key must contain printable ASCII only");
  }
  if (text.find(' ') != std::string_view::npos ||
      text.find('\t') != std::string_view::npos) {
    return MakeParseError("whitespace_in_key",
                          "Use 'space' instead of literal whitespace");
  }

  // Handle standalone "+" key and trailing "++": librime treats the final
  // segment after '+' as the key name, except a literal "+" represents plus.
  std::vector<std::string_view> parts;
  if (text == "+") {
    parts.push_back("+");
  } else {
    size_t pos = 0;
    while (pos <= text.size()) {
      const size_t plus = text.find('+', pos);
      if (plus == std::string_view::npos) {
        parts.push_back(text.substr(pos));
        break;
      }
      if (plus == text.size() - 1u && pos < plus) {
        parts.push_back(text.substr(pos, plus - pos));
        parts.push_back("+");
        break;
      }
      parts.push_back(text.substr(pos, plus - pos));
      pos = plus + 1u;
    }
  }

  if (parts.empty()) {
    return MakeParseError("empty_key", "Shortcut key cannot be empty");
  }
  for (std::string_view part : parts) {
    if (part.empty()) {
      return MakeParseError("empty_component",
                            "Shortcut key contains an empty '+' component");
    }
  }

  uint32_t mods = 0;
  for (size_t i = 0; i + 1u < parts.size(); ++i) {
    uint32_t m = 0;
    if (!LookupModifierMask(parts[i], resolver, &m)) {
      return MakeParseError(
          "unknown_modifier",
          "Unknown modifier '" + std::string(parts[i]) + "'");
    }
    if ((mods & m) != 0) {
      return MakeParseError(
          "duplicate_modifier",
          "Duplicate modifier '" + std::string(parts[i]) + "'");
    }
    mods |= m;
  }

  int keycode = 0;
  const std::string_view key_part = parts.back();
  if (!LookupKeycode(key_part, resolver, &keycode)) {
    return MakeParseError("unknown_key",
                          "Unknown key name '" + std::string(key_part) + "'");
  }

  const std::string canonical = FormatCanonicalShortcut(keycode, mods, resolver);
  if (canonical.empty() || canonical.size() > kShortcutMaxKeyLen) {
    return MakeParseError("key_too_long",
                          "Canonical shortcut key exceeds 64 ASCII characters");
  }

  ShortcutKey key;
  key.keycode = keycode;
  key.modifiers = mods;
  key.canonical = canonical;
  key.original.assign(text.data(), text.size());

  std::string pcode;
  std::string pdiag;
  if (!ValidatePurpose(key, purpose, &pcode, &pdiag)) {
    return MakeParseError(pcode, pdiag);
  }

  ShortcutKeyParseResult res;
  res.ok = true;
  res.key = std::move(key);
  res.code = "ok";
  return res;
}

ShortcutKeyParseResult NormalizeCapturedShortcut(
    const ShortcutKeyInput& input) {
  if (input.repeat) {
    return MakeParseError("autorepeat", "Autorepeat events are ignored");
  }
  if (input.altgr) {
    return MakeParseError(
        "unsupported_altgr",
        "AltGr-composed key cannot be reliably captured as a Control+Alt "
        "shortcut");
  }
  if (input.text.empty()) {
    return MakeParseError("unsupported_event",
                          "Key event carries no recognizable key symbol");
  }

  uint32_t cp = 0;
  size_t len = 0;
  if (!DecodeFirstUtf8Codepoint(input.text, &cp, &len) ||
      len != input.text.size()) {
    return MakeParseError("unsupported_event",
                          "Unsupported multi-character or invalid key text");
  }

  uint32_t mods = 0;
  if (input.control)
    mods |= kRimeControlMask;
  if (input.alt)
    mods |= kRimeAltMask;
  if (input.shift)
    mods |= kRimeShiftMask;
  if (input.meta)
    mods |= kRimeSuperMask;

  int keycode = 0;
  switch (cp) {
    case 0x0008u:
      keycode = 0xFF08;  // BackSpace
      break;
    case 0x0009u:
      keycode = 0xFF09;  // Tab
      break;
    case 0x000Au:
    case 0x000Du:
      keycode = 0xFF0D;  // Return
      break;
    case 0x0019u:
      keycode = 0xFE20;  // ISO_Left_Tab
      break;
    case 0x001Bu:
      keycode = 0xFF1B;  // Escape
      break;
    case 0x007Fu:
      keycode = 0xFFFF;  // Delete
      break;
    case 0xF700u:
      keycode = 0xFF52;  // Up
      break;
    case 0xF701u:
      keycode = 0xFF54;  // Down
      break;
    case 0xF702u:
      keycode = 0xFF51;  // Left
      break;
    case 0xF703u:
      keycode = 0xFF53;  // Right
      break;
    case 0xF727u:
      keycode = 0xFF63;  // Insert
      break;
    case 0xF729u:
      keycode = 0xFF50;  // Home
      break;
    case 0xF72Bu:
      keycode = 0xFF57;  // End
      break;
    case 0xF72Cu:
      keycode = 0xFF55;  // Page_Up
      break;
    case 0xF72Du:
      keycode = 0xFF56;  // Page_Down
      break;
    default:
      if (cp >= 0xF704u && cp <= 0xF70Fu) {
        keycode = 0xFFBE + static_cast<int>(cp - 0xF704u);  // F1..F12
      } else if (cp >= 0x0020u && cp <= 0x007Eu) {
        keycode = static_cast<int>(cp);
        // Normalize unshifted Ctrl-letter captures to lowercase; preserve
        // actual shifted characters verbatim (SPEC-shortcuts.md §7.5).
        if (input.control && !input.shift && keycode >= 'A' && keycode <= 'Z') {
          keycode = keycode - 'A' + 'a';
        }
      } else if (cp >= 0x0001u && cp <= 0x001Au && input.control) {
        // Control ASCII letters delivered as C0 codes (0x01..0x1A).
        const int letter = 'a' + static_cast<int>(cp - 1u);
        keycode = input.shift ? (letter - 'a' + 'A') : letter;
      } else {
        return MakeParseError("unsupported_key",
                              "Key cannot be mapped to a canonical ASCII keysym");
      }
      break;
  }

  // Slint emits U+0019 (ISO_Left_Tab) for Shift+Tab on some backends; avoid
  // double-encoding Shift onto ISO_Left_Tab.
  if (keycode == 0xFE20) {
    mods &= ~kRimeShiftMask;
  }

  const std::string canonical = FormatCanonicalShortcut(keycode, mods);
  if (canonical.empty()) {
    return MakeParseError("unsupported_key", "Unable to format captured key");
  }

  ShortcutKeyParseResult res;
  res.ok = true;
  res.code = "ok";
  res.key.keycode = keycode;
  res.key.modifiers = mods;
  res.key.canonical = canonical;
  res.key.original = canonical;
  return res;
}

ShortcutKeyPair GetShortcutCompatibilityPair(const ShortcutKey& key) {
  ShortcutKeyPair pair;
  pair.primary = key;
  if (key.keycode == 0)
    return pair;

  // Shift+Tab <-> ISO_Left_Tab (preserving extra modifiers).
  if (key.keycode == 0xFF09 && (key.modifiers & kRimeShiftMask) != 0) {
    const uint32_t alt_mods = key.modifiers & ~kRimeShiftMask;
    ShortcutKey alt;
    alt.keycode = 0xFE20;
    alt.modifiers = alt_mods;
    alt.canonical = FormatCanonicalShortcut(alt.keycode, alt.modifiers);
    alt.original = alt.canonical;
    pair.alternate = std::move(alt);
    pair.pair_kind = "shift_tab";
    return pair;
  }
  if (key.keycode == 0xFE20 && (key.modifiers & kRimeShiftMask) == 0) {
    const uint32_t alt_mods = key.modifiers | kRimeShiftMask;
    ShortcutKey alt;
    alt.keycode = 0xFF09;
    alt.modifiers = alt_mods;
    alt.canonical = FormatCanonicalShortcut(alt.keycode, alt.modifiers);
    alt.original = alt.canonical;
    pair.alternate = std::move(alt);
    pair.pair_kind = "shift_tab";
    return pair;
  }

  if ((key.modifiers & kRimeShiftMask) == 0)
    return pair;

  for (const auto& entry : kShiftedPairs) {
    if (key.keycode == entry.base_code || key.keycode == entry.shifted_code) {
      const int partner = (key.keycode == entry.base_code)
                              ? entry.shifted_code
                              : entry.base_code;
      ShortcutKey alt;
      alt.keycode = partner;
      alt.modifiers = key.modifiers;
      alt.canonical = FormatCanonicalShortcut(alt.keycode, alt.modifiers);
      alt.original = alt.canonical;
      pair.alternate = std::move(alt);
      pair.pair_kind = entry.kind;
      return pair;
    }
  }
  return pair;
}

ShortcutValidationResult ValidateShortcutSequence(
    std::string_view seq,
    const ShortcutKeyResolver* resolver) {
  ShortcutValidationResult res;
  if (seq.empty()) {
    res.code = "empty_sequence";
    res.diagnostic = "send_sequence cannot be empty";
    return res;
  }
  if (seq.size() > kShortcutMaxSequenceBytes) {
    res.code = "sequence_too_long";
    res.diagnostic = "send_sequence exceeds 1024 bytes";
    return res;
  }

  size_t i = 0;
  while (i < seq.size()) {
    if (res.parsed_events.size() >= kShortcutMaxSequenceEvents) {
      res.code = "sequence_too_many_events";
      res.diagnostic = "send_sequence exceeds 128 events";
      res.parsed_events.clear();
      return res;
    }
    const unsigned char c = static_cast<unsigned char>(seq[i]);
    if (c == '{') {
      const size_t close = seq.find('}', i + 1u);
      if (close == std::string_view::npos) {
        res.code = "unclosed_brace";
        res.diagnostic = "Unclosed '{' in send_sequence";
        res.parsed_events.clear();
        return res;
      }
      const std::string_view expr = seq.substr(i + 1u, close - i - 1u);
      if (expr.empty()) {
        res.code = "empty_brace";
        res.diagnostic = "Empty '{}' expression in send_sequence";
        res.parsed_events.clear();
        return res;
      }
      if (expr.find('{') != std::string_view::npos) {
        res.code = "nested_brace";
        res.diagnostic = "Nested '{' inside key expression";
        res.parsed_events.clear();
        return res;
      }
      const ShortcutKeyParseResult parsed =
          ParseShortcutKey(expr, ShortcutKeyPurpose::kSend, resolver);
      if (!parsed.ok) {
        res.code = parsed.code;
        res.diagnostic =
            "Invalid braced expression '{" + std::string(expr) + "}': " +
            parsed.diagnostic;
        res.parsed_events.clear();
        return res;
      }
      res.parsed_events.push_back(parsed.key);
      i = close + 1u;
    } else if (c == '}') {
      res.code = "unexpected_brace";
      res.diagnostic = "Unexpected '}' in send_sequence";
      res.parsed_events.clear();
      return res;
    } else if (c >= 0x20u && c <= 0x7Eu) {
      ShortcutKey ev;
      ev.keycode = static_cast<int>(c);
      ev.modifiers = 0;
      ev.canonical = FormatCanonicalShortcut(ev.keycode, 0, resolver);
      ev.original = std::string(1, static_cast<char>(c));
      res.parsed_events.push_back(std::move(ev));
      ++i;
    } else {
      res.code = "non_ascii_sequence";
      res.diagnostic = "send_sequence must contain printable ASCII only";
      res.parsed_events.clear();
      return res;
    }
  }

  if (res.parsed_events.empty()) {
    res.code = "empty_sequence";
    res.diagnostic = "send_sequence contains no events";
    return res;
  }
  res.ok = true;
  res.code = "ok";
  return res;
}

bool SameShortcutEvent(const ShortcutKey& a, const ShortcutKey& b) {
  return a.keycode != 0 && a.keycode == b.keycode && a.modifiers == b.modifiers;
}

bool IsValidOptionIdentifier(std::string_view opt) {
  if (opt.empty() || opt.size() > kShortcutMaxOptionLen)
    return false;
  for (size_t i = 0; i < opt.size(); ++i) {
    const unsigned char c = static_cast<unsigned char>(opt[i]);
    const bool ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                    (c >= '0' && c <= '9') || c == '_' || c == '-' || c == '.';
    if (!ok)
      return false;
  }
  return true;
}

}  // namespace hare
