#include "otpch.h"

#include "playerbot/nav/nav_snapshot.h"

#include "combat.h"
#include "housetile.h"
#include "item.h"
#include "map.h"
#include "teleport.h"
#include "tile.h"

#include <algorithm>
#include <cmath>
#include <deque>
#include <limits>
#include <mutex>

namespace playerbot {

namespace {
	constexpr std::array<uint16_t, 3> navLadderIds = {1386, 3678, 5543};
	constexpr std::array<uint16_t, 1> navDownUseIds = {430};
	constexpr std::array<uint16_t, 4> navRopeSpotIds = {384, 418, 8278, 8592};

	template<typename T, size_t N>
	bool navContains(const std::array<T, N>& arr, T val) {
		return std::find(arr.begin(), arr.end(), val) != arr.end();
	}

	bool blockedContains(const std::vector<uint64_t>& keys, const Position& p) {
		if (keys.empty()) return false;
		const uint64_t k = (static_cast<uint64_t>(p.z) << 32) | (static_cast<uint64_t>(p.x) << 16) | p.y;
		if (keys.size() <= 16) {
			for (uint64_t v : keys) if (v == k) return true;
			return false;
		}
		return std::binary_search(keys.begin(), keys.end(), k);
	}

	void encodeLiveTile(const Tile* tile, PlayerBotNavTile& outTile,
	                    std::optional<PlayerBotNavTileExtra>& outExtra)
	{
		outTile = {};
		outExtra.reset();
		if (!tile) return;

		uint16_t flags = 0;
		const Item* ground = tile->getGround();
		if (ground) {
			flags |= NAV_TILE_HAS_GROUND;
			outTile.groundSpeed = Item::items[ground->getID()].speed;
		}
		if (tile->hasFlag(TILESTATE_BLOCKSOLID)) flags |= NAV_TILE_BLOCK_SOLID;
		if (tile->hasFlag(TILESTATE_IMMOVABLEBLOCKSOLID)) flags |= NAV_TILE_IMMOVABLE_BLOCK;
		if (tile->hasProperty(CONST_PROP_BLOCKPROJECTILE)) flags |= NAV_TILE_BLOCK_PROJECTILE;
		if (const MagicField* field = tile->getFieldItem(); field && field->getDamage() != 0) {
			flags |= NAV_TILE_DAMAGING_FIELD;
		}
		if (tile->hasFlag(TILESTATE_FLOORCHANGE)) flags |= NAV_TILE_FLOOR_CHANGE;
		if (tile->hasFlag(TILESTATE_TELEPORT)) flags |= NAV_TILE_TELEPORT;
		if (dynamic_cast<const HouseTile*>(tile) != nullptr) flags |= NAV_TILE_HOUSE;
		if (tile->hasFlag(TILESTATE_PROTECTIONZONE)) flags |= NAV_TILE_PZ;
		if (tile->hasFlag(TILESTATE_NOPVPZONE)) flags |= NAV_TILE_NO_PVP;
		if (tile->hasFlag(TILESTATE_PVPZONE)) flags |= NAV_TILE_PVP;

		// Script walkability (Tile.isWalkable in data/lib/core/tile.lua).
		bool scriptWalk = ground && !ground->hasProperty(CONST_PROP_BLOCKSOLID);
		// Fixed-height(3) check + ignoreBlockItem check + items scan.
		uint32_t fixedHeight = 0;
		if (ground && ground->hasProperty(CONST_PROP_HASHEIGHT)) ++fixedHeight;
		if (tile->hasHeight(3)) flags |= NAV_TILE_HAS_HEIGHT3;

		bool ignoreBlockOk = ground != nullptr;
		if (ground) {
			const ItemType& gt = Item::items[ground->getID()];
			if (gt.blockSolid && (!gt.moveable || ground->hasAttribute(ITEM_ATTRIBUTE_UNIQUEID))) {
				ignoreBlockOk = false;
			}
		}

		PlayerBotNavTileExtra extra;
		bool needsExtra = false;

		if (ground && navContains(navRopeSpotIds, ground->getID())) {
			extra.ropeItemId = ground->getID();
			needsExtra = true;
		}
		if (ground && navContains(navLadderIds, ground->getID())) {
			extra.ladderItemId = ground->getID();
			needsExtra = true;
		}
		if (ground && navContains(navDownUseIds, ground->getID())) {
			extra.downUseItemId = ground->getID();
			needsExtra = true;
		}
		if (const Item* passage = playerBotShovelPassageItem(*tile)) {
			if (const auto sp = playerBotShovelPassage(passage->getID())) {
				extra.shovelItemId = passage->getID();
				extra.shovelClosedId = sp->closedItemId;
				extra.shovelOpenId = sp->openItemId;
				needsExtra = true;
			}
		}

		const Item* doorItem = nullptr;
		if (const TileItemVector* items = tile->getItemList()) {
			for (const Item* item : *items) {
				const uint16_t id = item->getID();
				const ItemType& type = Item::items[id];
				if (scriptWalk && !type.isMagicField() && !type.moveable && item->hasProperty(CONST_PROP_BLOCKSOLID)) {
					scriptWalk = false;
				}
				if (!item->isMoveable() && item->hasProperty(CONST_PROP_HASHEIGHT)) ++fixedHeight;
				if (ignoreBlockOk && type.blockSolid && (!type.moveable || item->hasAttribute(ITEM_ATTRIBUTE_UNIQUEID))) {
					ignoreBlockOk = false;
				}
				if (navContains(navLadderIds, id) && extra.ladderItemId == 0) {
					extra.ladderItemId = id;
					needsExtra = true;
				} else if (navContains(navDownUseIds, id) && extra.downUseItemId == 0) {
					extra.downUseItemId = id;
					needsExtra = true;
				}
				if (!doorItem && item->getDoor()) {
					if (const auto openId = playerBotPassageOpenItemId(*item)) {
						doorItem = item;
						flags |= NAV_TILE_HAS_DOOR;
						outTile.doorItemId = id;
						outTile.doorOpenId = *openId;
						if (const auto minLvl = playerBotPassageMinimumLevel(*item)) {
							extra.doorMinLevel = *minLvl;
							needsExtra = true;
						}
					}
				}
			}
			if (doorItem) {
				bool otherSolid = ground && Item::items[ground->getID()].blockSolid;
				if (!otherSolid) {
					for (const Item* item : *items) {
						if (item != doorItem && Item::items[item->getID()].blockSolid) {
							otherSolid = true;
							break;
						}
					}
				}
				if (otherSolid) {
					extra.doorOtherBlockSolid = true;
					needsExtra = true;
				}
			}
		}

		if (scriptWalk) flags |= NAV_TILE_SCRIPT_WALKABLE;
		if (fixedHeight >= 3) flags |= NAV_TILE_HAS_FIXED_HEIGHT3;

		if (const Teleport* tp = const_cast<Tile*>(tile)->getTeleportItem()) {
			extra.hasTeleportDest = true;
			extra.teleportDest = tp->getDestPos();
			needsExtra = true;
		} else if (tile->hasFlag(TILESTATE_FLOORCHANGE)) {
			Tile* cur = const_cast<Tile*>(tile);
			for (uint32_t layer = 0; layer < MAP_MAX_LAYERS; ++layer) {
				Tile* next = cur->getFloorChangeDestination();
				if (!next || next == cur) break;
				cur = next;
			}
			if (cur != tile) {
				extra.hasFloorChangeDest = true;
				extra.floorChangeDest = cur->getPosition();
				needsExtra = true;
			}
		}

		extra.ignoreBlockItemOk = ignoreBlockOk;
		if (ignoreBlockOk && (flags & NAV_TILE_BLOCK_SOLID)) {
			needsExtra = true;
		} else if (!ignoreBlockOk && !(flags & NAV_TILE_BLOCK_SOLID)) {
			// Rare: ground/item not flagged BLOCKSOLID yet ignoreBlockOk false.
			needsExtra = true;
		}

		if (needsExtra) {
			flags |= NAV_TILE_HAS_EXTRA;
			const Position& pos = tile->getPosition();
			extra.localIndex = static_cast<uint8_t>(((pos.x & 15) << 4) | (pos.y & 15));
			outExtra = extra;
		}
		outTile.flags = flags;
	}

