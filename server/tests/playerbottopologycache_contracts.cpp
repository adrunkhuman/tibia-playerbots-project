#include <cassert>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iostream>
#include <ostream>
#include <string>
#include <vector>

#include "playerbot/nav/topology_cache.h"

using namespace playerbot;

namespace {

using namespace playerbot::topologycache;

bool portalsEqual(const PlayerBotTopologyPortal& a, const PlayerBotTopologyPortal& b)
{
	return a.approach == b.approach && a.target == b.target && a.destination == b.destination &&
	       a.direction == b.direction && a.action == b.action && a.itemId == b.itemId &&
	       a.expectedItemId == b.expectedItemId && a.minimumLevel == b.minimumLevel &&
	       a.expectedLanding == b.expectedLanding;
}

void writeFile(const std::string& path, const std::string& contents)
{
	std::ofstream out(path, std::ios::binary | std::ios::trunc);
	assert(out.is_open());
	out.write(contents.data(), static_cast<std::streamsize>(contents.size()));
	assert(out.good());
}

std::string readFileBytes(const std::string& path)
{
	std::ifstream in(path, std::ios::binary);
	assert(in.is_open());
	return std::string((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
}

Snapshot sampleSnapshot()
{
	Snapshot s;
	s.minimumPosition = Position(31800, 31500, 0);
	s.maximumPosition = Position(33500, 32900, 15);
	s.components = 2;
	s.walkNodes = {
		{(7ULL << 32) | (32369ULL << 16) | 32241ULL, 0},
		{(7ULL << 32) | (32370ULL << 16) | 32241ULL, 1},
		{(6ULL << 32) | (32370ULL << 16) | 32242ULL, 2},
	};
	s.nodeComponents = {0, 0, 1};

	PlayerBotTopologyPortal doorPortal{
		Position(32369, 32241, 7), Position(32370, 32241, 7), Position(32370, 32241, 7),
		DIRECTION_EAST, PlayerBotTopologyPortalAction::UseDoor, 1210, 1211, 25, true};
	PlayerBotTopologyPortal ropePortal{
		Position(32370, 32241, 7), Position(32370, 32242, 7), Position(32370, 32242, 6),
		DIRECTION_NONE, PlayerBotTopologyPortalAction::UseRope, 384, 0, 0, false};

	s.edges = {
		{{1, doorPortal}},
		{{2, ropePortal}},
		{},
	};
	s.componentEdges = {
		{{1, ropePortal}},
		{},
	};
	s.topologyPortals = {doorPortal, ropePortal};
	return s;
}

void checkFingerprinting(const std::string& dir)
{
	const std::string fileA = dir + "/a.bin";
	const std::string fileB = dir + "/b.bin";
	writeFile(fileA, "hello world 1234567890!");
	writeFile(fileB, "second file payload");

	const uint64_t fp1 = fileFingerprint({fileA, fileB});
	const uint64_t fp2 = fileFingerprint({fileA, fileB});
	assert(fp1 != 0);
	assert(fp1 == fp2);

	// Order and 1-byte edits must change the fingerprint.
	assert(fileFingerprint({fileB, fileA}) != fp1);
	writeFile(fileA, "hello world 1234567890?");
	assert(fileFingerprint({fileA, fileB}) != fp1);

	// Missing input or empty list must return 0 (cache disabled).
	assert(fileFingerprint({}) == 0);
	assert(fileFingerprint({fileA, dir + "/missing.bin"}) == 0);

	// Mixing additional fingerprints stays deterministic and sensitive.
	assert(mixFingerprint(0, 42) == 0);
	assert(mixFingerprint(fp1, 100) != fp1);
	assert(mixFingerprint(fp1, 100) != mixFingerprint(fp1, 101));
}

void checkRoundTripAndRejections(const std::string& dir)
{
	const std::string cachePath = dir + "/topology.cache";
	const Snapshot expected = sampleSnapshot();
	const uint64_t fp = 0x123456789ABCDEF0ULL;

	assert(save(cachePath, fp, expected.view()));
	// Atomic rename must leave no stray temp file.
	assert(!std::ifstream(cachePath + ".tmp", std::ios::binary).is_open());

	Snapshot loaded;
	assert(load(cachePath, fp, loaded));
	assert(loaded.minimumPosition == expected.minimumPosition);
	assert(loaded.maximumPosition == expected.maximumPosition);
	assert(loaded.components == expected.components);
	assert(loaded.walkNodes == expected.walkNodes);
	assert(loaded.nodeComponents == expected.nodeComponents);
	assert(loaded.edges.size() == expected.edges.size());
	for (size_t i = 0; i < expected.edges.size(); ++i) {
		assert(loaded.edges[i].size() == expected.edges[i].size());
		for (size_t j = 0; j < expected.edges[i].size(); ++j) {
			assert(loaded.edges[i][j].destinationNode == expected.edges[i][j].destinationNode);
			assert(portalsEqual(loaded.edges[i][j].portal, expected.edges[i][j].portal));
		}
	}
	assert(loaded.componentEdges.size() == expected.componentEdges.size());
	assert(loaded.componentEdges[0].size() == 1);
	assert(loaded.componentEdges[0][0].destination == 1);
	assert(portalsEqual(loaded.componentEdges[0][0].portal, expected.componentEdges[0][0].portal));
	assert(loaded.topologyPortals.size() == expected.topologyPortals.size());
	for (size_t i = 0; i < expected.topologyPortals.size(); ++i) {
		assert(portalsEqual(loaded.topologyPortals[i], expected.topologyPortals[i]));
	}

	// Fingerprint mismatch and missing file fail cleanly.
	Snapshot scratch;
	assert(!load(cachePath, fp + 1, scratch));
	assert(!load(cachePath, 0, scratch));
	assert(!load(dir + "/missing.cache", fp, scratch));

	const std::string validBytes = readFileBytes(cachePath);

	// Corrupt magic.
	{
		std::string bad = validBytes;
		bad[0] ^= 0xFF;
		writeFile(dir + "/bad-magic.cache", bad);
		assert(!load(dir + "/bad-magic.cache", fp, scratch));
	}

	// Corrupt version.
	{
		std::string bad = validBytes;
		Header hdr;
		std::memcpy(&hdr, bad.data(), sizeof(hdr));
		hdr.version += 1;
		std::memcpy(bad.data(), &hdr, sizeof(hdr));
		writeFile(dir + "/bad-version.cache", bad);
		assert(!load(dir + "/bad-version.cache", fp, scratch));
	}

	// Truncated file.
	{
		writeFile(dir + "/truncated.cache", validBytes.substr(0, validBytes.size() - 1));
		assert(!load(dir + "/truncated.cache", fp, scratch));
	}

	// Trailing garbage byte.
	{
		writeFile(dir + "/extra-byte.cache", validBytes + "x");
		assert(!load(dir + "/extra-byte.cache", fp, scratch));
	}

	// Corrupt trailer.
	{
		std::string bad = validBytes;
		bad.back() ^= 0x01;
		writeFile(dir + "/bad-trailer.cache", bad);
		assert(!load(dir + "/bad-trailer.cache", fp, scratch));
	}

	// Absurd header count must be rejected via file-size check without OOM.
	{
		std::string bad = validBytes;
		Header hdr;
		std::memcpy(&hdr, bad.data(), sizeof(hdr));
		hdr.walkNodeCount = 0xFFFFFFFFu;
		std::memcpy(bad.data(), &hdr, sizeof(hdr));
		writeFile(dir + "/bad-count.cache", bad);
		assert(!load(dir + "/bad-count.cache", fp, scratch));
	}

	// Out-of-range nodeComponent index must be rejected.
	{
		std::string bad = validBytes;
		const size_t nodeCompOffset =
		    sizeof(Header) + expected.walkNodes.size() * (sizeof(uint64_t) + sizeof(uint32_t));
		uint32_t invalidComp = expected.components;
		std::memcpy(bad.data() + nodeCompOffset, &invalidComp, sizeof(invalidComp));
		writeFile(dir + "/bad-comp.cache", bad);
		assert(!load(dir + "/bad-comp.cache", fp, scratch));
	}

	// Duplicate walkNode key must be rejected.
	{
		std::string bad = validBytes;
		uint64_t key0 = 0;
		std::memcpy(&key0, bad.data() + sizeof(Header), sizeof(key0));
		std::memcpy(bad.data() + sizeof(Header) + sizeof(uint64_t), &key0, sizeof(key0));
		writeFile(dir + "/dup-key.cache", bad);
		assert(!load(dir + "/dup-key.cache", fp, scratch));
	}
}

} // namespace

int main(int argc, char* argv[])
{
	assert(argc == 2);
	const std::string dir = argv[1];
	checkFingerprinting(dir);
	checkRoundTripAndRejections(dir);
	std::cout << "playerbot topology cache contracts passed\n";
	return 0;
}
