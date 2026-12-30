-- SPDX-License-Identifier: AGPL-3.0-or-later
-- Copyright (C) 2026 Yatsuki Renka
--
-- Standalone Rime Lua component for Hare Symbol Candidates (Stage 8).
-- Component prescriptions:
--   lua_processor@*hare.symbols*P
--   lua_filter@*hare.symbols*F

local M = {}

local kRejected = 0
local kAccepted = 1
local kNoop = 2

local PROP_GROUP = "_hare_symbols_group"
local SWITCH_NAME = "hare_symbols"
local CAND_TYPE = "hare_symbol"

local MAX_GROUPS = 4096
local MAX_ALIASES_PER_KIND = 64
local MAX_SYMBOLS_PER_GROUP = 64
local MAX_STRING_BYTES = 128
local MAX_RAW_BUFFER = 64

local ALLOWED_EXPAND_KEYS = {
  F6 = 0xFFC3,
  F7 = 0xFFC4,
  F8 = 0xFFC5,
  F9 = 0xFFC6,
}

local KEY_ESCAPE = 0xFF1B
local KEY_BACKSPACE = 0xFF08

local EXCLUDED_TAGS = {
  "punct",
  "raw",
  "url",
  "email",
  "reverse_lookup",
  "radical_lookup",
  "predictor",
  "predict",
  "calculator",
  "expression",
  "date",
  "time",
  "datetime",
  "unicode",
  "number",
  "rmb",
  "symbol",
  "symbols",
  "emoji",
  "command",
  "add_user_dict",
}

local function warn_once(env, key, message)
  if not env then
    return
  end
  env._hare_warned = env._hare_warned or {}
  if env._hare_warned[key] then
    return
  end
  env._hare_warned[key] = true
  if log and type(log.warning) == "function" then
    log.warning("[hare.symbols] " .. tostring(message))
  end
end

local function is_valid_utf8_string(s)
  if type(s) ~= "string" then
    return false
  end
  local n = #s
  if n == 0 or n > MAX_STRING_BYTES then
    return false
  end
  if string.find(s, "\0", 1, true) then
    return false
  end
  if utf8 and type(utf8.len) == "function" then
    local len = utf8.len(s)
    if not len or len == 0 then
      return false
    end
  end
  return true
end

local function is_valid_ascii_id(s)
  if type(s) ~= "string" or #s == 0 or #s > MAX_STRING_BYTES then
    return false
  end
  return string.match(s, "^[A-Za-z0-9_%-]+$") ~= nil
end

local function is_valid_pinyin_key(s)
  if type(s) ~= "string" or #s == 0 or #s > MAX_STRING_BYTES then
    return false
  end
  return string.match(s, "^[a-z]+$") ~= nil
end

-- Immutable validated index cache keyed weakly by loaded data table identity.
local index_cache = setmetatable({}, { __mode = "k" })

local function build_index(data)
  if type(data) ~= "table" then
    return nil, "data module did not return a table"
  end
  if data.version ~= 1 then
    return nil, "unsupported data version"
  end
  local entries = data.entries
  if type(entries) ~= "table" then
    return nil, "entries field must be an array table"
  end
  local count = #entries
  if count == 0 or count > MAX_GROUPS then
    return nil, "entries count out of bounds"
  end

  local by_id = {}
  local by_pinyin = {}
  local by_word = {}

  for i = 1, count do
    local entry = entries[i]
    if type(entry) ~= "table" then
      return nil, "entry is not a table"
    end
    local id = entry.id
    if not is_valid_ascii_id(id) then
      return nil, "invalid entry id"
    end
    if by_id[id] then
      return nil, "duplicate entry id"
    end

    local symbols = entry.symbols
    if type(symbols) ~= "table" or #symbols == 0 or #symbols > MAX_SYMBOLS_PER_GROUP then
      return nil, "invalid symbols list"
    end
    local sym_copy = {}
    local sym_seen = {}
    for j = 1, #symbols do
      local sym = symbols[j]
      if not is_valid_utf8_string(sym) then
        return nil, "invalid symbol string"
      end
      if sym_seen[sym] then
        return nil, "duplicate symbol within group"
      end
      sym_seen[sym] = true
      sym_copy[j] = sym
    end

    local group = {
      id = id,
      symbols = sym_copy,
    }
    by_id[id] = group

    local pinyin = entry.pinyin
    if pinyin ~= nil then
      if type(pinyin) ~= "table" or #pinyin > MAX_ALIASES_PER_KIND then
        return nil, "invalid pinyin alias list"
      end
      for j = 1, #pinyin do
        local py = pinyin[j]
        if not is_valid_pinyin_key(py) then
          return nil, "invalid pinyin alias"
        end
        if by_pinyin[py] then
          return nil, "ambiguous duplicate pinyin alias"
        end
        by_pinyin[py] = group
      end
    end

    local words = entry.words
    if words ~= nil then
      if type(words) ~= "table" or #words > MAX_ALIASES_PER_KIND then
        return nil, "invalid word alias list"
      end
      for j = 1, #words do
        local w = words[j]
        if not is_valid_utf8_string(w) then
          return nil, "invalid word alias"
        end
        if by_word[w] then
          return nil, "ambiguous duplicate word alias"
        end
        by_word[w] = group
      end
    end
  end

  return {
    by_id = by_id,
    by_pinyin = by_pinyin,
    by_word = by_word,
  }, nil