	struct NavContentLog {
		static constexpr size_t MaxEntries = 16384;
		struct Entry { uint64_t rev; uint64_t tileKey; };
		std::mutex mutex;
		uint64_t epoch = std::numeric_limits<uint64_t>::max();
		uint64_t latestRev = 0;
		std::deque<Entry> entries;

		void reset(uint64_t newEpoch, uint64_t newRev) {
			std::lock_guard<std::mutex> lock(mutex);
			epoch = newEpoch;
			latestRev = newRev;
			entries.clear();
		}

		void record(uint64_t curEpoch, uint64_t newRev, uint64_t tileKey) {
			std::lock_guard<std::mutex> lock(mutex);
			if (epoch != curEpoch) {
				epoch = curEpoch;
				entries.clear();
			}
			latestRev = newRev;
			entries.push_back({newRev, tileKey});
			if (entries.size() > MaxEntries) entries.pop_front();
		}

		template<typename Pred>
		bool unchanged(uint64_t checkEpoch, uint64_t fromRev, uint64_t toRev, Pred&& containsTile) {
			if (fromRev == toRev) return true;
			if (fromRev > toRev) return false;
			std::lock_guard<std::mutex> lock(mutex);
			if (epoch != checkEpoch) return false;
			// No record of the requested range: a rebuild cleared it or it aged out.
			if (entries.empty() || fromRev < entries.front().rev - 1) return false;
			for (auto it = entries.rbegin(); it != entries.rend() && it->rev > fromRev; ++it) {
				if (it->rev <= toRev && containsTile(it->tileKey)) return false;
			}
			return true;
		}
	};

