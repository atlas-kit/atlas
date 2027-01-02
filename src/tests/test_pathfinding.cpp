#define BOOST_TEST_MODULE pathfinding

#include "../otpch.h"

#include "../game.h"
#include "../item.h"
#include "../monster.h"
#include "../monsters.h"
#include "../tile.h"

#include <boost/test/unit_test.hpp>

extern Game g_game;

namespace {

constexpr uint8_t FLOOR = 7;

template <typename Predicate>
uint16_t findItemId(Predicate predicate)
{
	for (size_t id = 1; id < Item::items.size(); ++id) {
		if (const ItemType& itemType = Item::items[id]; itemType.id != 0 && predicate(itemType)) {
			return itemType.id;
		}
	}
	throw std::runtime_error("no matching item in items.otb");
}

struct ItemsFixture
{
	ItemsFixture()
	{
		BOOST_REQUIRE(Item::items.loadFromOtb(ITEMS_OTB_PATH));

		groundId = findItemId([](const ItemType& it) {
			return it.isGroundTile() && !it.blockSolid && !it.blockPathFind && !it.blockProjectile;
		});

		wallId = findItemId([](const ItemType& it) {
			return it.group == ITEM_GROUP_NONE && it.blockSolid && it.blockProjectile && !it.moveable;
		});
	}

	static inline uint16_t groundId = 0;
	static inline uint16_t wallId = 0;
};

// Every case uses its own start position, far enough from the others, because tiles stay on the global map
struct Field
{
	explicit Field(Position start) : start{start}, monster{std::make_shared<Monster>(&monsterType)}
	{
		addTile(0, 0);
		monster->setParent(g_game.map.getTile(start));
	}

	Position at(int dx, int dy) const
	{
		return Position(static_cast<uint16_t>(start.x + dx), static_cast<uint16_t>(start.y + dy), start.z);
	}

	void addTile(int dx, int dy)
	{
		const auto& pos = at(dx, dy);
		if (g_game.map.getTile(pos)) {
			return;
		}

		auto tile = std::make_shared<DynamicTile>(pos.x, pos.y, pos.z);
		tile->setGround(std::make_shared<Item>(ItemsFixture::groundId));
		g_game.map.setTile(pos, tile);
	}

	void addWall(int dx, int dy)
	{
		addTile(dx, dy);
		g_game.map.getTile(at(dx, dy))->internalAddThing(std::make_shared<Item>(ItemsFixture::wallId));
	}

	void addTiles(int fromX, int fromY, int toX, int toY)
	{
		for (int dx = fromX; dx <= toX; ++dx) {
			for (int dy = fromY; dy <= toY; ++dy) {
				addTile(dx, dy);
			}
		}
	}

	// Number of steps in the path, or nothing if there is no path
	std::optional<size_t> findPath(int dx, int dy, int32_t maxSearchDist) const
	{
		FindPathParams fpp;
		fpp.minTargetDist = 1;
		fpp.maxTargetDist = 1;
		fpp.maxSearchDist = maxSearchDist;

		std::vector<Direction> directions;
		if (!monster->getPathTo(at(dx, dy), directions, fpp)) {
			return std::nullopt;
		}
		return directions.size();
	}

	MonsterType monsterType;
	Position start;
	std::shared_ptr<Monster> monster;
};

constexpr int32_t FOLLOW_SEARCH_DIST = Map::maxViewportX + Map::maxViewportY;

constexpr std::array<std::pair<int, int>, 4> STRAIGHT_DIRECTIONS = {{{1, 0}, {-1, 0}, {0, 1}, {0, -1}}};

} // namespace

BOOST_TEST_GLOBAL_FIXTURE(ItemsFixture);

BOOST_AUTO_TEST_CASE(test_straight_path_with_default_range)
{
	Field field{{1000, 1000, FLOOR}};
	field.addTiles(-25, -25, 25, 25);

	for (const auto& [x, y] : STRAIGHT_DIRECTIONS) {
		for (int distance = 2; distance <= Map::maxViewportX + 1; ++distance) {
			BOOST_TEST_CONTEXT("target at " << x * distance << ", " << y * distance)
			{
				auto steps = field.findPath(x * distance, y * distance, 0);
				BOOST_REQUIRE(steps.has_value());
				BOOST_TEST(*steps == static_cast<size_t>(distance - 1));
			}
		}

		BOOST_TEST(!field.findPath(x * (Map::maxViewportX + 2), y * (Map::maxViewportY + 2), 0).has_value());
	}
}

BOOST_AUTO_TEST_CASE(test_straight_path_with_follow_range)
{
	Field field{{1100, 1000, FLOOR}};
	field.addTiles(-25, -25, 25, 25);

	for (const auto& [x, y] : STRAIGHT_DIRECTIONS) {
		for (int distance = 2; distance <= FOLLOW_SEARCH_DIST; ++distance) {
			BOOST_TEST_CONTEXT("target at " << x * distance << ", " << y * distance)
			{
				auto steps = field.findPath(x * distance, y * distance, FOLLOW_SEARCH_DIST);
				BOOST_REQUIRE(steps.has_value());
				BOOST_TEST(*steps == static_cast<size_t>(distance - 1));
			}
		}

		constexpr int tooFar = FOLLOW_SEARCH_DIST + 1;
		BOOST_TEST(!field.findPath(x * tooFar, y * tooFar, FOLLOW_SEARCH_DIST).has_value());
	}
}

BOOST_AUTO_TEST_CASE(test_custom_search_range)
{
	Field field{{1200, 1000, FLOOR}};
	field.addTiles(-25, -25, 25, 25);

	BOOST_TEST(field.findPath(5, 0, 5).has_value());
	BOOST_TEST(!field.findPath(6, 0, 5).has_value());
}

BOOST_AUTO_TEST_CASE(test_search_range_larger_than_default)
{
	Field field{{1500, 1000, FLOOR}};
	field.addTiles(0, 0, 300, 0);

	for (int distance : {FOLLOW_SEARCH_DIST + 1, FOLLOW_SEARCH_DIST + 2, 40, 100}) {
		BOOST_TEST_CONTEXT("target at " << distance)
		{
			auto steps = field.findPath(distance, 0, distance);
			BOOST_REQUIRE(steps.has_value());
			BOOST_TEST(*steps == static_cast<size_t>(distance - 1));
		}
	}

	// Ranges past the iteration limit are accepted, but the limit still applies
	BOOST_TEST(field.findPath(40, 0, 10000).has_value());
	BOOST_TEST(!field.findPath(300, 0, 10000).has_value());
}

BOOST_AUTO_TEST_CASE(test_detour_past_default_range)
{
	// The only way to the target goes around it and past the default search range
	Field field{{1300, 1000, FLOOR}};
	field.addTiles(0, 0, 18, 0);
	field.addTiles(18, 1, 18, 2);
	field.addTiles(18, 3, 22, 3);
	field.addTiles(22, 0, 24, 2);
	field.addTile(20, 0);
	field.addTile(21, 0);
	field.addWall(19, 0);

	BOOST_TEST(field.findPath(20, 0, 40).has_value());
}

BOOST_AUTO_TEST_CASE(test_unreachable_target)
{
	Field field{{1400, 1000, FLOOR}};
	field.addTiles(-25, -25, 8, 25);
	field.addTile(12, 0);

	BOOST_TEST(!field.findPath(12, 0, FOLLOW_SEARCH_DIST).has_value());
}