end

local function load_symbol_index(env)
  local ok, data = pcall(require, "hare.symbols_data")
  if not ok then
    warn_once(env, "data_load", "failed to load hare.symbols_data")
    return nil
  end
  if type(data) ~= "table" then
    warn_once(env, "data_invalid", "hare.symbols_data returned non-table")
    return nil
  end
  local cached = index_cache[data]
  if cached ~= nil then
    if cached == false then
      warn_once(env, "data_invalid", "hare.symbols_data validation failed")
      return nil
    end
    return cached
  end
  local idx, err = build_index(data)
  if not idx then
    index_cache[data] = false
    warn_once(env, "data_invalid", "hare.symbols_data invalid: " .. tostring(err))
    return nil
  end
  index_cache[data] = idx
  return idx
end

local function normalize_pinyin(raw)
  if type(raw) ~= "string" or #raw == 0 or #raw > MAX_STRING_BYTES then
    return nil
  end
  if not string.match(raw, "^[a-z][a-z' _]*$") then
    return nil
  end
  if not string.match(raw, "[a-z]$") then
    return nil
  end
  local stripped = string.gsub(raw, "[' _]", "")
  if #stripped == 0 then
    return nil
  end
  return stripped
end

local function segment_has_excluded_tag(seg)
  if not seg or type(seg.has_tag) ~= "function" then
    return true
  end
  for i = 1, #EXCLUDED_TAGS do
    if seg:has_tag(EXCLUDED_TAGS[i]) then
      return true
    end
  end
  return false
end

local function is_segment_eligible(seg)
  if not seg then
    return false
  end
  local status = seg.status
  if status == "kConfirmed" or status == "kSelected" then
    return false
  end
  if not seg:has_tag("abc") then
    return false
  end
  if segment_has_excluded_tag(seg) then
    return false
  end
  return true
end

-- Returns active_seg, raw_segment_text when the context is eligible, else nil.
local function get_eligible_active_segment(context)
  if not context then
    return nil, nil
  end
  if not context:get_option(SWITCH_NAME) then
    return nil, nil
  end
  if context:get_option("ascii_mode") then
    return nil, nil
  end
  if not context:is_composing() then
    return nil, nil
  end
  local comp = context.composition
  if not comp or comp:empty() then
    return nil, nil
  end
  local seg = comp:back()
  if not seg or not is_segment_eligible(seg) then
    return nil, nil
  end
  local input_str = context.input or ""
  local input_len = #input_str
  if seg.start < 0 or seg._end <= seg.start or seg._end ~= input_len then
    return nil, nil
  end
  if context.caret_pos ~= input_len then
    return nil, nil
  end
  local raw = string.sub(input_str, seg.start + 1, seg._end)
  if #raw == 0 then
    return nil, nil
  end
  local first_byte = string.sub(raw, 1, 1)
  if first_byte == "/" or first_byte == "`" then
    return nil, nil
  end
  return seg, raw
end

local function is_full_span(cand, seg_start, seg_end)
  return cand ~= nil and cand.start == seg_start and cand._end == seg_end
end

