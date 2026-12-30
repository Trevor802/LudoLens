-- The part of game-effects.lua for Unity: copies of objects that have a ParticleSystem, without the scripts on them.

local by = {}
local Particles = Lens.class('UnityEngine.ParticleSystem')
local Object, GameObject = Lens.class('UnityEngine.Object'), Lens.class('UnityEngine.GameObject')
local kind = Lens.typeof(Particles)

local function component(object, type) return object['GetComponent(Type)'](object, type) end
local function inside(object, type) return object['GetComponentsInChildren(Type,Boolean)'](object, type, true) end

-- By name: the object with the outermost ParticleSystem of each.
function by.all()
  local found = {}
  local ok, list = pcall(function() return Lens.class('UnityEngine.Resources')['FindObjectsOfTypeAll(Type)'](kind) end)
  local function see(particles)
    pcall(function()
      local transform = particles.transform
      while transform.parent and component(transform.parent.gameObject, kind) do transform = transform.parent end
      local object = transform.gameObject
      local name = object.name:gsub('%s*%(Clone%)', '')
      if name ~= 'LudoLens effect' and not found[name] then found[name] = object end
    end)
  end
  if ok then for _, p in pairs(list) do see(p) end else for _, p in ipairs(Lens.instances(Particles)) do see(p) end end
  return found
end

local known = {}
function by.play(name, o)
  local ok, there = pcall(function() return known[name].name end)
  if not ok or not there then known = by.all() end
  local original = known[name]
  if not original then return nil, 'the game has no effect ' .. name .. ' loaded' end

  -- Made inside something that is switched off, nothing in it wakes up before its scripts are gone.
  local off = GameObject('LudoLens effect')
  off:SetActive(false)
  local object
  local made, problem = pcall(function()
    object = Object['Instantiate(Object,Transform)'](original, off.transform)
    for _, class in ipairs { 'MonoBehaviour', 'Joint', 'Joint2D', 'Rigidbody', 'Rigidbody2D', 'Collider', 'Collider2D' } do
      local there, type = pcall(function() return Lens.typeof(Lens.class('UnityEngine.' .. class)) end)
      if there then for _, c in pairs(inside(object, type)) do pcall(function() Object['DestroyImmediate(Object)'](c) end) end end
    end
    object.name = 'LudoLens effect'
  end)
  if not made then Object['Destroy(Object)'](off) return nil, problem end

  local transform = object.transform
  transform['SetParent(Transform,Boolean)'](transform, nil, false)
  Object['Destroy(Object)'](off)
  local on = o.on and (pcall(function() return o.on.gameObject end) and o.on.gameObject or o.on)
  transform.position = o.at or on.transform.position
  if o.turn ~= 0 then
    transform['Rotate(Vector3,Single,Space)'](transform, { 0, 1, 0 }, o.turn, 0)   -- 0: the axis of the world
  end
  local all = inside(object, kind)
  if o.size ~= 1 then
    for _, p in pairs(all) do pcall(function() p.scalingMode = 0 end) end   -- 0: everything inside gets larger as well
    local s = transform.localScale
    transform.localScale = { s.x * o.size, s.y * o.size, s.z * o.size }
  end
  if on then transform['SetParent(Transform,Boolean)'](transform, on.transform, true) end
  for _, p in pairs(all) do p.gameObject:SetActive(true) end
  object:SetActive(true)
  local main = component(object, kind)
  main['Play(Boolean)'](main, true)

  local one = { object = object }
  function one.playing() return main['IsAlive(Boolean)'](main, true) end
  function one.stop() main['Stop(Boolean)'](main, true) end
  function one.remove() Object['Destroy(Object)'](object) end
  return one
end

return by
