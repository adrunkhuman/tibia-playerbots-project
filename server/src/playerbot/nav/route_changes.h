#ifndef FS_PLAYERBOTROUTECHANGES_H
#define FS_PLAYERBOTROUTECHANGES_H

#include <cstdint>
#include <cstdlib>
#include <iosfwd>
#include <limits>
#include <utility>
#include <vector>

#include "position.h"

#include <deque>

namespace playerbot {

// Dispatcher-only dependency tracking, not a map snapshot or topology revision.
// The bounded journal also detects changes to previously absent tiles. Overflow
// invalidates conservatively. No observer remains installed between turns.
class PlayerBotRouteChanges {
public:
	static size_t mixTile(uint64_t k) {
		k ^= k >> 30;
		k *= 0xbf58476d1ce4e5b9ULL;
		k ^= k >> 27;
		return static_cast<size_t>(k);
	}

	static uint64_t tileBloomBit(uint64_t k) {
		return uint64_t(1) << (mixTile(k) & 63);
	}

	// Contiguous open-addressed set of packed tile keys. Valid keys use only the
	// lower 40 bits (z in 0..15, x/y in uint16), so UINT64_MAX is a free sentinel.
	// Avoids per-tile heap nodes in std::unordered_set on the pathfinding hot path.
	class TileSet {
	public:
		bool empty() const { return count_ == 0; }
		size_t size() const { return count_; }
		uint64_t bloomMask() const { return bloom; }
		void clear() { slots.clear(); count_ = 0; bloom = 0; }

		bool count(uint64_t tile) const {
			if (count_ == 0) return false;
			const size_t mask = slots.size() - 1;
			size_t idx = mixTile(tile) & mask;
			while (true) {
				const uint64_t slot = slots[idx];
				if (slot == tile) return true;
				if (slot == Empty) return false;
				idx = (idx + 1) & mask;
			}
		}

		bool insert(uint64_t tile) {
			if ((count_ + 1) * 10 >= slots.size() * 6) {
				rehash(slots.empty() ? 8 : slots.size() * 2);
			}
			const bool added = insertNoGrow(tile);
			if (added) bloom |= tileBloomBit(tile);
			return added;
		}

		void reserve(size_t needed) {
			if (needed == 0) return;
			size_t target = slots.empty() ? 8 : slots.size();
			while (needed * 10 >= target * 6) target *= 2;
			if (target > slots.size()) rehash(target);
		}

		void insertAll(const TileSet& other) {
			if (other.empty()) return;
			if (count_ == 0) {
				*this = other;
				return;
			}
			if (other.count_ > 64) {
				reserve(count_ + other.count_);
				for (uint64_t slot : other.slots) {
					if (slot != Empty) insertNoGrow(slot);
				}
				bloom |= other.bloom;
				return;
			}
			for (uint64_t slot : other.slots) {
				if (slot != Empty) insert(slot);
			}
		}

		bool operator==(const TileSet& other) const {
			if (count_ != other.count_ || bloom != other.bloom) return false;
			for (uint64_t slot : slots) {
				if (slot != Empty && !other.count(slot)) return false;
			}
			return true;
		}

		template<typename Callback>
		void forEach(Callback&& fn) const {
			for (uint64_t slot : slots) {
				if (slot != Empty) fn(slot);
			}
		}

	private:
		static constexpr uint64_t Empty = std::numeric_limits<uint64_t>::max();

		bool insertNoGrow(uint64_t tile) {
			const size_t mask = slots.size() - 1;
			size_t idx = mixTile(tile) & mask;
			while (true) {
				uint64_t& slot = slots[idx];
				if (slot == tile) return false;
				if (slot == Empty) {
					slot = tile;
					++count_;
					return true;
				}
				idx = (idx + 1) & mask;
			}
		}

		void rehash(size_t newCapacity) {
			std::vector<uint64_t> old = std::move(slots);
			slots.assign(newCapacity, Empty);
			count_ = 0;
			for (uint64_t slot : old) {
				if (slot != Empty) insertNoGrow(slot);
			}
		}

		std::vector<uint64_t> slots;
		size_t count_ = 0;
		uint64_t bloom = 0;
	};

	// Open-addressed table tracking previously absorbed watches so repeated
	// lookups don't re-merge the same dependency sets. Zero allocation on
	// watches that never absorb another watch (e.g. cached danger samples).
	// Watch identities start at 1, so 0 is a free empty sentinel.
	class ImportTable {
	public:
		// Large enough that a full coarse topology scan (~10-15k portals) does
		// not thrash and re-merge the same dependency watches mid-search.
		static constexpr size_t MaxEntries = 32768;
		size_t size() const { return count_; }
		void clear() { slots.clear(); count_ = 0; }

