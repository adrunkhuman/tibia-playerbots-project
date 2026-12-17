#ifndef FS_PLAYERBOTNAVSNAPSHOT_H
#define FS_PLAYERBOTNAVSNAPSHOT_H

#include "playerbot/nav/navigation.h"
#include "playerbot/nav/route_changes.h"
#include "position.h"

#include <array>
#include <cstdint>
#include <memory>
#include <optional>
#include <vector>

class Map;

namespace playerbot {

// Compact immutable copy-on-write snapshot of map tile walkability, doors,
// sight-blocking, heights, and floor/teleport/tool transitions for lock-free
// off-thread pathfinding and line-of-sight danger sampling.
enum PlayerBotNavTileFlags : uint16_t {
	NAV_TILE_HAS_GROUND         = 1u << 0,
	NAV_TILE_BLOCK_SOLID        = 1u << 1,
	NAV_TILE_IMMOVABLE_BLOCK    = 1u << 2,
	NAV_TILE_BLOCK_PROJECTILE   = 1u << 3,
	NAV_TILE_DAMAGING_FIELD     = 1u << 4,
	NAV_TILE_FLOOR_CHANGE       = 1u << 5,
	NAV_TILE_TELEPORT           = 1u << 6,
	NAV_TILE_HOUSE              = 1u << 7,
	NAV_TILE_PZ                 = 1u << 8,
	NAV_TILE_NO_PVP             = 1u << 9,
	NAV_TILE_PVP                = 1u << 10,
	NAV_TILE_SCRIPT_WALKABLE    = 1u << 11,
	NAV_TILE_HAS_HEIGHT3        = 1u << 12,
	NAV_TILE_HAS_FIXED_HEIGHT3  = 1u << 13,
	NAV_TILE_HAS_DOOR           = 1u << 14,
	NAV_TILE_HAS_EXTRA          = 1u << 15,
};

struct PlayerBotNavTile {
	uint16_t flags = 0;
	uint16_t groundSpeed = 150;
	uint16_t doorItemId = 0;
	uint16_t doorOpenId = 0;

	bool operator==(const PlayerBotNavTile& o) const {
		return flags == o.flags && groundSpeed == o.groundSpeed &&
		       doorItemId == o.doorItemId && doorOpenId == o.doorOpenId;
	}
	bool operator!=(const PlayerBotNavTile& o) const { return !(*this == o); }
};

struct PlayerBotNavTileExtra {
	uint8_t localIndex = 0; // ((x & 15) << 4) | (y & 15)
	uint32_t doorMinLevel = 0;
	bool doorOtherBlockSolid = false;
	bool ignoreBlockItemOk = false; // ground + items satisfy FLAG_IGNOREBLOCKITEM
	bool hasTeleportDest = false;
	Position teleportDest;
	bool hasFloorChangeDest = false;
	Position floorChangeDest;
	uint16_t ropeItemId = 0;
	uint16_t shovelItemId = 0;      // live item ID (closed or open)
	uint16_t shovelClosedId = 0;
	uint16_t shovelOpenId = 0;
	uint16_t ladderItemId = 0;
	uint16_t downUseItemId = 0;

	bool operator==(const PlayerBotNavTileExtra& o) const {
		return localIndex == o.localIndex && doorMinLevel == o.doorMinLevel &&
		       doorOtherBlockSolid == o.doorOtherBlockSolid && ignoreBlockItemOk == o.ignoreBlockItemOk &&
		       hasTeleportDest == o.hasTeleportDest && teleportDest == o.teleportDest &&
		       hasFloorChangeDest == o.hasFloorChangeDest && floorChangeDest == o.floorChangeDest &&
		       ropeItemId == o.ropeItemId && shovelItemId == o.shovelItemId &&
		       shovelClosedId == o.shovelClosedId && shovelOpenId == o.shovelOpenId &&
		       ladderItemId == o.ladderItemId && downUseItemId == o.downUseItemId;
	}
	bool operator!=(const PlayerBotNavTileExtra& o) const { return !(*this == o); }
};

struct PlayerBotNavActorSnapshot {
	uint32_t level = 1;
	uint32_t stepSpeed = 220;
	uint32_t cardinalStepMs = 500;
	uint32_t diagonalStepMs = 1500;
	uint32_t actionMs = 200;
	uint32_t exActionMs = 1000;
	bool canUseRope = false;
	bool canUseShovel = false;
	bool pzLocked = false;
	bool sourceInPvpZone = false;
	bool sourceInNoPvpZone = false;
	bool sourceInProtectionZone = false;
};

class PlayerBotNavSnapshot {
public:
	static constexpr size_t MaxLayers = 16;

