// Copyright 2023 The Forgotten Server Authors. All rights reserved.
// Use of this source code is governed by the GPL-2.0 License that can be found in the LICENSE file.

#ifndef FS_MAP_H
#define FS_MAP_H

#include "house.h"
#include "position.h"
#include "spawn.h"
#include "town.h"

#include <boost/container_hash/hash.hpp>

class Creature;
class Tile;

static constexpr int32_t MAP_MAX_LAYERS = 16;

static constexpr uint16_t MAP_NORMALWALKCOST = 10;
static constexpr uint16_t MAP_DIAGONALWALKCOST = 25;

using SpectatorVec = boost::container::flat_set<std::shared_ptr<Creature>, std::owner_less<std::shared_ptr<Creature>>>;

struct PositionHash
{
	[[nodiscard]] size_t operator()(const Position& position) const noexcept
	{
		size_t seed = 0;
		boost::hash_combine(seed, position.x);
		boost::hash_combine(seed, position.y);
		boost::hash_combine(seed, position.z);
		return seed;
	}
};

struct FindPathParams;

static constexpr std::array<std::pair<int, int>, 8> allNeighbors = {
    {{-1, 0}, {0, 1}, {1, 0}, {0, -1}, {-1, -1}, {1, -1}, {1, 1}, {-1, 1}}};

struct AStarNode
{
	AStarNode* parent;
	uint16_t x, y;
	uint16_t g, f;
};

inline uint32_t hashCoord(uint16_t x, uint16_t y) { return (static_cast<uint32_t>(x) << 16) | y; }

enum NodeState : uint8_t
{
	NONE,
	OPEN,
	CLOSED
};

class AStarNodes
{
public:
	// Nodes to expand before giving up, so that unreachable targets do not search the whole grid
	static constexpr int MAX_ITERATIONS = 285;

	// The grid covers up to maxDistance tiles from the start, on either axis
	AStarNodes(uint16_t startX, uint16_t startY, int32_t maxDistance);
	~AStarNodes();

	AStarNodes(const AStarNodes&) = delete;
	AStarNodes& operator=(const AStarNodes&) = delete;
	AStarNode* createNode(AStarNode* parent, uint16_t x, uint16_t y, uint16_t g, uint16_t f);
	AStarNode* getNodeByPosition(uint16_t x, uint16_t y);
	AStarNode* getBestNode();

	static uint16_t getMapWalkCost(AStarNode* node, const Position& neighborPos);
	static uint16_t getTileWalkCost(const std::shared_ptr<const Creature>& creature,
	                                const std::shared_ptr<const Tile>& tile);

private:
	inline int index(uint16_t x, uint16_t y) const
	{
		int dx = static_cast<int>(x) - startX;
		int dy = static_cast<int>(y) - startY;

		if (dx < -radius || dx > radius || dy < -radius || dy > radius) {
			return -1;
		}

		return (dy + radius) * (radius * 2 + 1) + (dx + radius);
	}

	uint16_t startX;
	uint16_t startY;
	int radius;
	uint32_t gen = 0;
	bool usingScratch = false;
	AStarNode* nodes = nullptr;
	uint32_t* visitGen = nullptr;
	NodeState* state = nullptr;
	// Re-entrancy fallback buffers used only if another AStarNodes is active on the same thread.
	std::vector<AStarNode> fallbackNodes;
	std::vector<uint32_t> fallbackVisitGen;
	std::vector<NodeState> fallbackState;

	struct NodeCompare
	{
		bool operator()(const AStarNode* a, const AStarNode* b) const { return a->f > b->f; }
	};

	std::priority_queue<AStarNode*, std::vector<AStarNode*>, NodeCompare> openSet;
};

using SpectatorCache = std::unordered_map<Position, SpectatorVec, PositionHash>;
using SpectatorSectorMap = std::unordered_map<uint32_t, SpectatorCache>;

static constexpr int32_t FLOOR_BITS = 3;
static constexpr int32_t FLOOR_SIZE = (1 << FLOOR_BITS);
static constexpr int32_t FLOOR_MASK = (FLOOR_SIZE - 1);