		bool matchesOrRecord(uint64_t identity, size_t tileCount) {
			if (identity == 0) return false;
			if (!slots.empty()) {
				const size_t mask = slots.size() - 1;
				size_t idx = mixTile(identity) & mask;
				while (true) {
					Entry& slot = slots[idx];
					if (slot.identity == identity) {
						if (slot.tileCount == tileCount) return true;
						slot.tileCount = tileCount;
						return false;
					}
					if (slot.identity == 0) break;
					idx = (idx + 1) & mask;
				}
			}
			if (count_ >= MaxEntries) {
				clear();
			}
			if ((count_ + 1) * 10 >= slots.size() * 6) {
				rehash(slots.empty() ? 16 : slots.size() * 2);
			}
			insertNoGrow(identity, tileCount);
			return false;
		}

	private:
		struct Entry {
			uint64_t identity = 0;
			size_t tileCount = 0;
		};

		void insertNoGrow(uint64_t identity, size_t tileCount) {
			const size_t mask = slots.size() - 1;
			size_t idx = mixTile(identity) & mask;
			while (slots[idx].identity != 0) idx = (idx + 1) & mask;
			slots[idx] = {identity, tileCount};
			++count_;
		}

		void rehash(size_t newCapacity) {
			std::vector<Entry> old = std::move(slots);
			slots.assign(newCapacity, Entry{});
			count_ = 0;
			for (const Entry& entry : old) {
				if (entry.identity != 0) insertNoGrow(entry.identity, entry.tileCount);
			}
		}

		std::vector<Entry> slots;
		size_t count_ = 0;
	};

