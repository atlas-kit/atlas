#define BOOST_TEST_MODULE tile

#include "../otpch.h"

#include "../container.h"
#include "../item.h"
#include "../tile.h"

#include <boost/test/unit_test.hpp>

namespace {

struct ItemsFixture
{
	ItemsFixture() { Item::items.loadFromOtb(TFS_SOURCE_DIR "/data/items/items.otb"); }
	~ItemsFixture() { Item::items.clear(); }
};

template <class Predicate>
std::shared_ptr<Item> createFirstItem(Predicate predicate)
{
	auto it = std::ranges::find_if(Item::items, [&](const ItemType& type) { return type.id != 0 && predicate(type); });
	BOOST_REQUIRE((it != Item::items.end()));
	return Item::CreateItem(it->id);
}

std::shared_ptr<Item> createCorpse()
{
	return createFirstItem([](const ItemType& type) { return type.isContainer() && !type.alwaysOnTop; });
}

std::shared_ptr<Tile> createTile(size_t itemCount)
{
	const auto tile = std::make_shared<DynamicTile>(100, 100, 7);
	tile->internalAddThing(
	    createFirstItem([](const ItemType& type) { return type.isGroundTile() && !type.blockSolid; }));
	for (size_t i = 0; i < itemCount; ++i) {
		tile->internalAddThing(createCorpse());
	}
	BOOST_REQUIRE(tile->getItemCount() == itemCount);
	return tile;
}

} // namespace

BOOST_GLOBAL_FIXTURE(ItemsFixture);

BOOST_AUTO_TEST_CASE(test_regular_add_is_limited)
{
	const auto item = createCorpse();
	BOOST_TEST(createTile(TILE_MAX_ITEMS - 1)->queryAdd(0, item, 1, 0) == RETURNVALUE_NOERROR);
	BOOST_TEST(createTile(TILE_MAX_ITEMS)->queryAdd(0, item, 1, 0) == RETURNVALUE_NOTPOSSIBLE);
}

BOOST_AUTO_TEST_CASE(test_corpse_is_added_to_full_tile)
{
	const auto tile = createTile(TILE_MAX_ITEMS);
	const auto corpse = createCorpse();

	// Creature::dropCorpse adds the corpse with FLAG_NOLIMIT
	BOOST_TEST(tile->queryAdd(0, corpse, 1, FLAG_NOLIMIT) == RETURNVALUE_NOERROR);
	tile->addThing(0, corpse);

	BOOST_TEST(tile->getItemCount() == TILE_MAX_ITEMS + 1);
	BOOST_TEST(tile->getThingIndex(corpse) != -1);
	BOOST_TEST(corpse->getParent() == tile);
}

BOOST_AUTO_TEST_CASE(test_hard_limit)
{
	const auto tile = createTile(0);
	const auto corpse = createCorpse();

	// fill the list directly, adding this many items one by one is too slow
	auto items = tile->makeItemList();
	items->insert(items->end(), TILE_HARD_MAX_ITEMS, createCorpse());

	BOOST_TEST(tile->queryAdd(0, corpse, 1, FLAG_NOLIMIT) == RETURNVALUE_NOTPOSSIBLE);

	tile->addThing(0, corpse);
	tile->internalAddThing(corpse);
	BOOST_TEST(tile->getItemCount() == TILE_HARD_MAX_ITEMS);
	BOOST_TEST(!corpse->hasParent());
}