struct Floor
{
	constexpr Floor() = default;

	// non-copyable
	Floor(const Floor&) = delete;
	Floor& operator=(const Floor&) = delete;

	std::shared_ptr<Tile> tiles[FLOOR_SIZE][FLOOR_SIZE] = {};
};

class FrozenPathingConditionCall;
class QTreeLeafNode;

class QTreeNode
{
public:
	constexpr QTreeNode() = default;
	virtual ~QTreeNode();

	// non-copyable
	QTreeNode(const QTreeNode&) = delete;
	QTreeNode& operator=(const QTreeNode&) = delete;

	bool isLeaf() const { return leaf; }

	QTreeLeafNode* getLeaf(uint32_t x, uint32_t y);

	template <typename Leaf, typename Node>
	static Leaf getLeafStatic(Node node, uint32_t x, uint32_t y)
	{
		do {
			node = node->child[((x & 0x8000) >> 15) | ((y & 0x8000) >> 14)];
			if (!node) {
				return nullptr;
			}

			x <<= 1;
			y <<= 1;
		} while (!node->leaf);
		return static_cast<Leaf>(node);
	}

	QTreeLeafNode* createLeaf(uint32_t x, uint32_t y, uint32_t level);

protected:
	bool leaf = false;

private:
	QTreeNode* child[4] = {};

	friend class Map;
};

class QTreeLeafNode final : public QTreeNode
{
public:
	QTreeLeafNode()
	{
		leaf = true;
		newLeaf = true;
	}
	~QTreeLeafNode();

	// non-copyable
	QTreeLeafNode(const QTreeLeafNode&) = delete;
	QTreeLeafNode& operator=(const QTreeLeafNode&) = delete;

	Floor* createFloor(uint32_t z);
	Floor* getFloor(uint8_t z) const { return array[z]; }

	void addCreature(std::shared_ptr<Creature> c) { creatures.emplace(std::move(c)); }
	void removeCreature(const std::shared_ptr<Creature>& c) { creatures.erase(c); }

private:
	static bool newLeaf;
	QTreeLeafNode* leafS = nullptr;
	QTreeLeafNode* leafE = nullptr;
	Floor* array[MAP_MAX_LAYERS] = {};
	boost::container::flat_set<std::shared_ptr<Creature>> creatures;

	friend class Map;
	friend class QTreeNode;
};

/**
 * Map class.
 * Holds all the actual map-data
 */

class Map
{
public:
	static constexpr int32_t maxViewportX = 11; // min value: maxClientViewportX + 1
	static constexpr int32_t maxViewportY = 11; // min value: maxClientViewportY + 1
	static constexpr int32_t maxClientViewportX = 8;
	static constexpr int32_t maxClientViewportY = 6;
	static constexpr int16_t nodeReserveSize = static_cast<int16_t>((maxViewportX * maxViewportY * 3) / 2);

	uint32_t clean() const;

	/**
	 * Load a map.
	 */
	void loadMap(const std::string& identifier, bool loadHouses, bool isCalledByLua = true);

	/**
	 * Save a map.
	 * \returns true if the map was saved successfully
	 */
	static bool save();

	/**
	 * Get a single tile.
	 * \returns A pointer to that tile.
	 */
	std::shared_ptr<Tile> getTile(uint16_t x, uint16_t y, uint8_t z) const;
	std::shared_ptr<Tile> getTile(const Position& pos) const { return getTile(pos.x, pos.y, pos.z); }

	/**
	 * Set a single tile.
	 */
	void setTile(uint16_t x, uint16_t y, uint8_t z, const std::shared_ptr<Tile>& newTile);
	void setTile(const Position& pos, const std::shared_ptr<Tile>& newTile) { setTile(pos.x, pos.y, pos.z, newTile); }

	/**
	 * Removes a single tile.
	 */
	void removeTile(uint16_t x, uint16_t y, uint8_t z);
	void removeTile(const Position& pos) { removeTile(pos.x, pos.y, pos.z); }

