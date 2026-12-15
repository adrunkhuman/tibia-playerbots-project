/** Binary disk cache and content fingerprinting for PlayerBotTopology. */
#ifndef FS_PLAYERBOTTOPOLOGYCACHE_H
#define FS_PLAYERBOTTOPOLOGYCACHE_H

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <limits>
#include <string>
#include <unordered_map>
#include <vector>

#include "playerbot/nav/topology.h"

namespace playerbot::topologycache {

constexpr uint32_t kCacheMagic = 0x50425443; // "PBTC"
constexpr uint32_t kCacheVersion = 1;
constexpr uint64_t kCacheTrailer = 0x4354425050425443ULL;

struct SnapshotView {
	Position minimumPosition;
	Position maximumPosition;
	uint32_t components = 0;
	const std::unordered_map<uint64_t, uint32_t>& walkNodes;
	const std::vector<uint32_t>& nodeComponents;
	const std::vector<std::vector<PlayerBotTopologyEdge>>& edges;
	const std::vector<std::vector<PlayerBotTopologyComponentEdge>>& componentEdges;
	const std::vector<PlayerBotTopologyPortal>& topologyPortals;
};

struct Snapshot {
	Position minimumPosition;
	Position maximumPosition;
	uint32_t components = 0;
	std::unordered_map<uint64_t, uint32_t> walkNodes;
	std::vector<uint32_t> nodeComponents;
	std::vector<std::vector<PlayerBotTopologyEdge>> edges;
	std::vector<std::vector<PlayerBotTopologyComponentEdge>> componentEdges;
	std::vector<PlayerBotTopologyPortal> topologyPortals;