local function resolve_group_from_candidates(index, raw, seg_start, seg_end, native_cands, highlighted)
  -- 1. Explicit expansion: highlighted full-span native candidate exact Hanzi text.
  if highlighted and highlighted.type ~= CAND_TYPE and is_full_span(highlighted, seg_start, seg_end) then
    local g = index.by_word[highlighted.text]
    if g then
      return g
    end
  end

  -- 2. First full-span native candidate exact Hanzi text.
  local first_native = native_cands[1]
  if first_native and is_full_span(first_native, seg_start, seg_end) then
    local g = index.by_word[first_native.text]
    if g then
      return g
    end
  end

  -- 3. Exact normalized raw pinyin.
  local py = normalize_pinyin(raw)
  if py then
    local g = index.by_pinyin[py]
    if g then
      return g
    end
  end

  -- 4. Remaining inspected top full-span native candidates.
  for i = 2, #native_cands do
    local c = native_cands[i]
    if c and is_full_span(c, seg_start, seg_end) then
      local g = index.by_word[c.text]
      if g then
        return g
      end
    end
  end

  return nil
end

local function effective_page_size(env)
  local schema = env and env.engine and env.engine.schema
  if schema then
    local ps = schema.page_size
    if type(ps) == "number" and ps >= 1 then
      return ps
    end
    local cfg = schema.config
    if cfg then
      local cfg_ps = cfg:get_int("menu/page_size")
      if type(cfg_ps) == "number" and cfg_ps >= 1 then
        return cfg_ps
      end
    end
  end
  return 5
end

-- Shared candidate lookup window used by both normal insertion and F8 expansion
-- so page_size=2 never disagrees between normal mode and explicit expansion.
local function lookup_window_limit(page_size)
  if type(page_size) ~= "number" or page_size < 2 then
    return 1
  end
  local limit = page_size - 1
  if limit > 3 then
    limit = 3
  end
  return limit
end

local function filter_component_base_name(spec)
  if type(spec) ~= "string" or #spec == 0 then
    return nil
  end
  local at = string.find(spec, "@", 1, true)
  if at then
    return string.sub(spec, 1, at - 1)
  end
  return spec
end

local function check_terminal_uniquifier(env)
  local schema = env and env.engine and env.engine.schema
  local cfg = schema and schema.config
  if not cfg then
    return false
  end
  local list = cfg:get_list("engine/filters")
  if not list or list.size == 0 then
    return false
  end
  for i = 0, list.size - 1 do
    local v = list:get_value_at(i)
    local s = v and v:get_string()
    if type(s) ~= "string" or #s == 0 then
      return false
    end
  end
  local last_val = list:get_value_at(list.size - 1)
  local last_str = last_val and last_val:get_string()
  return filter_component_base_name(last_str) == "uniquifier"
end

local function key_matches_config_value(key_name, value)
  if type(value) ~= "string" or #value == 0 then
    return false
  end
  if value == key_name then
    return true
  end
  return false
end

local function config_list_contains_key(cfg, path, key_name)
  local list = cfg:get_list(path)
  if not list then
    return false
  end
  for i = 0, list.size - 1 do
    local v = list:get_value_at(i)
    if v and key_matches_config_value(key_name, v:get_string()) then
      return true
    end
  end
  return false
end

local function config_bindings_contains_key(cfg, path, key_name)
  local list = cfg:get_list(path)
  if not list then
    return false
  end
  for i = 0, list.size - 1 do
    local item = list:get_at(i)
    local m = item and item:get_map()
    if m then
      local acc = m:get_value("accept")
      if acc and key_matches_config_value(key_name, acc:get_string()) then
        return true
      end
    end
  end
  return false
end

local function config_map_keys_contains_key(cfg, path, key_name)
  local m = cfg:get_map(path)
  if not m then
    return false
  end
  local keys = m:keys()
  if type(keys) ~= "table" then
    return false
  end
  for i = 1, #keys do
    if key_matches_config_value(key_name, keys[i]) then
      return true
    end
  end
  return false
end

local function expand_key_has_config_conflict(cfg, key_name)
  if not cfg then
    return false
  end
  if config_list_contains_key(cfg, "switcher/hotkeys", key_name) then
    return true
  end
  if config_bindings_contains_key(cfg, "key_binder/bindings", key_name) then
    return true
  end
  if config_map_keys_contains_key(cfg, "editor/bindings", key_name) then
    return true
  end
  if config_map_keys_contains_key(cfg, "navigator/bindings", key_name) then
    return true
  end
  if config_map_keys_contains_key(cfg, "selector/bindings", key_name) then
    return true
  end
  local trigger_paths = {
    "key_binder/tips_key",
    "super_tips/tips_key",
    "tips/key",
    "key_binder/search",
  }
  for i = 1, #trigger_paths do
    local val = cfg:get_string(trigger_paths[i])
    if key_matches_config_value(key_name, val) then
      return true
    end
  end
  return false
