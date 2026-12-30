-- local bytes = require('png')(width, height, function(x, y) return r, g, b, a end): a small PNG file with these colours, 0 to 255 each; without a it is solid.
-- x and y count from 0 at the top left. It is not compressed, so width * (height + 1) * 4 must stay below 65000.

local sums = {}
for i = 0, 255 do
  local c = i
  for _ = 1, 8 do c = c & 1 == 1 and 0xEDB88320 ~ (c >> 1) or c >> 1 end
  sums[i] = c
end

local function chunk(kind, data)
  local text, c = kind .. data, 0xFFFFFFFF
  for i = 1, #text do c = sums[(c ~ text:byte(i)) & 255] ~ (c >> 8) end
  return string.pack('>I4', #data) .. text .. string.pack('>I4', c ~ 0xFFFFFFFF)
end

return function(width, height, colour)
  local dots = {}
  for y = 0, height - 1 do
    dots[#dots + 1] = '\0'
    for x = 0, width - 1 do
      local r, g, b, a = colour(x, y)
      dots[#dots + 1] = string.char(r, g, b, a or 255)
    end
  end
  local all = table.concat(dots)
  local a, b = 1, 0
  for i = 1, #all do a = (a + all:byte(i)) % 65521 b = (b + a) % 65521 end
  return '\137PNG\r\n\26\n' .. chunk('IHDR', string.pack('>I4I4BBBBB', width, height, 8, 6, 0, 0, 0))
    .. chunk('IDAT', '\x78\x01\1' .. string.pack('<I2I2', #all, ~#all & 0xFFFF) .. all .. string.pack('>I4', b << 16 | a)) .. chunk('IEND', '')
end
