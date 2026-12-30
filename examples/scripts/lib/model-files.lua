-- Reads 3D models from GLB and OBJ files, in the form that the functions of the engines take:
-- local model, problem = require('model-files')(file, options)
--
-- options.convert(x, y, z)   turns a direction or position from the axes of the file (Y up, right-handed) into those of the
--                            game, and returns it as a list
-- options.flip               the corners of each face go the other way round
-- options.uvFromTop          the second number of the uvs counts from the top of the picture, not from the bottom
-- options.real               'f': the game has vectors of floats (default); 'd': of doubles
-- options.most               how many points a part may have; nil: any number
-- options.animate            'objects': objects in a GLB file can move; 'bones': also those of characters; nil: nothing moves.
--                            Only for axes that `convert` puts into another order or direction, all with the same size
--
-- model.size .low            how large it is and where its lowest corner is, in the axes of the game
-- model.parts                one for each material, or more if it has too many points:
--   .points .normals .uvs    the bytes of the numbers: 3, 3 and 2 for each point
--   .triangles               the bytes of three integers for each, which count from 0
--   .count .name             how many points it has, and the name of the material; .key is the same for the same material
--   .image .picture          the colours: the bytes of a PNG or JPG, or its file; or both nil
--   .colour .linear          { r, g, b } as in pictures, and as light; may be nil
--   .look                    of GLB files, how else it looks: .bumps and .surface, the bytes of the normal map and of the map of
--                            roughness (green) and metal (blue), or nil; .bumpy, .metal, .rough, .alpha and .cutoff, numbers;
--                            .see, 'MASK' or 'BLEND' if one can look through it; .double, true if both sides are visible;
--                            .light, { r, g, b }, how much it shines by itself, and .glow, the bytes of a picture of where;
--                            .shade, those of a map of corners that get less light (red), and .shady, how much less
--   .node                    which of the nodes it belongs to; nil: to none, it does not move
--   .bones .skin             if bones move it: the bytes of four floats, how much, and four integers, by which bone, for each
--                            point; .skin.nodes are the bones, .skin.binds the bytes of a matrix of 16 floats for each
-- model.nodes                what moves, or nil; a node comes after the one it is in, .parent, and has a .translation, a
--                            .rotation (x, y, z, w), a .scale and a .name
-- model.animations           for model-animation.lua, which plays them; each has a .name and a .duration in seconds
-- model.stiff                true if there are bones that would move with 'bones'

local readObj, readGlb = require('obj'), require('glb')

return function(file, options)
  local kind = file:lower():match('%.(%w+)$')
  if kind == 'glb' then return readGlb(file, options) end
  if kind == 'gltf' or kind == 'fbx' then return nil, 'use a GLB file: the Assets list makes one when it imports an FBX file; Blender can export both' end
  local model, problem = readObj(file, options.convert, options.most)
  if not model then return nil, problem end
  local real = options.real or 'f'
  local three, two = '<' .. real:rep(3), '<' .. real:rep(2)
  for _, part in ipairs(model.parts) do
    part.count, part.key, part.linear = #part.points, part.name, part.colour
    for i, p in ipairs(part.points) do
      part.points[i] = string.pack(three, p[1], p[2], p[3])
      local n, uv = part.normals[i], part.uvs[i]
      part.normals[i] = string.pack(three, n[1], n[2], n[3])
      part.uvs[i] = string.pack(two, uv[1], options.uvFromTop and 1 - uv[2] or uv[2])
    end
    local t, bytes = part.triangles, {}
    for k = 1, #t, 3 do bytes[#bytes + 1] = string.pack('<i4i4i4', t[k], t[options.flip and k + 2 or k + 1], t[options.flip and k + 1 or k + 2]) end
    part.points, part.normals, part.uvs, part.triangles = table.concat(part.points), table.concat(part.normals), table.concat(part.uvs), table.concat(bytes)
  end
  model.animations = {}
  return model
end
