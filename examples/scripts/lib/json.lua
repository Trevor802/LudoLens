-- Reads JSON: local value = require('json')(text). Objects and lists become tables, null becomes nil.
-- Raises an error that tells where the text is wrong.

local escapes = { b = '\b', f = '\f', n = '\n', r = '\r', t = '\t', ['"'] = '"', ['\\'] = '\\', ['/'] = '/' }
local words = { ['true'] = true, ['false'] = false }

return function(text)
  local value

  local function wrong(at) error('the JSON is wrong at character ' .. at, 0) end
  local function skip(at) return text:find('[^ \t\r\n]', at) or #text + 1 end

  local function string(at)   -- `at` is that of the first quote
    local from, parts = at + 1, {}
    while true do
      local stop = text:find('["\\]', from) or wrong(at)
      parts[#parts + 1] = text:sub(from, stop - 1)
      if text:sub(stop, stop) == '"' then return table.concat(parts), stop + 1 end
      local c = text:sub(stop + 1, stop + 1)
      if c == 'u' then
        local code = tonumber(text:match('^%x%x%x%x', stop + 2) or wrong(stop), 16)
        from = stop + 6
        local low = code >= 0xD800 and code < 0xDC00 and text:match('^\\u([dD][c-fC-F]%x%x)', from)
        if low then
          code = 0x10000 + (code - 0xD800) * 0x400 + tonumber(low, 16) - 0xDC00
          from = from + 6
        end
        parts[#parts + 1] = utf8.char(code)
      else
        parts[#parts + 1] = escapes[c] or wrong(stop)
        from = stop + 2
      end
    end
  end

  -- What is between two brackets. `one` reads an item and returns where it ends.
  local function items(at, last, one)
    at = skip(at + 1)
    if text:sub(at, at) == last then return at + 1 end
    while true do
      at = skip(one(at))
      local c = text:sub(at, at)
      if c == last then return at + 1 end
      if c ~= ',' then wrong(at) end
      at = skip(at + 1)
    end
  end

  function value(at)
    local c, out = text:sub(at, at), nil
    if c == '{' then
      out = {}
      return out, items(at, '}', function(i)
        if text:sub(i, i) ~= '"' then wrong(i) end
        local name
        name, i = string(i)
        i = skip(i)
        if text:sub(i, i) ~= ':' then wrong(i) end
        out[name], i = value(skip(i + 1))
        return i
      end)
    elseif c == '[' then
      out = {}
      local n = 0
      return out, items(at, ']', function(i)
        n = n + 1
        out[n], i = value(i)
        return i
      end)
    elseif c == '"' then return string(at)
    end
    local word = text:match('^%a+', at)
    if word == 'null' then return nil, at + 4 end
    if words[word] ~= nil then return words[word], at + #word end
    local number = text:match('^-?%d[%d.eE+-]*', at)
    return tonumber(number) or wrong(at), at + #number
  end

  local out, after = value(skip(1))
  if text:find('[^ \t\r\n%z]', after) then wrong(after) end
  return out
end