end

local function make_symbol_candidate(symbol, seg_start, seg_end, preedit)
  local cand = Candidate(CAND_TYPE, seg_start, seg_end, symbol, "")
  if preedit and #preedit > 0 then
    cand.preedit = preedit
  end
  cand.quality = 0.0
  return cand
end

-- ============================================================================
-- Processor: lua_processor@*hare.symbols*P
-- ============================================================================

local P = {}

local function clear_expansion_state(env, context, refresh)
  local had_state = env.hare_state ~= nil
  env.hare_state = nil
  if context then
    local cur = context:get_property(PROP_GROUP)
    if cur and #cur > 0 then
      had_state = true
      context:set_property(PROP_GROUP, "")
    end
    if refresh and had_state and not env.hare_refreshing and context:is_composing() then
      env.hare_refreshing = true
      context:refresh_non_confirmed_composition()
      env.hare_refreshing = false
    end
  end
end

local function state_matches_context(state, context)
  if not state or not context then
    return false
  end
  if not context:is_composing() or context:get_option("ascii_mode") or not context:get_option(SWITCH_NAME) then
    return false
  end
  if context.input ~= state.raw_input or context.caret_pos ~= state.caret_pos then
    return false
  end
  local comp = context.composition
  if not comp or comp:empty() then
    return false
  end
  local seg = comp:back()
  if not seg or seg.start ~= state.segment_start or seg._end ~= state.segment_end then
    return false
  end
  if not is_segment_eligible(seg) then
    return false
  end
  return true
end

function P.init(env)
  env.hare_index = load_symbol_index(env)
  env.hare_state = nil
  env.hare_refreshing = false
  env.hare_expand_keycode = nil
  env.hare_conns = {}

  local schema = env.engine and env.engine.schema
  local cfg = schema and schema.config
  local key_name = "F8"
  if cfg then
    local configured = cfg:get_string("hare_symbols/expand_key")
    if type(configured) == "string" and #configured > 0 then
      key_name = configured
    end
  end

  local keycode = ALLOWED_EXPAND_KEYS[key_name]
  if not keycode then
    warn_once(env, "bad_key", "invalid hare_symbols/expand_key; expansion disabled")
  elseif expand_key_has_config_conflict(cfg, key_name) then
    warn_once(env, "key_conflict", "configured expand_key conflicts with schema bindings; expansion disabled")
  else
    env.hare_expand_keycode = keycode
  end

  local context = env.engine and env.engine.context
  if context then
    -- Connect update_notifier in group 0 so stale expansion state is cleared
    -- before normal engine recomposition runs.
    local c_update = context.update_notifier:connect(function(ctx)
      if env.hare_refreshing or not env.hare_state then
        return
      end
      if not state_matches_context(env.hare_state, ctx) then
        clear_expansion_state(env, ctx, false)
      end
    end, 0)
    table.insert(env.hare_conns, c_update)

    local c_commit = context.commit_notifier:connect(function(ctx)
      if env.hare_state or #(ctx:get_property(PROP_GROUP) or "") > 0 then
        clear_expansion_state(env, ctx, false)
      end
    end)
    table.insert(env.hare_conns, c_commit)

    local c_select = context.select_notifier:connect(function(ctx)
      if env.hare_refreshing then
        return
      end
      if env.hare_state or #(ctx:get_property(PROP_GROUP) or "") > 0 then
        clear_expansion_state(env, ctx, false)
      end
    end)
    table.insert(env.hare_conns, c_select)

    local c_option = context.option_update_notifier:connect(function(ctx, name)
      if env.hare_refreshing then
        return
      end
      if name == SWITCH_NAME and not ctx:get_option(SWITCH_NAME) then
        clear_expansion_state(env, ctx, true)
      elseif name == "ascii_mode" and ctx:get_option("ascii_mode") then
        clear_expansion_state(env, ctx, false)
      end
    end)
    table.insert(env.hare_conns, c_option)
  end