	/**
	 * Place a creature on the map
	 * \param centerPos The position to place the creature
	 * \param creature Creature to place on the map
	 * \param extendedPos If true, the creature will in first-hand be placed 2
	 * tiles away \param forceLogin If true, placing the creature will not fail
	 * because of obstacles (creatures/chests)
	 */
	bool placeCreature(const Position& centerPos, const std::shared_ptr<Creature>& creature, bool extendedPos = false,
	                   bool forceLogin = false);

	void moveCreature(const std::shared_ptr<Creature>& creature, const std::shared_ptr<Tile>& newTile,
	                  bool forceTeleport = false);

	void getSpectators(SpectatorVec& spectators, const Position& centerPos, bool multifloor = false,
	                   bool onlyPlayers = false, int32_t minRangeX = 0, int32_t maxRangeX = 0, int32_t minRangeY = 0,
	                   int32_t maxRangeY = 0);

	void clearSpectatorCache();
	void clearSpectatorCache(const Position& pos);
	void clearPlayersSpectatorCache();
	void clearPlayersSpectatorCache(const Position& pos);

	/**
	 * Checks if you can throw an object to that position
	 *	\param fromPos from Source point
	 *	\param toPos Destination point
	 *	\param rangex maximum allowed range horizontally
	 *	\param rangey maximum allowed range vertically
	 *	\param checkLineOfSight checks if there is any blocking objects in the
	 *way \param sameFloor checks if the destination is on same floor \returns
	 *The result if you can throw there or not
	 */
	bool canThrowObjectTo(const Position& fromPos, const Position& toPos, bool checkLineOfSight = true,
	                      bool sameFloor = false, int32_t rangex = Map::maxClientViewportX,
	                      int32_t rangey = Map::maxClientViewportY) const;

	/**
	 * Checks if there are no obstacles on that position
	 *	\param blockFloor counts the ground tile as an obstacle
	 *	\returns The result if there is an obstacle or not
	 */
	bool isTileClear(uint16_t x, uint16_t y, uint8_t z, bool blockFloor = false, bool pathfinding = false) const;

	/**
	 * Checks if path is clear from fromPos to toPos
	 * Notice: This only checks a straight line if the path is clear, for path
	 *finding use getPathTo. \param fromPos from Source point \param toPos
	 *Destination point \param sameFloor checks if the destination is on same
	 *floor \returns The result if there is no obstacles
	 */
	bool isSightClear(const Position& fromPos, const Position& toPos, bool sameFloor = false,
	                  bool pathfinding = false) const;
	bool checkSightLine(uint16_t x0, uint16_t y0, uint16_t x1, uint16_t y1, uint8_t z, bool pathfinding = false) const;

	const std::shared_ptr<Tile> canWalkTo(const std::shared_ptr<const Creature>& creature, const Position& pos) const;

	bool getPathMatching(const std::shared_ptr<const Creature>& creature, const Position& targetPos,
	                     std::vector<Direction>& dirList, const FrozenPathingConditionCall& pathCondition,
	                     const FindPathParams& fpp) const;

	std::map<std::string, Position> waypoints;

	QTreeLeafNode* getQTNode(uint16_t x, uint16_t y)
	{
		return QTreeNode::getLeafStatic<QTreeLeafNode*, QTreeNode*>(&root, x, y);
	}

	Spawns spawns;
	Towns towns;

private:
	SpectatorSectorMap spectatorCacheBySector;
	SpectatorSectorMap playersSpectatorCacheBySector;

	QTreeNode root;

	uint32_t width = 0;
	uint32_t height = 0;

private:
	// Actually scans the map for spectators
	void getSpectatorsInternal(SpectatorVec& spectators, const Position& centerPos, int32_t minRangeX,
	                           int32_t maxRangeX, int32_t minRangeY, int32_t maxRangeY, int32_t minRangeZ,
	                           int32_t maxRangeZ, bool onlyPlayers) const;

	friend class Game;
};

#endif // FS_MAP_H