	SnapshotView view() const {
		return {minimumPosition, maximumPosition, components, walkNodes,
		        nodeComponents, edges, componentEdges, topologyPortals};
	}
};

struct Header {
	uint32_t magic = kCacheMagic;
	uint32_t version = kCacheVersion;
	uint64_t contentFingerprint = 0;
	uint16_t minX = 0;
	uint16_t minY = 0;
	uint8_t minZ = 0;
	uint8_t pad0 = 0;
	uint16_t maxX = 0;
	uint16_t maxY = 0;
	uint8_t maxZ = 0;
	uint8_t pad1 = 0;
	uint32_t components = 0;
	uint32_t walkNodeCount = 0;
	uint32_t nodeCount = 0;
	uint32_t topologyPortalCount = 0;
};

struct PackedPortal {
	uint16_t approachX = 0, approachY = 0;
	uint16_t targetX = 0, targetY = 0;
	uint16_t destX = 0, destY = 0;
	uint8_t approachZ = 0, targetZ = 0, destZ = 0;
	uint8_t direction = 0;
	uint8_t action = 0;
	uint8_t expectedLanding = 1;
	uint16_t itemId = 0;
	uint16_t expectedItemId = 0;
	uint32_t minimumLevel = 0;
};

struct PackedEdge {
	uint32_t destination = 0;
	PackedPortal portal;
};

inline PackedPortal packPortal(const PlayerBotTopologyPortal& portal)
{
	PackedPortal out;
	out.approachX = portal.approach.x;
	out.approachY = portal.approach.y;
	out.approachZ = portal.approach.z;
	out.targetX = portal.target.x;
	out.targetY = portal.target.y;
	out.targetZ = portal.target.z;
	out.destX = portal.destination.x;
	out.destY = portal.destination.y;
	out.destZ = portal.destination.z;
	out.direction = static_cast<uint8_t>(portal.direction);
	out.action = static_cast<uint8_t>(portal.action);
	out.expectedLanding = portal.expectedLanding ? 1 : 0;
	out.itemId = portal.itemId;
	out.expectedItemId = portal.expectedItemId;
	out.minimumLevel = portal.minimumLevel;
	return out;
}

inline PlayerBotTopologyPortal unpackPortal(const PackedPortal& in)
{
	PlayerBotTopologyPortal portal;
	portal.approach = Position(in.approachX, in.approachY, in.approachZ);
	portal.target = Position(in.targetX, in.targetY, in.targetZ);
	portal.destination = Position(in.destX, in.destY, in.destZ);
	portal.direction = static_cast<Direction>(in.direction);
	portal.action = static_cast<PlayerBotTopologyPortalAction>(in.action);
	portal.expectedLanding = in.expectedLanding != 0;
	portal.itemId = in.itemId;
	portal.expectedItemId = in.expectedItemId;
	portal.minimumLevel = in.minimumLevel;
	return portal;
}

inline uint64_t mixFingerprint(uint64_t seed, uint64_t value)
{
	if (seed == 0) return 0;
	constexpr uint64_t prime = 1099511628211ULL;
	uint64_t hash = (seed ^ value) * prime;
	return hash == 0 ? 1 : hash;
}

inline uint64_t fileFingerprint(const std::vector<std::string>& filePaths)
{
	if (filePaths.empty()) return 0;
	uint64_t hash = 14695981039346656037ULL;
	constexpr uint64_t prime = 1099511628211ULL;
	auto mix = [&](uint64_t value) {
		hash ^= value;
		hash *= prime;
	};

	std::vector<char> buffer(1 << 20); // 1 MiB streaming buffer
	for (const std::string& path : filePaths) {
		std::ifstream in(path, std::ios::binary);
		if (!in.is_open()) return 0;
		mix(static_cast<uint64_t>(path.size()));
		uint64_t totalBytes = 0;
		while (in) {
			in.read(buffer.data(), static_cast<std::streamsize>(buffer.size()));
			const size_t got = static_cast<size_t>(in.gcount());
			if (got == 0) break;
			totalBytes += got;
			size_t offset = 0;
			for (; offset + sizeof(uint64_t) <= got; offset += sizeof(uint64_t)) {
				uint64_t word = 0;
				std::memcpy(&word, buffer.data() + offset, sizeof(uint64_t));
				mix(word);
			}
			if (offset < got) {
				uint64_t tail = 0;
				std::memcpy(&tail, buffer.data() + offset, got - offset);
				mix(tail);
			}
		}
		if (!in.eof()) return 0;
		mix(totalBytes);
	}
	return hash == 0 ? 1 : hash;
}

template<typename T>
inline bool writeExact(std::ofstream& out, const T* data, size_t count)
{
	if (count == 0) return true;
	out.write(reinterpret_cast<const char*>(data), static_cast<std::streamsize>(sizeof(T) * count));
	return out.good();
}

template<typename T>
inline bool readBounded(std::ifstream& in, uint64_t& remainingBytes, T* data, size_t count)
{
	if (count == 0) return true;
	if (count > remainingBytes / sizeof(T)) return false;
	const uint64_t needed = static_cast<uint64_t>(count) * sizeof(T);
	in.read(reinterpret_cast<char*>(data), static_cast<std::streamsize>(needed));
	if (!in.good()) return false;
	remainingBytes -= needed;
	return true;
}

inline bool save(const std::string& cachePath, uint64_t fingerprint, const SnapshotView& snapshot)
{
	if (cachePath.empty() || fingerprint == 0 || snapshot.walkNodes.empty() || snapshot.edges.empty() ||
	    snapshot.components == 0) {
		return false;
	}
	if (snapshot.walkNodes.size() > std::numeric_limits<uint32_t>::max() ||
	    snapshot.edges.size() > std::numeric_limits<uint32_t>::max() ||
	    snapshot.nodeComponents.size() != snapshot.edges.size() ||
	    snapshot.componentEdges.size() != snapshot.components ||
	    snapshot.topologyPortals.size() > std::numeric_limits<uint32_t>::max()) {
		return false;
	}

	const std::string tmpPath = cachePath + ".tmp";
	std::ofstream out(tmpPath, std::ios::binary | std::ios::trunc);
	if (!out.is_open()) return false;

	auto fail = [&]() {
		out.close();
		std::remove(tmpPath.c_str());
		return false;
	};

	Header header;
	header.contentFingerprint = fingerprint;
	header.minX = snapshot.minimumPosition.x;
	header.minY = snapshot.minimumPosition.y;
	header.minZ = snapshot.minimumPosition.z;
	header.maxX = snapshot.maximumPosition.x;
	header.maxY = snapshot.maximumPosition.y;
	header.maxZ = snapshot.maximumPosition.z;
	header.components = snapshot.components;
	header.walkNodeCount = static_cast<uint32_t>(snapshot.walkNodes.size());
	header.nodeCount = static_cast<uint32_t>(snapshot.edges.size());
	header.topologyPortalCount = static_cast<uint32_t>(snapshot.topologyPortals.size());

	std::vector<uint64_t> walkKeys;
	std::vector<uint32_t> walkValues;
	walkKeys.reserve(snapshot.walkNodes.size());
	walkValues.reserve(snapshot.walkNodes.size());
	for (const auto& [key, node] : snapshot.walkNodes) {
		walkKeys.push_back(key);
		walkValues.push_back(node);
	}

	if (!writeExact(out, &header, 1) ||
	    !writeExact(out, walkKeys.data(), walkKeys.size()) ||
	    !writeExact(out, walkValues.data(), walkValues.size()) ||
	    !writeExact(out, snapshot.nodeComponents.data(), snapshot.nodeComponents.size())) {
		return fail();
	}

	std::vector<PackedEdge> packedEdges;
	for (const auto& list : snapshot.edges) {
		const uint32_t count = static_cast<uint32_t>(list.size());
		packedEdges.clear();
		packedEdges.reserve(count);
		for (const PlayerBotTopologyEdge& edge : list) {
			packedEdges.push_back({edge.destinationNode, packPortal(edge.portal)});
		}
		if (!writeExact(out, &count, 1) || !writeExact(out, packedEdges.data(), packedEdges.size())) {
			return fail();
		}
	}

	for (const auto& list : snapshot.componentEdges) {
		const uint32_t count = static_cast<uint32_t>(list.size());
		packedEdges.clear();
		packedEdges.reserve(count);
		for (const PlayerBotTopologyComponentEdge& edge : list) {
			packedEdges.push_back({edge.destination, packPortal(edge.portal)});
		}
		if (!writeExact(out, &count, 1) || !writeExact(out, packedEdges.data(), packedEdges.size())) {
			return fail();
		}
	}

	std::vector<PackedPortal> packedPortals;
	packedPortals.reserve(snapshot.topologyPortals.size());
	for (const PlayerBotTopologyPortal& portal : snapshot.topologyPortals) {
		packedPortals.push_back(packPortal(portal));
	}
	const uint64_t trailer = kCacheTrailer;
	if (!writeExact(out, packedPortals.data(), packedPortals.size()) || !writeExact(out, &trailer, 1)) {
		return fail();
	}
	out.flush();
	const bool ok = out.good();
	out.close();
	if (!ok || std::rename(tmpPath.c_str(), cachePath.c_str()) != 0) {
		std::remove(tmpPath.c_str());
		return false;
	}
	return true;
}

inline bool load(const std::string& cachePath, uint64_t fingerprint, Snapshot& out)
{
	if (cachePath.empty() || fingerprint == 0) return false;
	std::ifstream in(cachePath, std::ios::binary | std::ios::ate);
	if (!in.is_open()) return false;

	const std::streampos endPos = in.tellg();
	if (endPos < static_cast<std::streampos>(sizeof(Header) + sizeof(uint64_t))) return false;
	uint64_t remainingBytes = static_cast<uint64_t>(endPos);
	in.seekg(0, std::ios::beg);
	if (!in.good()) return false;

	Header header;
	if (!readBounded(in, remainingBytes, &header, 1) || header.magic != kCacheMagic ||
	    header.version != kCacheVersion || header.contentFingerprint != fingerprint ||
	    header.walkNodeCount == 0 || header.nodeCount == 0 || header.components == 0) {
		return false;
	}

	// Verify aggregate fixed-size array footprints before any large allocations.
	const uint64_t fixedBytes =
	    static_cast<uint64_t>(header.walkNodeCount) * (sizeof(uint64_t) + sizeof(uint32_t)) +
	    static_cast<uint64_t>(header.nodeCount) * (sizeof(uint32_t) + sizeof(uint32_t)) +
	    static_cast<uint64_t>(header.components) * sizeof(uint32_t) +
	    static_cast<uint64_t>(header.topologyPortalCount) * sizeof(PackedPortal) +
	    sizeof(uint64_t);
	if (fixedBytes > remainingBytes) return false;

	std::vector<uint64_t> walkKeys(header.walkNodeCount);
	std::vector<uint32_t> walkValues(header.walkNodeCount);
	std::vector<uint32_t> loadedNodeComponents(header.nodeCount);
	if (!readBounded(in, remainingBytes, walkKeys.data(), walkKeys.size()) ||
	    !readBounded(in, remainingBytes, walkValues.data(), walkValues.size()) ||
	    !readBounded(in, remainingBytes, loadedNodeComponents.data(), loadedNodeComponents.size())) {
		return false;
	}
	for (uint32_t comp : loadedNodeComponents) {
		if (comp >= header.components) return false;
	}

	std::vector<std::vector<PlayerBotTopologyEdge>> loadedEdges(header.nodeCount);
	std::vector<PackedEdge> packedEdges;
	for (uint32_t node = 0; node < header.nodeCount; ++node) {
		uint32_t count = 0;
		if (!readBounded(in, remainingBytes, &count, 1)) return false;
		if (count > remainingBytes / sizeof(PackedEdge)) return false;
		packedEdges.resize(count);
		if (!readBounded(in, remainingBytes, packedEdges.data(), count)) return false;
		loadedEdges[node].reserve(count);
		for (const PackedEdge& entry : packedEdges) {
			if (entry.destination >= header.nodeCount) return false;
			loadedEdges[node].push_back({entry.destination, unpackPortal(entry.portal)});
		}
	}

	std::vector<std::vector<PlayerBotTopologyComponentEdge>> loadedComponentEdges(header.components);
	for (uint32_t comp = 0; comp < header.components; ++comp) {
		uint32_t count = 0;
		if (!readBounded(in, remainingBytes, &count, 1)) return false;
		if (count > remainingBytes / sizeof(PackedEdge)) return false;
		packedEdges.resize(count);
		if (!readBounded(in, remainingBytes, packedEdges.data(), count)) return false;
		loadedComponentEdges[comp].reserve(count);
		for (const PackedEdge& entry : packedEdges) {
			if (entry.destination >= header.components) return false;
			loadedComponentEdges[comp].push_back({entry.destination, unpackPortal(entry.portal)});
		}
	}

	std::vector<PackedPortal> packedPortals(header.topologyPortalCount);
	uint64_t trailer = 0;
	if (!readBounded(in, remainingBytes, packedPortals.data(), packedPortals.size()) ||
	    !readBounded(in, remainingBytes, &trailer, 1) ||
	    trailer != kCacheTrailer || remainingBytes != 0) {
		return false;
	}

	std::unordered_map<uint64_t, uint32_t> loadedWalkNodes;
	loadedWalkNodes.reserve(header.walkNodeCount);
	for (size_t i = 0; i < walkKeys.size(); ++i) {
		if (walkValues[i] >= header.nodeCount) return false;
		loadedWalkNodes.emplace(walkKeys[i], walkValues[i]);
	}
	if (loadedWalkNodes.size() != header.walkNodeCount) return false;

	std::vector<PlayerBotTopologyPortal> loadedPortals;
	loadedPortals.reserve(packedPortals.size());
	for (const PackedPortal& portal : packedPortals) {
		loadedPortals.push_back(unpackPortal(portal));
	}

	out.minimumPosition = Position(header.minX, header.minY, header.minZ);
	out.maximumPosition = Position(header.maxX, header.maxY, header.maxZ);
	out.components = header.components;
	out.walkNodes = std::move(loadedWalkNodes);
	out.nodeComponents = std::move(loadedNodeComponents);
	out.edges = std::move(loadedEdges);
	out.componentEdges = std::move(loadedComponentEdges);
	out.topologyPortals = std::move(loadedPortals);
	return true;
}

} // namespace playerbot::topologycache

#endif