	struct Chunk {
		std::array<PlayerBotNavTile, 256> tiles{};
		std::shared_ptr<const std::vector<PlayerBotNavTileExtra>> extras;
	};
	struct SuperNode {
		std::array<std::shared_ptr<Chunk>, 256> chunks;
	};
	struct MidNode {
		std::array<std::shared_ptr<SuperNode>, 256> supers;
	};
	struct FloorRoot {
		std::array<std::shared_ptr<MidNode>, 256> mids;
	};

	// Dispatcher-only: returns a frozen copy-on-write snapshot synchronized with
	// PlayerBotRouteChanges. Safe to pass across threads via shared_ptr<const>.
	static std::shared_ptr<const PlayerBotNavSnapshot> current(const Map& map);
	static void invalidate();

	uint64_t snapshotEpoch() const { return epoch_; }
	uint64_t snapshotRevision() const { return revision_; }
	uint64_t projectileRevision() const { return projectileRevision_; }
	uint64_t navContentRevision() const { return navContentRevision_; }

	// Thread-safe check whether any navigation-relevant tile property changed
	// on `watched` between `fromContentRev` and `toContentRev` within `epoch`.
	static bool tilesUnchangedSinceContentRev(uint64_t epoch, uint64_t fromContentRev, uint64_t toContentRev,
	                                          const PlayerBotRouteChanges::TileSet& watched);

	// Thread-safe read-only queries (optional `watched` records accessed tiles).
	const PlayerBotNavTile* tile(uint16_t x, uint16_t y, uint8_t z,
	                             PlayerBotRouteChanges::TileSet* watched = nullptr,
	                             const PlayerBotNavTileExtra** outExtra = nullptr) const;
	const PlayerBotNavTile* tile(const Position& pos,
	                             PlayerBotRouteChanges::TileSet* watched = nullptr,
	                             const PlayerBotNavTileExtra** outExtra = nullptr) const {
		return tile(pos.x, pos.y, pos.z, watched, outExtra);
	}

	bool isTileClear(uint16_t x, uint16_t y, uint8_t z,
	                 PlayerBotRouteChanges::TileSet* watched = nullptr) const;
	bool isSightClearSameFloor(const Position& from, const Position& to,
	                           PlayerBotRouteChanges::TileSet* watched = nullptr) const;

	bool canTraverseShovelPortal(const Position& target, uint16_t portalItemId, bool canUseShovel,
	                             PlayerBotRouteChanges::TileSet* watched = nullptr) const;

	bool canOccupy(const PlayerBotNavActorSnapshot& actor, const PlayerBotNavTile* t,
	               const PlayerBotNavTileExtra* extra, bool ignoreBlockItem = false) const;

	bool resolveWalkTransition(const Position& from, const PlayerBotNavTile* fromTile, Direction direction,
	                           const PlayerBotNavTile* targetTile, const PlayerBotNavTileExtra* targetExtra,
	                           PlayerBotWalkTransition& transition,
	                           bool fixedHeightOnly = false, bool assumeOpenDoors = false,
	                           bool ignoreHeight = false,
	                           const PlayerBotNavTile** outEntryTile = nullptr,
	                           const PlayerBotNavTileExtra** outEntryExtra = nullptr,
	                           PlayerBotRouteChanges::TileSet* watched = nullptr) const;

	bool moveUpstairsDestination(const Position& target, Position& destination,
	                             PlayerBotRouteChanges::TileSet* watched = nullptr) const;

	bool validateStep(const PlayerBotNavActorSnapshot& actor, const Position& from,
	                  const PlayerBotNavigationStep& step,
	                  const std::vector<uint64_t>& blockedKeys,
	                  PlayerBotRouteChanges::TileSet* watched = nullptr) const;

private:
	static uint64_t packTile(uint16_t x, uint16_t y, uint8_t z) {
		return (static_cast<uint64_t>(z) << 32) | (static_cast<uint64_t>(x) << 16) | y;
	}
	bool checkSightLine(uint16_t x0, uint16_t y0, uint16_t x1, uint16_t y1, uint8_t z,
	                    PlayerBotRouteChanges::TileSet* watched) const;
	bool checkSteepLine(uint16_t x0, uint16_t y0, uint16_t x1, uint16_t y1, uint8_t z,
	                    PlayerBotRouteChanges::TileSet* watched) const;
	bool checkSlightLine(uint16_t x0, uint16_t y0, uint16_t x1, uint16_t y1, uint8_t z,
	                     PlayerBotRouteChanges::TileSet* watched) const;

	void setTileCow(uint16_t x, uint16_t y, uint8_t z, const PlayerBotNavTile& value,
	                const std::optional<PlayerBotNavTileExtra>& extra);
	void rebuildFromMap(const Map& map);
	void refreshTileFromMap(const Map& map, const Position& pos);

	std::array<std::shared_ptr<FloorRoot>, MaxLayers> floors_{};
	uint64_t epoch_ = 0;
	uint64_t revision_ = 0;
	uint64_t projectileRevision_ = 0;
	uint64_t navContentRevision_ = 0;
};

} // namespace playerbot

#endif