	NavContentLog& navContentLog() {
		static NavContentLog log;
		return log;
	}

	struct NavSnapshotState {
		std::shared_ptr<PlayerBotNavSnapshot> live;
		const Map* map = nullptr;
		uint64_t lastEpoch = std::numeric_limits<uint64_t>::max();
		uint64_t lastRevision = 0;
	};

	NavSnapshotState& navState() {
		static NavSnapshotState state;
		return state;
	}
}

void PlayerBotNavSnapshot::invalidate()
{
	auto& st = navState();
	st.live.reset();
	st.map = nullptr;
	st.lastEpoch = std::numeric_limits<uint64_t>::max();
	st.lastRevision = 0;
}

void PlayerBotNavSnapshot::setTileCow(uint16_t x, uint16_t y, uint8_t z, const PlayerBotNavTile& value,
                                      const std::optional<PlayerBotNavTileExtra>& extra)
{
	if (z >= MaxLayers) return;
	const uint8_t midIdx = static_cast<uint8_t>((x >> 12) * 16 + (y >> 12));
	const uint8_t superIdx = static_cast<uint8_t>(((x >> 8) & 15) * 16 + ((y >> 8) & 15));
	const uint8_t chunkIdx = static_cast<uint8_t>(((x >> 4) & 15) * 16 + ((y >> 4) & 15));
	const uint8_t localIdx = static_cast<uint8_t>(((x & 15) << 4) | (y & 15));

	auto& floorRoot = floors_[z];
	if (!floorRoot) {
		if (value.flags == 0 && !extra) return;
		floorRoot = std::make_shared<FloorRoot>();
	} else if (floorRoot.use_count() > 1) {
		floorRoot = std::make_shared<FloorRoot>(*floorRoot);
	}

	auto& mid = floorRoot->mids[midIdx];
	if (!mid) {
		if (value.flags == 0 && !extra) return;
		mid = std::make_shared<MidNode>();
	} else if (mid.use_count() > 1) {
		mid = std::make_shared<MidNode>(*mid);
	}

	auto& super = mid->supers[superIdx];
	if (!super) {
		if (value.flags == 0 && !extra) return;
		super = std::make_shared<SuperNode>();
	} else if (super.use_count() > 1) {
		super = std::make_shared<SuperNode>(*super);
	}

	auto& chunk = super->chunks[chunkIdx];
	if (!chunk) {
		if (value.flags == 0 && !extra) return;
		chunk = std::make_shared<Chunk>();
	} else if (chunk.use_count() > 1) {
		chunk = std::make_shared<Chunk>(*chunk);
	}

	chunk->tiles[localIdx] = value;

	if (extra || chunk->extras) {
		std::vector<PlayerBotNavTileExtra> updated;
		if (chunk->extras) updated = *chunk->extras;
		auto it = std::find_if(updated.begin(), updated.end(), [localIdx](const PlayerBotNavTileExtra& e) {
			return e.localIndex == localIdx;
		});
		if (extra) {
			if (it != updated.end()) *it = *extra;
			else updated.push_back(*extra);
		} else if (it != updated.end()) {
			updated.erase(it);
		}
		if (updated.empty()) {
			chunk->extras.reset();
		} else {
			chunk->extras = std::make_shared<const std::vector<PlayerBotNavTileExtra>>(std::move(updated));
		}
	}
}

void PlayerBotNavSnapshot::rebuildFromMap(const Map& map)
{
	floors_.fill(nullptr);
	PlayerBotRouteChanges::IgnoreReads ignoreReads;
	map.forEachTile([this](const Tile& tile) {
		PlayerBotNavTile encoded;
		std::optional<PlayerBotNavTileExtra> extra;
		encodeLiveTile(&tile, encoded, extra);
		const Position& p = tile.getPosition();
		setTileCow(p.x, p.y, p.z, encoded, extra);
	});
	epoch_ = PlayerBotRouteChanges::currentEpoch();
	revision_ = PlayerBotRouteChanges::currentRevision();
	++projectileRevision_;
	++navContentRevision_;
	navContentLog().reset(epoch_, navContentRevision_);
}

void PlayerBotNavSnapshot::refreshTileFromMap(const Map& map, const Position& pos)
{
	PlayerBotRouteChanges::IgnoreReads ignoreReads;
	const PlayerBotNavTileExtra* oldExtra = nullptr;
	const PlayerBotNavTile* oldTile = tile(pos.x, pos.y, pos.z, nullptr, &oldExtra);
	const PlayerBotNavTile oldVal = oldTile ? *oldTile : PlayerBotNavTile{};
	const bool hadOldExtra = oldExtra != nullptr;
	const PlayerBotNavTileExtra oldExtraVal = oldExtra ? *oldExtra : PlayerBotNavTileExtra{};
	const bool oldProj = oldTile && (oldTile->flags & NAV_TILE_BLOCK_PROJECTILE) != 0;
	const uint16_t oldShovel = oldExtra ? oldExtra->shovelItemId : 0;
	const Tile* liveTile = map.getTile(pos);
	PlayerBotNavTile encoded;
	std::optional<PlayerBotNavTileExtra> extra;
	encodeLiveTile(liveTile, encoded, extra);
	const bool newProj = (encoded.flags & NAV_TILE_BLOCK_PROJECTILE) != 0;
	const uint16_t newShovel = extra ? extra->shovelItemId : 0;
	if (oldProj != newProj) ++projectileRevision_;
	const bool changed = (encoded != oldVal) || (extra.has_value() != hadOldExtra) ||
	                     (extra.has_value() && *extra != oldExtraVal);
	if (changed) {
		++navContentRevision_;
		navContentLog().record(epoch_, navContentRevision_, packTile(pos.x, pos.y, pos.z));
		setTileCow(pos.x, pos.y, pos.z, encoded, extra);
	}

	// Changing a tile can alter floorchange-down resolution on the tile directly above.
	if (changed && pos.z > 0) {
		const Position above(pos.x, pos.y, pos.z - 1);
		if (const Tile* aboveTile = map.getTile(above); aboveTile && aboveTile->hasFlag(TILESTATE_FLOORCHANGE)) {
			const PlayerBotNavTileExtra* oldAboveExtra = nullptr;
			const PlayerBotNavTile* oldAboveTile = tile(above.x, above.y, above.z, nullptr, &oldAboveExtra);
			const PlayerBotNavTile oldAboveVal = oldAboveTile ? *oldAboveTile : PlayerBotNavTile{};
			const bool hadOldAboveExtra = oldAboveExtra != nullptr;
			const PlayerBotNavTileExtra oldAboveExtraVal = oldAboveExtra ? *oldAboveExtra : PlayerBotNavTileExtra{};
			PlayerBotNavTile aboveEncoded;
			std::optional<PlayerBotNavTileExtra> aboveExtra;
			encodeLiveTile(aboveTile, aboveEncoded, aboveExtra);
			const bool aboveChanged = (aboveEncoded != oldAboveVal) ||
			                          (aboveExtra.has_value() != hadOldAboveExtra) ||
			                          (aboveExtra.has_value() && *aboveExtra != oldAboveExtraVal);
			if (aboveChanged) {
				++navContentRevision_;
				navContentLog().record(epoch_, navContentRevision_, packTile(above.x, above.y, above.z));
				setTileCow(above.x, above.y, above.z, aboveEncoded, aboveExtra);
			}
		}
	}
}

bool PlayerBotNavSnapshot::tilesUnchangedSinceContentRev(uint64_t epoch, uint64_t fromContentRev, uint64_t toContentRev,
                                                         const PlayerBotRouteChanges::TileSet& watched)
{
	return navContentLog().unchanged(epoch, fromContentRev, toContentRev,
	                                 [&watched](uint64_t tk) { return watched.count(tk); });
}

std::shared_ptr<const PlayerBotNavSnapshot> PlayerBotNavSnapshot::current(const Map& map)
{
	auto& st = navState();
	if (!st.live || st.map != &map) {
		st.live = std::make_shared<PlayerBotNavSnapshot>();
		st.live->rebuildFromMap(map);
		st.map = &map;
		st.lastEpoch = st.live->epoch_;
		st.lastRevision = st.live->revision_;
		return st.live;
	}

	if (st.lastEpoch == PlayerBotRouteChanges::currentEpoch() &&
	    st.lastRevision == PlayerBotRouteChanges::currentRevision()) {
		return st.live;
	}

	// Copy root if workers still hold references to the previous snapshot.
	if (st.live.use_count() > 1) {
		st.live = std::make_shared<PlayerBotNavSnapshot>(*st.live);
	}
	std::vector<uint64_t> dirtyTiles;
	const bool incremental = PlayerBotRouteChanges::forEachChangeSince(
	    st.lastEpoch, st.lastRevision, [&dirtyTiles](uint64_t tileKey) {
		    dirtyTiles.push_back(tileKey);
	    });
	if (!incremental) {
		st.live->rebuildFromMap(map);
		st.lastEpoch = st.live->epoch_;
		st.lastRevision = st.live->revision_;
		return st.live;
	}
	if (!dirtyTiles.empty()) {
		std::sort(dirtyTiles.begin(), dirtyTiles.end());
		dirtyTiles.erase(std::unique(dirtyTiles.begin(), dirtyTiles.end()), dirtyTiles.end());
		for (uint64_t tk : dirtyTiles) {
			const Position pos(static_cast<uint16_t>(tk >> 16), static_cast<uint16_t>(tk), static_cast<uint8_t>(tk >> 32));
			st.live->refreshTileFromMap(map, pos);
		}
	}
	st.live->epoch_ = st.lastEpoch;
	st.live->revision_ = st.lastRevision;
	return st.live;
}

const PlayerBotNavTile* PlayerBotNavSnapshot::tile(uint16_t x, uint16_t y, uint8_t z,
                                                   PlayerBotRouteChanges::TileSet* watched,
                                                   const PlayerBotNavTileExtra** outExtra) const
{
	if (watched) watched->insert(packTile(x, y, z));
	if (outExtra) *outExtra = nullptr;
	if (z >= MaxLayers) return nullptr;
	const auto& floorRoot = floors_[z];
	if (!floorRoot) return nullptr;
	const auto& mid = floorRoot->mids[(x >> 12) * 16 + (y >> 12)];
	if (!mid) return nullptr;
	const auto& super = mid->supers[((x >> 8) & 15) * 16 + ((y >> 8) & 15)];
	if (!super) return nullptr;
	const auto& chunk = super->chunks[((x >> 4) & 15) * 16 + ((y >> 4) & 15)];
	if (!chunk) return nullptr;
	const uint8_t localIdx = static_cast<uint8_t>(((x & 15) << 4) | (y & 15));
	const PlayerBotNavTile& t = chunk->tiles[localIdx];
	if (t.flags == 0) return nullptr;
	if (outExtra && (t.flags & NAV_TILE_HAS_EXTRA) && chunk->extras) {
		for (const auto& extra : *chunk->extras) {
			if (extra.localIndex == localIdx) {
				*outExtra = &extra;
				break;
			}
		}
	}
	return &t;
}

bool PlayerBotNavSnapshot::isTileClear(uint16_t x, uint16_t y, uint8_t z,
                                       PlayerBotRouteChanges::TileSet* watched) const
{
	const PlayerBotNavTile* t = tile(x, y, z, watched);
	if (!t) return true;
	return (t->flags & NAV_TILE_BLOCK_PROJECTILE) == 0;
}

bool PlayerBotNavSnapshot::checkSteepLine(uint16_t x0, uint16_t y0, uint16_t x1, uint16_t y1, uint8_t z,
                                          PlayerBotRouteChanges::TileSet* watched) const
{
	const float dx = static_cast<float>(x1 - x0);
	const float slope = (dx == 0.0f) ? 1.0f : static_cast<float>(y1 - y0) / dx;
	float yi = y0 + slope;
	for (uint16_t x = x0 + 1; x < x1; ++x) {
		if (!isTileClear(static_cast<uint16_t>(std::floor(yi + 0.1f)), x, z, watched)) return false;
		yi += slope;
	}
	return true;
}

bool PlayerBotNavSnapshot::checkSlightLine(uint16_t x0, uint16_t y0, uint16_t x1, uint16_t y1, uint8_t z,
                                           PlayerBotRouteChanges::TileSet* watched) const
{
	const float dx = static_cast<float>(x1 - x0);
	const float slope = (dx == 0.0f) ? 1.0f : static_cast<float>(y1 - y0) / dx;
	float yi = y0 + slope;
	for (uint16_t x = x0 + 1; x < x1; ++x) {
		if (!isTileClear(x, static_cast<uint16_t>(std::floor(yi + 0.1f)), z, watched)) return false;
		yi += slope;
	}
	return true;
}

bool PlayerBotNavSnapshot::checkSightLine(uint16_t x0, uint16_t y0, uint16_t x1, uint16_t y1, uint8_t z,
                                          PlayerBotRouteChanges::TileSet* watched) const
{
	if (x0 == x1 && y0 == y1) return true;
	if (std::abs(static_cast<int32_t>(y1) - static_cast<int32_t>(y0)) >
	    std::abs(static_cast<int32_t>(x1) - static_cast<int32_t>(x0))) {
		if (y1 > y0) return checkSteepLine(y0, x0, y1, x1, z, watched);
		return checkSteepLine(y1, x1, y0, x0, z, watched);
	}
	if (x0 > x1) return checkSlightLine(x1, y1, x0, y0, z, watched);
	return checkSlightLine(x0, y0, x1, y1, z, watched);
}

bool PlayerBotNavSnapshot::isSightClearSameFloor(const Position& from, const Position& to,
                                                 PlayerBotRouteChanges::TileSet* watched) const
{
	if (from.z != to.z) return false;
	if (Position::getDistanceX(from, to) < 2 && Position::getDistanceY(from, to) < 2) return true;
	return checkSightLine(from.x, from.y, to.x, to.y, from.z, watched);
}

bool PlayerBotNavSnapshot::canTraverseShovelPortal(const Position& target, uint16_t portalItemId, bool canUseShovel,
                                                   PlayerBotRouteChanges::TileSet* watched) const
{
	const PlayerBotNavTileExtra* extra = nullptr;
	const PlayerBotNavTile* t = tile(target, watched, &extra);
	if (!t || !extra || extra->shovelItemId == 0) return false;
	const auto expected = playerBotShovelPassage(portalItemId);
	if (!expected || expected->closedItemId != extra->shovelClosedId) return false;
	return playerBotResolveShovelPassageAction(portalItemId, extra->shovelItemId, canUseShovel).has_value();
}

bool PlayerBotNavSnapshot::canOccupy(const PlayerBotNavActorSnapshot& actor, const PlayerBotNavTile* t,
                                     const PlayerBotNavTileExtra* extra, bool ignoreBlockItem) const
{
	if (!t || (t->flags & NAV_TILE_HAS_GROUND) == 0) return false;
	// Callers with house access use the synchronous dispatcher path.
	if (t->flags & NAV_TILE_HOUSE) return false;
	if (t->flags & NAV_TILE_DAMAGING_FIELD) return false;
	if (actor.pzLocked) {
		const bool targetPvp = (t->flags & NAV_TILE_PVP) != 0;
		if (actor.sourceInPvpZone != targetPvp) return false;
		if (!actor.sourceInNoPvpZone && (t->flags & NAV_TILE_NO_PVP)) return false;
		if (!actor.sourceInProtectionZone && (t->flags & NAV_TILE_PZ)) return false;
	}
	if (!ignoreBlockItem) {
		return (t->flags & NAV_TILE_BLOCK_SOLID) == 0;
	}
	if (extra) return extra->ignoreBlockItemOk;
	return (t->flags & NAV_TILE_BLOCK_SOLID) == 0;
}

bool PlayerBotNavSnapshot::resolveWalkTransition(
	const Position& from, const PlayerBotNavTile* fromTile, Direction direction,
	const PlayerBotNavTile* targetTile, const PlayerBotNavTileExtra* targetExtra,
	PlayerBotWalkTransition& transition, bool fixedHeightOnly, bool assumeOpenDoors,
	bool ignoreHeight, const PlayerBotNavTile** outEntryTile,
	const PlayerBotNavTileExtra** outEntryExtra, PlayerBotRouteChanges::TileSet* watched) const
{
	auto hasHeight = [fixedHeightOnly](const PlayerBotNavTile* t) {
		if (!t) return false;
		return (t->flags & (fixedHeightOnly ? NAV_TILE_HAS_FIXED_HEIGHT3 : NAV_TILE_HAS_HEIGHT3)) != 0;
	};
	auto canLand = [assumeOpenDoors](const PlayerBotNavTile* t) {
		if ((t->flags & NAV_TILE_IMMOVABLE_BLOCK) == 0) return true;
		return assumeOpenDoors && (t->flags & NAV_TILE_HAS_DOOR) != 0;
	};
	if (!fromTile) return false;
	transition = {};
	transition.target = getNextPosition(direction, from);
	transition.entry = transition.target;
	const PlayerBotNavTile* entryTile = targetTile;
	const PlayerBotNavTileExtra* entryExtra = targetExtra;
	const bool diagonal = (direction & DIRECTION_DIAGONAL_MASK) != 0;
	if (!diagonal && !ignoreHeight) {
		if (from.z != 8 && from.z > 0 && hasHeight(fromTile)) {
			const PlayerBotNavTile* upperCurrent = tile(from.x, from.y, from.z - 1, watched);
			if (!upperCurrent || ((upperCurrent->flags & (NAV_TILE_HAS_GROUND | NAV_TILE_BLOCK_SOLID)) == 0)) {
				const PlayerBotNavTileExtra* upperExtra = nullptr;
				const PlayerBotNavTile* upperDest = tile(transition.entry.x, transition.entry.y, transition.entry.z - 1,
				                                         watched, &upperExtra);
				if (upperDest && (upperDest->flags & NAV_TILE_HAS_GROUND) &&
				    canLand(upperDest) && (upperDest->flags & NAV_TILE_FLOOR_CHANGE) == 0) {
					transition.entry.z--;
					transition.ignoreBlockItem = true;
					entryTile = upperDest;
					entryExtra = upperExtra;
				}
			}
		}
		if (from.z != 7 && from.z == transition.entry.z && transition.entry.z < MaxLayers - 1) {
			if (!entryTile || ((entryTile->flags & (NAV_TILE_HAS_GROUND | NAV_TILE_BLOCK_SOLID)) == 0)) {
				const PlayerBotNavTileExtra* lowerExtra = nullptr;
				const PlayerBotNavTile* lowerDest = tile(transition.entry.x, transition.entry.y, transition.entry.z + 1,
				                                         watched, &lowerExtra);
				if (lowerDest && hasHeight(lowerDest) && canLand(lowerDest)) {
					transition.entry.z++;
					transition.ignoreBlockItem = true;
					entryTile = lowerDest;
					entryExtra = lowerExtra;
				}
			}
		}
	}
	if (!entryTile) return false;
	if (outEntryTile) *outEntryTile = entryTile;
	if (outEntryExtra) *outEntryExtra = entryExtra;

	if (entryExtra && entryExtra->hasTeleportDest) {
		transition.destination = entryExtra->teleportDest;
		return tile(transition.destination, watched) != nullptr;
	}
	if (entryExtra && entryExtra->hasFloorChangeDest) {
		transition.destination = entryExtra->floorChangeDest;
		return true;
	}
	transition.destination = transition.entry;
	return true;
}

bool PlayerBotNavSnapshot::moveUpstairsDestination(const Position& target, Position& destination,
                                                   PlayerBotRouteChanges::TileSet* watched) const
{
	if (target.z == 0) return false;
	const Position upper(target.x, target.y, target.z - 1);
	const Position south = getNextPosition(DIRECTION_SOUTH, upper);
	if (const PlayerBotNavTile* t = tile(south, watched); t && (t->flags & NAV_TILE_SCRIPT_WALKABLE)) {
		destination = south;
		return true;
	}
	for (uint8_t value = DIRECTION_NORTH; value <= DIRECTION_NORTHEAST; ++value) {
		const Direction dir = value == DIRECTION_SOUTH ? DIRECTION_WEST : static_cast<Direction>(value);
		const Position candidate = getNextPosition(dir, upper);
		if (const PlayerBotNavTile* t = tile(candidate, watched); t && (t->flags & NAV_TILE_SCRIPT_WALKABLE)) {
			destination = candidate;
			return true;
		}
	}
	return false;
}

bool PlayerBotNavSnapshot::validateStep(const PlayerBotNavActorSnapshot& actor, const Position& from,
                                        const PlayerBotNavigationStep& step,
                                        const std::vector<uint64_t>& blockedKeys,
                                        PlayerBotRouteChanges::TileSet* watched) const
{
	if (blockedContains(blockedKeys, step.target) || blockedContains(blockedKeys, step.expectedPosition)) return false;
	const Direction adjacent = getDirectionTo(from, step.target);
	if (getNextPosition(adjacent, from) != step.target) return false;
	const PlayerBotNavTileExtra* targetExtra = nullptr;
	const PlayerBotNavTile* targetTile = tile(step.target, watched, &targetExtra);
	const PlayerBotNavTileExtra* destExtra = nullptr;
	const PlayerBotNavTile* destTile = step.expectedPosition == step.target ?
	    targetTile : tile(step.expectedPosition, watched, &destExtra);
	if (step.expectedPosition == step.target) destExtra = targetExtra;
	if (!targetTile || !destTile) return false;

	if (step.action == PlayerBotNavigationAction::Move) {
		if (step.direction != adjacent) return false;
		const PlayerBotNavTile* fromTile = tile(from, watched);
		PlayerBotWalkTransition tr;
		const PlayerBotNavTile* entryTile = nullptr;
		const PlayerBotNavTileExtra* entryExtra = nullptr;
		if (!resolveWalkTransition(from, fromTile, adjacent, targetTile, targetExtra, tr,
		                           false, false, false, &entryTile, &entryExtra, watched)) return false;
		if (tr.entry.z != from.z) {
			PlayerBotWalkTransition fixedTr;
			if (!resolveWalkTransition(from, fromTile, adjacent, targetTile, targetExtra, fixedTr,
			                           true, false, false, nullptr, nullptr, watched) ||
			    fixedTr.entry != tr.entry || fixedTr.destination != tr.destination) return false;
		}
		return canOccupy(actor, entryTile, entryExtra, tr.ignoreBlockItem) && tr.destination == step.expectedPosition;
	}
	if (step.action == PlayerBotNavigationAction::UseShovel) {
		if (!targetExtra || targetExtra->shovelItemId == 0 ||
		    step.target.z >= MaxLayers - 1 ||
		    step.expectedPosition != Position(step.target.x, step.target.y, step.target.z + 1)) return false;
		const auto passage = playerBotShovelPassage(step.itemId);
		if (!passage || step.itemId != passage->closedItemId || step.expectedItemId != passage->openItemId ||
		    passage->closedItemId != targetExtra->shovelClosedId) return false;
		const auto act = playerBotResolveShovelPassageAction(step.itemId, targetExtra->shovelItemId, actor.canUseShovel);
		if (!act) return false;
		if (*act == PlayerBotNavigationAction::Move) {
			PlayerBotNavigationStep moveStep = step;
			moveStep.action = PlayerBotNavigationAction::Move;
			moveStep.direction = adjacent;
			return validateStep(actor, from, moveStep, blockedKeys, watched);
		}
		return canOccupy(actor, destTile, destExtra, false);
	}
	if (step.action == PlayerBotNavigationAction::UseDoor) {
		if ((targetTile->flags & NAV_TILE_HAS_DOOR) == 0 ||
		    targetTile->doorItemId != step.itemId || targetTile->doorOpenId != step.expectedItemId) return false;
		if (targetExtra && targetExtra->doorMinLevel > actor.level) return false;
		const PlayerBotNavTile* fromTile = tile(from, watched);
		PlayerBotWalkTransition tr;
		if (!resolveWalkTransition(from, fromTile, adjacent, targetTile, targetExtra, tr,
		                           false, false, false, nullptr, nullptr, watched) ||
		    tr.entry != step.target || tr.destination != step.expectedPosition) return false;
		if ((targetTile->flags & NAV_TILE_HAS_GROUND) == 0) return false;
		if (targetExtra && targetExtra->doorOtherBlockSolid) return false;
		if (destTile != targetTile) return canOccupy(actor, destTile, destExtra, false);
		if (canOccupy(actor, targetTile, targetExtra, false)) return true;
		if (targetTile->flags & NAV_TILE_HOUSE) return false;
		if (targetTile->flags & NAV_TILE_DAMAGING_FIELD) return false;
		if (actor.pzLocked) {
			const bool targetPvp = (targetTile->flags & NAV_TILE_PVP) != 0;
			if (actor.sourceInPvpZone != targetPvp) return false;
			if (!actor.sourceInNoPvpZone && (targetTile->flags & NAV_TILE_NO_PVP)) return false;
			if (!actor.sourceInProtectionZone && (targetTile->flags & NAV_TILE_PZ)) return false;
		}
		return true;
	}
	if (step.action == PlayerBotNavigationAction::UseRope) {
		if (!actor.canUseRope || !targetExtra || targetExtra->ropeItemId != step.itemId) return false;
		Position upstairs;
		return moveUpstairsDestination(step.target, upstairs, watched) && upstairs == step.expectedPosition;
	}
	if (step.action == PlayerBotNavigationAction::Use) {
		if (!targetExtra || !canOccupy(actor, destTile, destExtra, false)) return false;
		if (targetExtra->ladderItemId == step.itemId && step.itemId != 0) {
			Position upstairs;
			return moveUpstairsDestination(step.target, upstairs, watched) && upstairs == step.expectedPosition;
		}
		return targetExtra->downUseItemId == step.itemId && step.itemId != 0 &&
		       step.target.z < MaxLayers - 1 &&
		       step.expectedPosition == Position(step.target.x, step.target.y, step.target.z + 1);
	}
	return false;
}

} // namespace playerbot