end

function P.fini(env)
  if env.hare_conns then
    for i = 1, #env.hare_conns do
      local conn = env.hare_conns[i]
      if conn and type(conn.disconnect) == "function" then
        conn:disconnect()
      end
    end
    env.hare_conns = nil
  end
  local context = env.engine and env.engine.context
  if context then
    clear_expansion_state(env, context, false)
  else
    env.hare_state = nil
  end
  env.hare_index = nil
end

function P.func(key, env)
  if not key or key:release() then
    return kNoop
  end
  local context = env.engine and env.engine.context
  if not context or not env.hare_index then
    return kNoop
  end

  local has_mod = key:ctrl() or key:alt() or key:super() or key:shift()
  local code = key.keycode

  if env.hare_state then
    if not state_matches_context(env.hare_state, context) then
      clear_expansion_state(env, context, false)
    else
      local is_cancel = (not has_mod) and (
        code == KEY_ESCAPE or
        code == KEY_BACKSPACE or
        (env.hare_expand_keycode ~= nil and code == env.hare_expand_keycode)
      )
      if is_cancel then
        local prev_index = env.hare_state.previous_index
        env.hare_state = nil
        env.hare_refreshing = true
        context:set_property(PROP_GROUP, "")
        context:refresh_non_confirmed_composition()
        if type(prev_index) == "number" and prev_index >= 0 then
          context:highlight(prev_index)
        end
        env.hare_refreshing = false
        return kAccepted
      end

      -- Delegate all other keys (including modified combos such as Ctrl+F8 or
      -- Shift+F8, paging, navigation, selection, and ordinary typing) to Rime
      -- without clearing expansion prematurely. Group-0 update_notifier and
      -- select/commit/option notifiers invalidate expansion whenever actual
      -- composition, caret, selection, or option changes occur.
      return kNoop
    end
  end

  if env.hare_expand_keycode == nil or has_mod or code ~= env.hare_expand_keycode then
    return kNoop
  end

  local seg, raw = get_eligible_active_segment(context)
  if not seg or not raw then
    return kNoop
  end

  local prev_index = seg.selected_index
  if type(prev_index) ~= "number" or prev_index < 0 then
    prev_index = 0
  end

  local highlighted = seg:get_candidate_at(prev_index)
  local inspect_limit = lookup_window_limit(effective_page_size(env))
  local native_cands = {}
  local scan_index = 0
  local max_scan = 12
  while #native_cands < inspect_limit and scan_index < max_scan do
    local c = seg:get_candidate_at(scan_index)
    if not c then
      break
    end
    if c.type ~= CAND_TYPE then
      native_cands[#native_cands + 1] = c
    end
    scan_index = scan_index + 1
  end

  local group = resolve_group_from_candidates(
    env.hare_index, raw, seg.start, seg._end, native_cands, highlighted
  )
  if not group then
    return kNoop
  end

  env.hare_state = {
    group_id = group.id,
    raw_input = context.input,
    caret_pos = context.caret_pos,
    segment_start = seg.start,
    segment_end = seg._end,
    previous_index = prev_index,
  }

  env.hare_refreshing = true
  context:set_property(PROP_GROUP, group.id)
  context:refresh_non_confirmed_composition()
  env.hare_refreshing = false

  -- Verify refreshed menu starts with the expected Hare symbol at index 0.
  local new_comp = context.composition
  local new_seg = new_comp and (not new_comp:empty()) and new_comp:back() or nil
  local first_cand = new_seg and new_seg:get_candidate_at(0) or nil
  local verified = first_cand ~= nil
    and first_cand.type == CAND_TYPE
    and first_cand.text == group.symbols[1]
    and new_seg.selected_index == 0

  if not verified then
    env.hare_state = nil
    env.hare_refreshing = true
    context:set_property(PROP_GROUP, "")
    context:refresh_non_confirmed_composition()
    if prev_index >= 0 then
      context:highlight(prev_index)
    end
    env.hare_refreshing = false
    return kNoop
  end

  return kAccepted
end

-- ============================================================================
-- Filter: lua_filter@*hare.symbols*F
-- ============================================================================

local F = {}

function F.init(env)
  env.hare_index = load_symbol_index(env)
  env.hare_has_terminal_uniquifier = check_terminal_uniquifier(env)
end

function F.fini(env)
  env.hare_index = nil
  env.hare_has_terminal_uniquifier = false
end

function F.tags_match(seg, env)
  if not env or not env.hare_index then
    return false
  end
  return is_segment_eligible(seg)
end

function F.func(input, env)
  local index = env and env.hare_index
  local context = env and env.engine and env.engine.context
  if not index or not context then
    for cand in input:iter() do
      yield(cand)
    end
    return
  end

  local seg, raw = get_eligible_active_segment(context)
  if not seg or not raw then
    for cand in input:iter() do
      yield(cand)
    end
    return
  end

  local seg_start = seg.start
  local seg_end = seg._end

  -- Expanded mode: yield exact ordered group symbols and no ordinary candidates.
  local expanded_id = context:get_property(PROP_GROUP)
  if type(expanded_id) == "string" and #expanded_id > 0 then
    local group = index.by_id[expanded_id]
    if group then
      local preedit = raw
      for cand in input:iter() do
        if is_full_span(cand, seg_start, seg_end) and type(cand.preedit) == "string" and #cand.preedit > 0 then
          preedit = cand.preedit
        end
        break
      end
      local syms = group.symbols
      for i = 1, #syms do
        yield(make_symbol_candidate(syms[i], seg_start, seg_end, preedit))
      end
      return
    end
  end

  -- Normal page-1 insertion mode.
  local page_size = effective_page_size(env)
  if page_size < 2 then
    for cand in input:iter() do
      yield(cand)
    end
    return
  end

  local has_uniq = env.hare_has_terminal_uniquifier == true
  local inspect_limit = lookup_window_limit(page_size)

  -- Phase 1: buffer at most `inspect_limit` visible native candidates.
  local buffer = {}
  local visible_prefix = {}
  local prefix_seen = has_uniq and {} or nil
  local resolved = false
  local group = nil
  local primary = nil
  local preedit = raw
  local rank1_is_primary = false
  local inserted = false
  local visible_non_primary = 0
  local page1_seen = has_uniq and {} or nil

  local function emit_native(cand)
    if cand.text == primary then
      if rank1_is_primary and not inserted then
        inserted = true
        yield(cand)
      end
      -- Suppress duplicate or relocated primary symbol.
      return
    end
    yield(cand)
    if not inserted and not rank1_is_primary then
      local counts_as_visible = true
      if has_uniq then
        if page1_seen[cand.text] then
          counts_as_visible = false
        else
          page1_seen[cand.text] = true
        end
      end
      if counts_as_visible then
        visible_non_primary = visible_non_primary + 1
        if visible_non_primary == page_size - 1 then
          yield(make_symbol_candidate(primary, seg_start, seg_end, preedit))
          inserted = true
          page1_seen = nil
        end
      end
    end
  end

  local function finish_buffering()
    resolved = true
    if #visible_prefix == 0 then
      return
    end
    group = resolve_group_from_candidates(index, raw, seg_start, seg_end, visible_prefix, nil)
    if not group then
      for i = 1, #buffer do
        yield(buffer[i])
      end
      buffer = nil
      return
    end

    primary = group.symbols[1]
    for i = 1, #visible_prefix do
      local c = visible_prefix[i]
      if is_full_span(c, seg_start, seg_end) and type(c.preedit) == "string" and #c.preedit > 0 then
        preedit = c.preedit
        break
      end
    end

    if visible_prefix[1].text == primary then
      rank1_is_primary = true
    end

    for i = 1, #buffer do
      emit_native(buffer[i])
    end
    buffer = nil
  end

  for cand in input:iter() do
    if not resolved then
      buffer[#buffer + 1] = cand
      local newly_visible = true
      if has_uniq then
        if prefix_seen[cand.text] then
          newly_visible = false
        else
          prefix_seen[cand.text] = true
        end
      end
      if newly_visible then
        visible_prefix[#visible_prefix + 1] = cand
      end
      if #visible_prefix >= inspect_limit or #buffer >= MAX_RAW_BUFFER then
        finish_buffering()
      end
    elseif group then
      emit_native(cand)
    else
      yield(cand)
    end
  end

  if not resolved then
    finish_buffering()
  end

  if group and not rank1_is_primary and not inserted and visible_non_primary > 0 then
    yield(make_symbol_candidate(primary, seg_start, seg_end, preedit))
  end
end

M.P = P
M.F = F
return M
