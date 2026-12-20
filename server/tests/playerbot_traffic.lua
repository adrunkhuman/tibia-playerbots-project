-- Mounted only by compose.playerbot-traffic.yaml (#364). Builds an isolated
-- synthetic passage, places the four seeded bots once all are online, and
-- verifies arrival from sampled positions. Movement stays with the controllers;
-- goals must match passageGoals() in playerbot/core/fixture_driver.cpp.
local mode = os.getenv("PLAYERBOT_GAMEPLAY_MODE") or ""
local layouts = {
    passage_jam = {
        -- Ebenizer bank shape: a room, a one-tile corridor, a dead end at its foot.
        rects = {{60400, 60296, 60406, 60300}, {60403, 60301, 60403, 60304}},
        bots = {
            ["Bot One"] = {start = {60403, 60304}, goals = {{60400, 60296}}},
            ["Bot Two"] = {start = {60403, 60303}, goals = {{60403, 60304}, {60406, 60296}}},
            ["Bot Three"] = {start = {60403, 60302}, goals = {{60403, 60304}, {60400, 60298}}},
            ["Bot Four"] = {start = {60403, 60301}, goals = {{60403, 60304}, {60406, 60298}}},
        },
    },
    passage_head_on = {
        -- Two rooms joined by a five-tile corridor; two bots walk it from both ends.
        rects = {{60400, 60310, 60404, 60314}, {60405, 60312, 60409, 60312}, {60410, 60310, 60414, 60314}},
        bots = {
            ["Bot One"] = {start = {60405, 60312}, goals = {{60413, 60312}}},
            ["Bot Two"] = {start = {60409, 60312}, goals = {{60401, 60312}}},
            ["Bot Three"] = {start = {60400, 60310}, goals = {{60400, 60310}}},
            ["Bot Four"] = {start = {60414, 60314}, goals = {{60414, 60314}}},
        },
    },
}
local layout = layouts[mode]
if not layout then return end

local readyStorage = 50099 -- Must match gameplayFixtureReadyStorage.
local groundItem = 4526
local deadlineMs = tonumber(os.getenv("PLAYERBOT_TRAFFIC_DEADLINE_MS") or "") or 240000
local names = {"Bot One", "Bot Two", "Bot Three", "Bot Four"}
local state

local function position(xy) return Position(xy[1], xy[2], 7) end

local function inside(p)
    if p.z ~= 7 then return false end
    for _, r in ipairs(layout.rects) do
        if p.x >= r[1] and p.x <= r[3] and p.y >= r[2] and p.y <= r[4] then return true end
    end
    return false
end

local function fail(reason)
    print("PLAYERBOT_TRAFFIC FAILED " .. mode .. " " .. reason)
    io.flush()
    state.done = true
    error(reason)
end

local function sample()
    if not state or state.done then return end
    local elapsed = os.mtime() - state.startedAt
    if elapsed > deadlineMs then fail("deadline " .. deadlineMs .. "ms exceeded") end
    local finished = true
    for _, name in ipairs(names) do
        local bot = state.bots[name]
        local player = Player(bot.id)
        if not player or player:isRemoved() or player:getHealth() <= 0 then fail(name .. " disappeared or died") end
        local p = player:getPosition()
        if not inside(p) then fail(name .. " left the synthetic passage area") end
        local goals = layout.bots[name].goals
        if bot.reached < #goals and p == position(goals[bot.reached + 1]) then
            bot.reached = bot.reached + 1
            print(string.format('{"component":"playerbot","event":"traffic_fixture","source":"lua_position_verifier",' ..
                '"scenario":"%s","bot":"%s","phase":"reached","goal":%d,"goals":%d,"x":%d,"y":%d,"elapsed_ms":%d}',
                mode, name, bot.reached, #goals, p.x, p.y, elapsed))
        end
        if bot.reached < #goals then finished = false end
    end
    if finished then
        state.done = true
        print(string.format("PLAYERBOT_TRAFFIC PASS %s elapsed_ms=%d", mode, elapsed))
        io.flush()
        return
    end
    addEvent(sample, 200)
end

local function setup()
    if state then return end
    for _, name in ipairs(names) do
        if not Player(name) then return end
    end
    state = {bots = {}, done = false}
    for _, r in ipairs(layout.rects) do
        for x = r[1], r[3] do
            for y = r[2], r[4] do
                local p = Position(x, y, 7)
                if Tile(p) then fail("synthetic passage overlaps mapped terrain") end
                local tile = Game.createTile(p)
                if not (tile and Game.createItem(groundItem, 1, p) and tile:isWalkable()) then
                    fail("synthetic passage ground failed")
                end
            end
        end
    end
    for _, name in ipairs(names) do
        local player = Player(name)
        local spec = layout.bots[name]
        if not player:teleportTo(position(spec.start)) then fail("could not place " .. name) end
        -- Everyone arrived walking south: the leaver into the dead end, the rest behind it.
        player:setDirection(DIRECTION_SOUTH)
        player:addHealth(player:getMaxHealth())
        state.bots[name] = {id = player:getId(), reached = 0}
    end
    state.startedAt = os.mtime()
    print(string.format('{"component":"playerbot","event":"traffic_fixture","source":"lua_setup",' ..
        '"scenario":"%s","phase":"start"}', mode))
    -- Release all controllers together, after every bot stands in place.
    for _, name in ipairs(names) do
        if not Player(name):setStorageValue(readyStorage, 1) then fail("readiness failed for " .. name) end
    end
    addEvent(sample, 200)
end

local login = CreatureEvent("zzPlayerbotTraffic")
function login.onLogin(player)
    if player:getClient().version ~= 0 then return true end
    for _, name in ipairs(names) do
        if player:getName() == name then
            addEvent(setup, 500)
            break
        end
    end
    return true
end
login:register()