	enum class Reason : uint8_t { None, Epoch, JournalOverflow, ChangedTile };
	enum class Cause : uint8_t { Other, ItemAdd, ItemUpdate, ItemRemove, TileFlag, TileReplace, Attribute, Teleport };
	static const char* causeName(Cause cause) {
		switch (cause) {
			case Cause::ItemAdd: return "item_add";
			case Cause::ItemUpdate: return "item_update";
			case Cause::ItemRemove: return "item_remove";
			case Cause::TileFlag: return "tile_flag";
			case Cause::TileReplace: return "tile_replace";
			case Cause::Attribute: return "attribute";
			case Cause::Teleport: return "teleport";
			default: return "other";
		}
	}
	static const char* reasonName(Reason reason) {
		switch (reason) {
			case Reason::Epoch: return "epoch";
			case Reason::JournalOverflow: return "journal_overflow";
			case Reason::ChangedTile: return "changed_tile";
			default: return "none";
		}
	}
	struct Watch {
		Watch() = default;
		Watch(const Watch& other)
		    : revision(other.revision), epoch(other.epoch), tiles(other.tiles), changedCause(other.changedCause),
		      changedTile(other.changedTile), delta(other.delta) {}
		Watch(Watch&&) = default;
		Watch& operator=(Watch&&) = default;
		Watch& operator=(const Watch& other) {
			if (this != &other) { Watch copy(other); *this = std::move(copy); }
			return *this;
		}
		uint64_t identity = ++nextWatchIdentity;
		// Tile dependencies only grow between assignments. Remember absorbed watches
		// so repeated goals/samples sharing a dependency set don't re-merge it.
		ImportTable imports;
		uint64_t revision = PlayerBotRouteChanges::revision;
		uint64_t epoch = PlayerBotRouteChanges::epoch;
		TileSet tiles;
		Cause changedCause = Cause::Other;
		uint64_t changedTile = 0;
		uint64_t delta = 0;
		Reason check() {
			delta = PlayerBotRouteChanges::revision - revision;
			if (epoch != PlayerBotRouteChanges::epoch) return Reason::Epoch;
			if (delta == 0) return Reason::None;
			if (!changes.empty() && revision < changes.front().revision - 1) return Reason::JournalOverflow;
			const uint64_t bloom = tiles.bloomMask();
			if (bloom != 0) {
				for (auto it = changes.rbegin(); it != changes.rend() && it->revision > revision; ++it) {
					if ((bloom & it->bit) != 0 && tiles.count(it->tile)) {
						changedTile = it->tile;
						changedCause = it->cause;
						return Reason::ChangedTile;
					}
				}
			}
			revision = PlayerBotRouteChanges::revision;
			return Reason::None;
		}
		bool valid() {
			if (epoch == PlayerBotRouteChanges::epoch && revision == PlayerBotRouteChanges::revision) return true;
			return check() == Reason::None;
		}
	};
	class Scope {
	public:
		explicit Scope(Watch& watch, bool isolate = false)
		    : watch(watch), previous(observer), isolated(isolate) {
			observer = this;
			lastReadObserver = nullptr;
		}
		~Scope() {
			observer = previous;
			lastReadObserver = nullptr;
		}
		Scope(const Scope&) = delete;
		Scope& operator=(const Scope&) = delete;
	private:
		Watch& watch;
		Scope* previous;
		bool isolated = false;
		friend class PlayerBotRouteChanges;
	};
	class Suppress {
	public:
		Suppress() { ++suppressChanges; }
		~Suppress() { --suppressChanges; }
		Suppress(const Suppress&) = delete;
		Suppress& operator=(const Suppress&) = delete;
	};
	// One dispatcher-owned topology observer. Notifications precede some map
	// writes, so the observer records coordinates and inspects them lazily.
	using GeometryObserver = void (*)(Position, bool);
	static void setGeometryObserver(GeometryObserver callback) { geometryObserver = callback; }
	class IgnoreReads {
	public:
		IgnoreReads() { ++ignoredReads; }
		~IgnoreReads() { --ignoredReads; }
		IgnoreReads(const IgnoreReads&) = delete;
		IgnoreReads& operator=(const IgnoreReads&) = delete;
	};
	static void invalidate() {
		++epoch;
		if (geometryObserver) geometryObserver({}, true);
	}
	static bool hasObserver() { return observer != nullptr && !ignoredReads; }
	static uint64_t currentEpoch() { return epoch; }
	static uint64_t currentRevision() { return revision; }
	// Check whether any tile in `watched` changed since (sinceEpoch, sinceRevision).
	static bool tilesUnchangedSince(uint64_t sinceEpoch, uint64_t sinceRevision, const TileSet& watched) {
		if (sinceEpoch != epoch) return false;
		if (sinceRevision == revision) return true;
		if (!changes.empty() && sinceRevision < changes.front().revision - 1) return false;
		const uint64_t bloom = watched.bloomMask();
		if (bloom == 0) return true;
		for (auto it = changes.rbegin(); it != changes.rend() && it->revision > sinceRevision; ++it) {
			if ((bloom & it->bit) != 0 && watched.count(it->tile)) return false;
		}
		return true;
	}
	// Merge a pre-collected tile dependency set (e.g. from an off-thread snapshot
	// search) into every active enclosing Watch scope on the dispatcher.
	static void absorbTiles(const TileSet& tiles) {
		if (tiles.empty() || !observer) return;
		for (Scope* scope = observer; scope; scope = scope->previous) {
			scope->watch.tiles.insertAll(tiles);
			if (scope->isolated) break;
		}
	}
	// Incremental journal consumer for shared caches that track per-tile reverse
	// dependencies. Returns false when epoch/overflow requires a full reset.
	template<typename Callback>
	static bool forEachChangeSince(uint64_t& lastEpoch, uint64_t& lastRevision, Callback&& onTile) {
		if (lastEpoch != epoch) {
			lastEpoch = epoch;
			lastRevision = revision;
			return false;
		}
		if (lastRevision == revision) return true;
		if (!changes.empty() && lastRevision < changes.front().revision - 1) {
			lastRevision = revision;
			return false;
		}
		for (auto it = changes.rbegin(); it != changes.rend() && it->revision > lastRevision; ++it) {
			onTile(it->tile);
		}
		lastRevision = revision;
		return true;
	}
	static void read(Position position) {
		if (!observer || ignoredReads) return;
		const uint64_t tile = key(position);
		if (tile == lastReadTile && observer == lastReadObserver) return;
		lastReadTile = tile;
		lastReadObserver = observer;
		for (Scope* scope = observer; scope; scope = scope->previous) {
			scope->watch.tiles.insert(tile);
			if (scope->isolated) break;
		}
	}
	// A cached computation must remain a dependency of each enclosing resumed search.
	static void absorb(const Watch& watch) {
		if (watch.tiles.empty() || !observer) return;
		const size_t tileCount = watch.tiles.size();
		for (Scope* scope = observer; scope; scope = scope->previous) {
			auto& destination = scope->watch;
			if (&destination != &watch && !destination.imports.matchesOrRecord(watch.identity, tileCount)) {
				destination.tiles.insertAll(watch.tiles);
			}
			if (scope->isolated) break;
		}
	}
	static void changed(Position position, Cause cause = Cause::Other) {
		if (suppressChanges) return;
		if (geometryObserver) geometryObserver(position, false);
		const uint64_t tile = key(position);
		changes.push_back({++revision, tile, tileBloomBit(tile), cause});
		if (changes.size() > 4096) changes.pop_front();
	}
private:
	static uint64_t key(Position p) { return (uint64_t(p.z) << 32) | (uint64_t(p.x) << 16) | p.y; }
	inline static uint64_t nextWatchIdentity = 0;
	inline static uint64_t revision = 0;
	inline static uint64_t epoch = 0;
	inline static uint32_t suppressChanges = 0;
	inline static uint32_t ignoredReads = 0;
	inline static GeometryObserver geometryObserver = nullptr;
	struct Change { uint64_t revision, tile, bit; Cause cause; };
	inline static std::deque<Change> changes;
	inline static Scope* observer = nullptr;
	inline static Scope* lastReadObserver = nullptr;
	inline static uint64_t lastReadTile = std::numeric_limits<uint64_t>::max();
};

} // namespace playerbot

#endif
