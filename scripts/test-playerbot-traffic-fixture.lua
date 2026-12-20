-- Run from the repository root: lua scripts/test-playerbot-traffic-fixture.lua
-- Drives server/tests/playerbot_traffic.lua through mocked engine calls and
-- checks it against the C++ goals in fixture_driver.cpp, which it duplicates.
local names = {"Bot One", "Bot Two", "Bot Three", "Bot Four"}

local function key(x, y) return x .. "," .. y end
-- Lua 5.1 compares tables with __eq only when both share the metamethod.
local positionMeta = {__eq = function(a, b) return a.x == b.x and a.y == b.y and a.z == b.z end}

local function cppGoals()
    local source = assert(io.open("server/src/playerbot/core/fixture_driver.cpp")):read("*a")
    local body = assert(source:match("std::vector<Position> passageGoals%(.-\n%s*return {};"), "passageGoals not found")
    local deadEnd = {source:match("passageDeadEnd%((%d+), (%d+), 7%)")}
    local goals, fixture = {passage_jam = {}, passage_head_on = {}}, nil
    for line in body:gmatch("[^\n]+") do
        if line:find("PassageFixture::Jam") then fixture = "passage_jam" end
        if line:find("PassageFixture::HeadOn") then fixture = "passage_head_on" end
        local bot, list = line:match('bot == "([^"]+)"%) return {(.*)};')
        if bot then
            local parsed = {}
            list = list:gsub("Position%((%d+), (%d+), 7%)", "%1:%2"):gsub("passageDeadEnd", deadEnd[1] .. ":" .. deadEnd[2])
            for x, y in list:gmatch("(%d+):(%d+)") do parsed[#parsed + 1] = key(x, y) end
            goals[fixture][bot] = parsed
        end
    end
    return goals
end

local function run(mode, scenario)
    local tiles, players, events, printed, storage = {}, {}, {}, {}, {}
    local mapped = scenario.mapped
    local now = 0
    Position = function(x, y, z) return setmetatable({x = x, y = y, z = z}, positionMeta) end
    Tile = function(p)
        if mapped and p.x == mapped[1] and p.y == mapped[2] then return {} end
        return tiles[key(p.x, p.y)]
    end
    Game = {
        createTile = function(p) local t = {ground = false}; function t:isWalkable() return self.ground end
            tiles[key(p.x, p.y)] = t; return t end,
        createItem = function(id, _, p) assert(id == 4526); tiles[key(p.x, p.y)].ground = true; return {} end,
    }
    for i, name in ipairs(names) do
        local id = 268435456 + i
        local player = {id = id, name = name, position = Position(32000, 32000, 7), health = 100}
        function player:getId() return self.id end
        function player:getName() return self.name end
        function player:getClient() return {version = 0} end
        function player:isRemoved() return false end
        function player:getHealth() return self.health end
        function player:getMaxHealth() return 185 end
        function player:addHealth() end
        function player:getPosition() return self.position end
        function player:setDirection(d) self.direction = d end
        function player:teleportTo(p)
            assert(not storage[self.name], "placed after readiness")
            self.position = p; return true
        end
        function player:setStorageValue(k, v)
            assert(k == 50099 and v == 1)
            for _, other in ipairs(names) do
                assert(players[other].direction == DIRECTION_SOUTH, "released before every bot was placed")
            end
            storage[self.name] = true; return true
        end
        players[name], players[id] = player, player
    end
    Player = function(value) return players[value] end
    DIRECTION_SOUTH = 2
    os.getenv = function(name)
        if name == "PLAYERBOT_GAMEPLAY_MODE" then return mode end
        if name == "PLAYERBOT_TRAFFIC_DEADLINE_MS" then return "60000" end
    end
    os.mtime = function() return now end
    addEvent = function(fn, delay) events[#events + 1] = {fn, delay} end
    local login
    CreatureEvent = function(name)
        assert(name == "zzPlayerbotTraffic")
        local event = {}
        function event:register() login = self end
        return event
    end
    print = function(line) printed[#printed + 1] = line end
    dofile("server/tests/playerbot_traffic.lua")
    if not login then return {printed = printed, storage = storage} end
    for _, name in ipairs(names) do assert(login.onLogin(players[name]) == true) end
    local function step()
        local event = table.remove(events, 1)
        if not event then return false end
        now = now + event[2]
        local ok, err = pcall(event[1])
        if not ok then printed[#printed + 1] = "error " .. tostring(err) end
        return true
    end
    -- First setup builds the area; later login callbacks must be no-ops.
    for _ = 1, #names do step() end
    return {tiles = tiles, players = players, printed = printed, storage = storage, step = step,
        advance = function(ms) now = now + ms end}
end

local function output(state) return table.concat(state.printed, "\n") end

local cpp = cppGoals()
for _, mode in ipairs({"passage_jam", "passage_head_on"}) do
    local state = run(mode, {})
    for _, name in ipairs(names) do
        assert(state.storage[name], mode .. ": " .. name .. " not released")
        local p = state.players[name].position
        local tile = state.tiles[key(p.x, p.y)]
        assert(tile and tile:isWalkable(), mode .. ": " .. name .. " starts off the passage")
    end
    local function walkable(x, y) local t = state.tiles[key(x, y)]; return t and t:isWalkable() end
    local function neighbours(x, y)
        local n = 0
        for dx = -1, 1 do for dy = -1, 1 do
            if (dx ~= 0 or dy ~= 0) and walkable(x + dx, y + dy) then n = n + 1 end
        end end
        return n
    end
    if mode == "passage_jam" then
        local x, y = cpp[mode]["Bot Two"][1]:match("(%d+),(%d+)")
        x, y = tonumber(x), tonumber(y)
        assert(neighbours(x, y) == 1, "jam: shared goal is not a dead end")
        for dy = 1, 2 do assert(neighbours(x, y - dy) == 2, "jam: corridor is wider than one tile") end
        local start = state.players["Bot One"].position
        assert(start.x == x and start.y == y, "jam: Bot One must start in the dead end")
    else
        for x = 60405, 60409 do assert(neighbours(x, 60312) == 2 or x == 60405 or x == 60409, "head_on: corridor too wide") end
    end
    -- Walk every bot through the C++ goal sequence; the verifier must agree.
    local reached = {}
    for _, name in ipairs(names) do
        local goals = cpp[mode][name]
        assert(goals and #goals > 0, mode .. ": no C++ goals for " .. name)
        reached[name] = 0
    end
    local guard = 0
    repeat
        for _, name in ipairs(names) do
            local goals = cpp[mode][name]
            if reached[name] < #goals then
                reached[name] = reached[name] + 1
                local x, y = goals[reached[name]]:match("(%d+),(%d+)")
                state.players[name].position = Position(tonumber(x), tonumber(y), 7)
            end
        end
        guard = guard + 1
    until not state.step() or guard > 50
    local text = output(state)
    assert(text:find("PLAYERBOT_TRAFFIC PASS " .. mode, 1, true), mode .. ": verifier disagrees with C++ goals\n" .. text)
    assert(not text:find("FAILED", 1, true), text)

    local leaving = run(mode, {})
    leaving.players["Bot Three"].position = Position(60390, 60300, 7)
    leaving.step()
    assert(output(leaving):find("PLAYERBOT_TRAFFIC FAILED " .. mode .. " Bot Three left", 1, true), output(leaving))

    local late = run(mode, {})
    late.advance(60001)
    late.step()
    assert(output(late):find("deadline 60000ms exceeded", 1, true), output(late))

    local overlap = run(mode, {mapped = mode == "passage_jam" and {60403, 60302} or {60407, 60312}})
    assert(output(overlap):find("overlaps mapped terrain", 1, true), output(overlap))
    for _, name in ipairs(names) do assert(not overlap.storage[name], "released despite mapped terrain") end
end

local unknown = run("bank_jam", {})
assert(#unknown.printed == 0 and not unknown.storage["Bot One"], "unrelated modes must not build the fixture")
io.write("PLAYERBOT_TRAFFIC_FIXTURE_CONTRACT PASS\n")
