// Copyright 2023 The Forgotten Server Authors. All rights reserved.
// Use of this source code is governed by the GPL-2.0 License that can be found in the LICENSE file.

#include "otpch.h"

#include "iologindata.h"

#include "condition.h"
#include "configmanager.h"
#include "databasetasks.h"
#include "game.h"
#include "tasks.h"

#include <unordered_map>
#include <unordered_set>

extern Game g_game;
extern DatabaseTasks g_databaseTasks;
extern Dispatcher g_dispatcher;

namespace {
std::unordered_set<uint32_t> g_savingPlayers;
std::unordered_map<uint32_t, std::vector<std::function<void()>>> g_saveWaiters;

void appendItemInserts(const std::shared_ptr<const Player>& player, const ItemBlockList& itemList,
                       const std::string& header, PropWriteStream& propWriteStream,
                       std::vector<std::string>& outQueries, int32_t startSid = 100)
{
	if (itemList.empty()) {
		return;
	}
	Database& db = Database::getInstance();
	std::vector<std::pair<std::shared_ptr<Container>, int32_t>> containers;
	containers.reserve(itemList.size());
	int32_t runningId = startSid;
	const auto& openContainers = player->getOpenContainers();

	std::string buf;
	buf.reserve(65536);
	auto pushRow = [&](const std::string& row) {
		if (buf.empty()) {
			buf = header;
			buf.push_back('(');
			buf.append(row);
			buf.push_back(')');
		} else if (buf.size() + row.size() + 4 > 512 * 1024) {
			outQueries.push_back(std::move(buf));
			buf = header;
			buf.push_back('(');
			buf.append(row);
			buf.push_back(')');
		} else {
			buf.append(",(");
			buf.append(row);
			buf.push_back(')');
		}
	};

	for (const auto& it : itemList) {
		int32_t pid = it.first;
		const auto& item = it.second;
		++runningId;
		if (const auto& container = item->asContainer()) {
			if (container->getIntAttr(ITEM_ATTRIBUTE_OPENCONTAINER)) {
				container->setIntAttr(ITEM_ATTRIBUTE_OPENCONTAINER, 0);
			}
			if (!openContainers.empty()) {
				for (auto&& [cid, openContainer] : openContainers | std::views::as_const) {
					if (openContainer.container == container) {
						container->setIntAttr(ITEM_ATTRIBUTE_OPENCONTAINER, static_cast<int64_t>(cid) + 1);
						break;
					}
				}
			}
			containers.emplace_back(container, runningId);
		}
		propWriteStream.clear();
		item->serializeAttr(propWriteStream);
		pushRow(std::format("{:d}, {:d}, {:d}, {:d}, {:d}, {:s}", player->getGUID(), pid, runningId,
		                    item->getID(), item->getSubType(), db.escapeString(propWriteStream.getStream())));
	}

	for (size_t i = 0; i < containers.size(); ++i) {
		const auto [container, parentId] = containers[i];
		for (const auto& item : container->getItemList()) {
			++runningId;
			if (const auto& subContainer = item->asContainer()) {
				containers.emplace_back(subContainer, runningId);
				if (subContainer->getIntAttr(ITEM_ATTRIBUTE_OPENCONTAINER)) {
					subContainer->setIntAttr(ITEM_ATTRIBUTE_OPENCONTAINER, 0);
				}
				if (!openContainers.empty()) {
					for (auto&& [cid, openContainer] : openContainers | std::views::as_const) {
						if (openContainer.container == subContainer) {
							subContainer->setIntAttr(ITEM_ATTRIBUTE_OPENCONTAINER, cid + 1);
							break;
						}
					}
				}
			}
			propWriteStream.clear();
			item->serializeAttr(propWriteStream);
			pushRow(std::format("{:d}, {:d}, {:d}, {:d}, {:d}, {:s}", player->getGUID(), parentId, runningId,
			                    item->getID(), item->getSubType(), db.escapeString(propWriteStream.getStream())));
		}
	}
	if (!buf.empty()) {
		outQueries.push_back(std::move(buf));
	}
}
} // namespace

bool IOLoginData::isPlayerSaving(uint32_t guid)
{
	return g_savingPlayers.contains(guid);
}

void IOLoginData::waitForPlayerSave(uint32_t guid, std::function<void()> callback)
{
	if (!g_savingPlayers.contains(guid)) {
		if (callback) {
			callback();
		}
		return;
	}
	g_saveWaiters[guid].push_back(std::move(callback));
}

uint32_t IOLoginData::getAccountIdByPlayerName(const std::string& playerName)
{
	Database& db = Database::getInstance();

	const auto& result = db.storeQuery(
	    std::format("SELECT `account_id` FROM `players` WHERE `name` = {:s}", db.escapeString(playerName)));
	if (!result) {
		return 0;
	}
	return result->getNumber<uint32_t>("account_id");
}

uint32_t IOLoginData::getAccountIdByPlayerId(uint32_t playerId)
{
	Database& db = Database::getInstance();

	const auto& result = db.storeQuery(std::format("SELECT `account_id` FROM `players` WHERE `id` = {:d}", playerId));
	if (!result) {
		return 0;
	}
	return result->getNumber<uint32_t>("account_id");
}

AccountType_t IOLoginData::getAccountType(uint32_t accountId)
{
	const auto& result =
	    Database::getInstance().storeQuery(std::format("SELECT `type` FROM `accounts` WHERE `id` = {:d}", accountId));
	if (!result) {
		return ACCOUNT_TYPE_NORMAL;
	}
	return static_cast<AccountType_t>(result->getNumber<uint16_t>("type"));
}

void IOLoginData::setAccountType(uint32_t accountId, AccountType_t accountType)
{
	Database::getInstance().executeQuery(std::format("UPDATE `accounts` SET `type` = {:d} WHERE `id` = {:d}",
	                                                 static_cast<uint16_t>(accountType), accountId));
}

void IOLoginData::updateOnlineStatus(uint32_t guid, bool login)
{
	if (getBoolean(ConfigManager::ALLOW_CLONES)) {
		return;
	}

	if (login) {
		Database::getInstance().executeQuery(std::format("INSERT INTO `players_online` VALUES ({:d})", guid));
	} else {
		Database::getInstance().executeQuery(
		    std::format("DELETE FROM `players_online` WHERE `player_id` = {:d}", guid));
	}
}

bool IOLoginData::preloadPlayer(const std::shared_ptr<Player>& player)
{
	Database& db = Database::getInstance();

	const auto& result = db.storeQuery(std::format(
	    "SELECT `p`.`name`, `p`.`account_id`, `p`.`group_id`, `a`.`type`, `a`.`premium_ends_at` FROM `players` AS `p` JOIN `accounts` AS `a` ON `a`.`id` = `p`.`account_id` WHERE `p`.`id` = {:d} AND `p`.`deletion` = 0",
	    player->getGUID()));
	if (!result) {
		return false;
	}

	player->setName(result->getString("name"));
	Group* group = g_game.groups.getGroup(result->getNumber<uint16_t>("group_id"));
	if (!group) {
		std::cout << "[Error - IOLoginData::preloadPlayer] " << player->name << " has Group ID "
		          << result->getNumber<uint16_t>("group_id") << " which doesn't exist." << std::endl;
		return false;
	}
	player->setGroup(group);
	player->accountNumber = result->getNumber<uint32_t>("account_id");
	player->accountType = static_cast<AccountType_t>(result->getNumber<uint16_t>("type"));
	player->premiumEndsAt = result->getDateTime("premium_ends_at");
	return true;
}

void IOLoginData::loadPlayerByIdAsync(uint32_t id, std::function<void(std::shared_ptr<DBResult>)> callback)
{
	auto sharedCb = std::make_shared<std::function<void(std::shared_ptr<DBResult>)>>(std::move(callback));
	const bool enqueued = g_databaseTasks.addWorkTask([id, sharedCb](Database& db) {
		auto res = db.storeQuery(std::format(
		    "SELECT `id`, `name`, `account_id`, `group_id`, `sex`, `vocation`, `experience`, `level`, `maglevel`, `health`, `healthmax`, `blessings`, `mana`, `manamax`, `manaspent`, `soul`, `lookbody`, `lookfeet`, `lookhead`, `looklegs`, `looktype`, `lookaddons`, `lookmount`, `lookmounthead`, `lookmountbody`, `lookmountlegs`, `lookmountfeet`, `posx`, `posy`, `posz`, `cap`, `lastlogin`, `lastlogout`, `lastip`, `conditions`, `skulltime`, `skull`, `town_id`, `balance`, `offlinetraining_time`, `offlinetraining_skill`, `stamina`, `skill_fist`, `skill_fist_tries`, `skill_club`, `skill_club_tries`, `skill_sword`, `skill_sword_tries`, `skill_axe`, `skill_axe_tries`, `skill_dist`, `skill_dist_tries`, `skill_shielding`, `skill_shielding_tries`, `skill_fishing`, `skill_fishing_tries`, `direction`, `save` FROM `players` WHERE `id` = {:d}",
		    id));
		g_dispatcher.addTask([res = std::move(res), sharedCb]() mutable {
			if (*sharedCb) (*sharedCb)(std::move(res));
		});
	});
	if (!enqueued && *sharedCb) {
		// DatabaseTasks is stopping; invoke callback with nullptr so login reservations are released.
		(*sharedCb)(nullptr);
	}
}

bool IOLoginData::loadPlayerById(const std::shared_ptr<Player>& player, uint32_t id)
{
	if (g_savingPlayers.contains(id)) {
		g_databaseTasks.flush();
	}
	Database& db = Database::getInstance();
	return loadPlayer(
	    player,
	    db.storeQuery(std::format(
	        "SELECT `id`, `name`, `account_id`, `group_id`, `sex`, `vocation`, `experience`, `level`, `maglevel`, `health`, `healthmax`, `blessings`, `mana`, `manamax`, `manaspent`, `soul`, `lookbody`, `lookfeet`, `lookhead`, `looklegs`, `looktype`, `lookaddons`, `lookmount`, `lookmounthead`, `lookmountbody`, `lookmountlegs`, `lookmountfeet`, `posx`, `posy`, `posz`, `cap`, `lastlogin`, `lastlogout`, `lastip`, `conditions`, `skulltime`, `skull`, `town_id`, `balance`, `offlinetraining_time`, `offlinetraining_skill`, `stamina`, `skill_fist`, `skill_fist_tries`, `skill_club`, `skill_club_tries`, `skill_sword`, `skill_sword_tries`, `skill_axe`, `skill_axe_tries`, `skill_dist`, `skill_dist_tries`, `skill_shielding`, `skill_shielding_tries`, `skill_fishing`, `skill_fishing_tries`, `direction`, `save` FROM `players` WHERE `id` = {:d}",
	        id)));
}

bool IOLoginData::loadPlayerByName(const std::shared_ptr<Player>& player, const std::string& name)
{
	if (!g_savingPlayers.empty()) {
		g_databaseTasks.flush();
	}
	Database& db = Database::getInstance();
	return loadPlayer(
	    player,
	    db.storeQuery(std::format(
	        "SELECT `id`, `name`, `account_id`, `group_id`, `sex`, `vocation`, `experience`, `level`, `maglevel`, `health`, `healthmax`, `blessings`, `mana`, `manamax`, `manaspent`, `soul`, `lookbody`, `lookfeet`, `lookhead`, `looklegs`, `looktype`, `lookaddons`, `lookmount`, `lookmounthead`, `lookmountbody`, `lookmountlegs`, `lookmountfeet`, `posx`, `posy`, `posz`, `cap`, `lastlogin`, `lastlogout`, `lastip`, `conditions`, `skulltime`, `skull`, `town_id`, `balance`, `offlinetraining_time`, `offlinetraining_skill`, `stamina`, `skill_fist`, `skill_fist_tries`, `skill_club`, `skill_club_tries`, `skill_sword`, `skill_sword_tries`, `skill_axe`, `skill_axe_tries`, `skill_dist`, `skill_dist_tries`, `skill_shielding`, `skill_shielding_tries`, `skill_fishing`, `skill_fishing_tries`, `direction`, `save` FROM `players` WHERE `name` = {:s}",
	        db.escapeString(name))));
}

static GuildWarVector getWarList(uint32_t guildId)
{
	const auto& result = Database::getInstance().storeQuery(std::format(
	    "SELECT `guild1`, `guild2` FROM `guild_wars` WHERE (`guild1` = {:d} OR `guild2` = {:d}) AND `ended` = 0 AND `status` = 1",
	    guildId, guildId));
	if (!result) {
		return {};
	}

	GuildWarVector guildWarVector;
	do {
		uint32_t guild1 = result->getNumber<uint32_t>("guild1");
		if (guildId != guild1) {
			guildWarVector.push_back(guild1);
		} else {
			guildWarVector.push_back(result->getNumber<uint32_t>("guild2"));
		}
	} while (result->next());
	return guildWarVector;
}

bool IOLoginData::loadPlayer(const std::shared_ptr<Player>& player, std::shared_ptr<DBResult> result)
{
	if (!result) {
		return false;
	}

	Database& db = Database::getInstance();

	uint32_t accountId = result->getNumber<uint32_t>("account_id");

	const auto& account =
	    db.storeQuery(std::format("SELECT `type`, `premium_ends_at` FROM `accounts` WHERE `id` = {:d}", accountId));
	if (!account) {
		return false;
	}

	player->accountType = static_cast<AccountType_t>(account->getNumber<int32_t>("type"));
	player->premiumEndsAt = account->getDateTime("premium_ends_at");

	player->setGUID(result->getNumber<uint32_t>("id"));
	player->name = result->getString("name");
	player->accountNumber = accountId;
	player->setSaveEnabled(result->getNumber<uint16_t>("save") != 0);

	Group* group = g_game.groups.getGroup(result->getNumber<uint16_t>("group_id"));
	if (!group) {
		std::cout << "[Error - IOLoginData::loadPlayer] " << player->name << " has Group ID "
		          << result->getNumber<uint16_t>("group_id") << " which doesn't exist" << std::endl;
		return false;
	}
	player->setGroup(group);

	player->bankBalance = result->getNumber<uint64_t>("balance");

	player->setSex(static_cast<PlayerSex_t>(result->getNumber<uint16_t>("sex")));
	player->level = std::max<uint32_t>(1, result->getNumber<uint32_t>("level"));

	uint64_t experience = result->getNumber<uint64_t>("experience");

	uint64_t currExpCount = Player::getExpForLevel(player->level);
	uint64_t nextExpCount = Player::getExpForLevel(player->level + 1);
	if (experience < currExpCount || experience > nextExpCount) {
		experience = currExpCount;
	}

	player->experience = experience;

	if (currExpCount < nextExpCount) {
		player->levelPercent =
		    Player::getBasisPointLevel(player->experience - currExpCount, nextExpCount - currExpCount);
	} else {
		player->levelPercent = 0;
	}

	player->soul = result->getNumber<uint16_t>("soul");
	player->capacity = result->getNumber<uint32_t>("cap") * 100;
	player->blessings = result->getNumber<uint16_t>("blessings");

	auto conditions = result->getString("conditions");
	PropStream propStream;
	propStream.init(conditions.data(), conditions.size());

	auto condition = Condition::createCondition(propStream);
	while (condition) {
		if (condition->unserialize(propStream)) {
			player->storedConditionList.push_front(std::move(condition));
		}
		condition = Condition::createCondition(propStream);
	}

	if (!player->setVocation(result->getNumber<uint16_t>("vocation"))) {
		std::cout << "[Error - IOLoginData::loadPlayer] " << player->name << " has Vocation ID "
		          << result->getNumber<uint16_t>("vocation") << " which doesn't exist" << std::endl;
		return false;
	}

	player->mana = result->getNumber<uint32_t>("mana");
	player->manaMax = result->getNumber<uint32_t>("manamax");
	player->magLevel = result->getNumber<uint32_t>("maglevel");

	uint64_t nextManaCount = player->vocation->getReqMana(player->magLevel + 1);
	uint64_t manaSpent = result->getNumber<uint64_t>("manaspent");
	if (manaSpent > nextManaCount) {
		manaSpent = 0;
	}

	player->manaSpent = manaSpent;
	player->magLevelPercent = Player::getBasisPointLevel(player->manaSpent, nextManaCount);

	player->health = result->getNumber<int32_t>("health");
	player->healthMax = result->getNumber<int32_t>("healthmax");

	player->defaultOutfit.lookType = result->getNumber<uint16_t>("looktype");
	player->defaultOutfit.lookHead = result->getNumber<uint16_t>("lookhead");
	player->defaultOutfit.lookBody = result->getNumber<uint16_t>("lookbody");
	player->defaultOutfit.lookLegs = result->getNumber<uint16_t>("looklegs");
	player->defaultOutfit.lookFeet = result->getNumber<uint16_t>("lookfeet");
	player->defaultOutfit.lookAddons = result->getNumber<uint16_t>("lookaddons");
	player->defaultOutfit.lookMount = result->getNumber<uint16_t>("lookmount");
	player->defaultOutfit.lookMountHead = result->getNumber<uint16_t>("lookmounthead");
	player->defaultOutfit.lookMountBody = result->getNumber<uint16_t>("lookmountbody");
	player->defaultOutfit.lookMountLegs = result->getNumber<uint16_t>("lookmountlegs");
	player->defaultOutfit.lookMountFeet = result->getNumber<uint16_t>("lookmountfeet");
	player->currentOutfit = player->defaultOutfit;
	player->setDirection(static_cast<Direction>(result->getNumber<uint16_t>("direction")));

	if (g_game.getWorldType() != WORLD_TYPE_PVP_ENFORCED) {
		const auto skullSeconds =
		    duration_cast<std::chrono::seconds>(result->getDateTime("skulltime") - std::chrono::system_clock::now());
		if (skullSeconds > std::chrono::seconds::zero()) {
			// ensure that we round up the number of ticks
			player->skullTicks = skullSeconds + 2s;

			uint16_t skull = result->getNumber<uint16_t>("skull");
			if (skull == SKULL_RED) {
				player->setSkull(SKULL_RED);
			} else if (skull == SKULL_BLACK) {
				player->setSkull(SKULL_BLACK);
			}
		}
	}

	player->setLoginPosition(
	    {result->getNumber<uint16_t>("posx"), result->getNumber<uint16_t>("posy"), result->getNumber<uint8_t>("posz")});

	player->lastLoginSaved = result->getDateTime("lastlogin");
	player->lastLogout = result->getDateTime("lastlogout");

	player->offlineTrainingTime = std::chrono::seconds{result->getNumber<int32_t>("offlinetraining_time")};
	player->offlineTrainingSkill = result->getNumber<int32_t>("offlinetraining_skill");

	const Town* town = g_game.map.towns.getTown(result->getNumber<uint32_t>("town_id"));
	if (!town) {
		std::cout << "[Error - IOLoginData::loadPlayer] " << player->name << " has Town ID "
		          << result->getNumber<uint32_t>("town_id") << " which doesn't exist" << std::endl;
		return false;
	}

	player->town = town;

	const Position& loginPos = player->getLoginPosition();
	if (loginPos.x == 0 && loginPos.y == 0 && loginPos.z == 0) {
		player->setLoginPosition(player->getTemplePosition());
	}

	player->staminaMinutes = result->getNumber<uint16_t>("stamina");

	static const std::string skillNames[] = {"skill_fist", "skill_club",      "skill_sword",  "skill_axe",
	                                         "skill_dist", "skill_shielding", "skill_fishing"};
	static const std::string skillNameTries[] = {"skill_fist_tries",   "skill_club_tries", "skill_sword_tries",
	                                             "skill_axe_tries",    "skill_dist_tries", "skill_shielding_tries",
	                                             "skill_fishing_tries"};
	static constexpr size_t size = sizeof(skillNames) / sizeof(std::string);
	for (uint8_t i = 0; i < size; ++i) {
		uint16_t skillLevel = result->getNumber<uint16_t>(skillNames[i]);
		uint64_t skillTries = result->getNumber<uint64_t>(skillNameTries[i]);
		uint64_t nextSkillTries = player->vocation->getReqSkillTries(i, skillLevel + 1);
		if (skillTries > nextSkillTries) {
			skillTries = 0;
		}

		player->skills[i].level = skillLevel;
		player->skills[i].tries = skillTries;
		player->skills[i].percent = Player::getBasisPointLevel(skillTries, nextSkillTries);
	}

	if (const auto& guildMembershipRes = db.storeQuery(
	        std::format("SELECT `guild_id`, `rank_id`, `nick` FROM `guild_membership` WHERE `player_id` = {:d}",
	                    player->getGUID()))) {
		uint32_t guildId = guildMembershipRes->getNumber<uint32_t>("guild_id");
		uint32_t playerRankId = guildMembershipRes->getNumber<uint32_t>("rank_id");
		player->guildNick = guildMembershipRes->getString("nick");

		auto guild = g_game.getGuild(guildId);
		if (!guild) {
			guild = IOGuild::loadGuild(guildId);
			if (guild) {
				g_game.addGuild(guild);
			} else {
				std::cout << "[Warning - IOLoginData::loadPlayer] " << player->name << " has Guild ID " << guildId
				          << " which doesn't exist" << std::endl;
			}
		}

		if (guild) {
			player->guild = guild;
			auto rank = guild->getRankById(playerRankId);
			if (!rank) {
				if (const auto& rankRes = db.storeQuery(std::format(
				        "SELECT `id`, `name`, `level` FROM `guild_ranks` WHERE `id` = {:d}", playerRankId))) {
					guild->addRank(rankRes->getNumber<uint32_t>("id"), rankRes->getString("name"),
					               rankRes->getNumber<uint16_t>("level"));
				}

				rank = guild->getRankById(playerRankId);
				if (!rank) {
					player->guild.reset();
				}
			}

			player->guildRank = rank;
			player->guildWarVector = getWarList(guildId);

			if (const auto& membersRes = db.storeQuery(std::format(
			        "SELECT COUNT(*) AS `members` FROM `guild_membership` WHERE `guild_id` = {:d}", guildId))) {
				guild->setMemberCount(membersRes->getNumber<uint32_t>("members"));
			}
		}
	}

	if (const auto& spellsRes = db.storeQuery(std::format(
	        "SELECT `player_id`, `name` FROM `player_spells` WHERE `player_id` = {:d}", player->getGUID()))) {
		do {
			player->learnedInstantSpellList.emplace_front(spellsRes->getString("name"));
		} while (spellsRes->next());
	}

	// load inventory items
	ItemMap itemMap;
	std::map<uint8_t, std::shared_ptr<Container>> openContainersList;

	if (const auto& playerItemsRes = db.storeQuery(std::format(
	        "SELECT `pid`, `sid`, `itemtype`, `count`, `attributes` FROM `player_items` WHERE `player_id` = {:d} ORDER BY `sid` DESC",
	        player->getGUID()))) {
		loadItems(itemMap, playerItemsRes);

		for (auto&& [item, pid] : itemMap | std::views::reverse | std::views::values) {
			if (const auto& itemContainer = item->asContainer()) {
				uint8_t cid = item->getIntAttr(ITEM_ATTRIBUTE_OPENCONTAINER);
				if (cid > 0) {
					openContainersList.emplace(cid, itemContainer);
				}
			}

			if (pid >= CONST_SLOT_FIRST && pid <= CONST_SLOT_LAST) {
				player->internalAddThing(pid, item);
			} else {
				auto it2 = itemMap.find(pid);
				if (it2 == itemMap.end()) {
					continue;
				}

				if (const auto& container = it2->second.first->asContainer()) {
					container->internalAddThing(item);
				}
			}
		}
	}

	for (auto&& [cid, container] : openContainersList | std::views::as_const) {
		player->addContainer(cid - 1, container);
		player->onSendContainer(container);
	}

	// Lazy persistence: Depot, Inbox, and StoreInbox are loaded lazily on first access.
	player->setDepotLoaded(false);
	player->setInboxLoaded(false);
	player->setStoreInboxLoaded(false);
	player->clearInventoryDirty();
	player->clearStorageDirty();

	// load storage map
	if (const auto& storageRes = db.storeQuery(
	        std::format("SELECT `key`, `value` FROM `player_storage` WHERE `player_id` = {:d}", player->getGUID()))) {
		do {
			player->setStorageValue(storageRes->getNumber<uint32_t>("key"), storageRes->getNumber<int32_t>("value"),
			                        true);
		} while (storageRes->next());
	}

	// load vip list
	if (const auto& vipRes = db.storeQuery(
	        std::format("SELECT `player_id` FROM `account_viplist` WHERE `account_id` = {:d}", player->getAccount()))) {
		do {
			player->addVIPInternal(vipRes->getNumber<uint32_t>("player_id"));
		} while (vipRes->next());
	}

	player->updateBaseSpeed();
	player->updateInventoryWeight();
	player->updateItemsLight(true);
	return true;
}

bool IOLoginData::saveItems(const std::shared_ptr<const Player>& player, const ItemBlockList& itemList,
                            DBInsert& query_insert, PropWriteStream& propWriteStream)
{
	using ContainerBlock = std::pair<std::shared_ptr<const Container>, int32_t>;
	std::vector<ContainerBlock> containers;
	containers.reserve(32);

	int32_t runningId = 100;
	const auto& openContainers = player->getOpenContainers();

	Database& db = Database::getInstance();
	for (auto&& [pid, item] : itemList | std::views::as_const) {
		++runningId;

		if (const auto& container = item->asContainer()) {
			if (container->getIntAttr(ITEM_ATTRIBUTE_OPENCONTAINER)) {
				container->setIntAttr(ITEM_ATTRIBUTE_OPENCONTAINER, 0);
			}

			if (!openContainers.empty()) {
				for (auto&& [cid, openContainer] : openContainers | std::views::as_const) {
					const auto& opcontainer = openContainer.container;

					if (opcontainer == container) {
						container->setIntAttr(ITEM_ATTRIBUTE_OPENCONTAINER, static_cast<int64_t>(cid) + 1);
						break;
					}
				}
			}

			containers.emplace_back(container, runningId);
		}

		propWriteStream.clear();
		item->serializeAttr(propWriteStream);

		if (!query_insert.addRow(std::format("{:d}, {:d}, {:d}, {:d}, {:d}, {:s}", player->getGUID(), pid, runningId,
		                                     item->getID(), item->getSubType(),
		                                     db.escapeString(propWriteStream.getStream())))) {
			return false;
		}
	}

	for (size_t i = 0; i < containers.size(); ++i) {
		const auto [container, parentId] = containers[i];

		for (const auto& item : container->getItemList()) {
			++runningId;

			if (const auto& subContainer = item->asContainer()) {
				containers.emplace_back(subContainer, runningId);

				if (subContainer->getIntAttr(ITEM_ATTRIBUTE_OPENCONTAINER)) {
					subContainer->setIntAttr(ITEM_ATTRIBUTE_OPENCONTAINER, 0);
				}

				if (!openContainers.empty()) {
					for (auto&& [cid, openContainer] : openContainers | std::views::as_const) {
						const auto& opcontainer = openContainer.container;

						if (opcontainer == subContainer) {
							subContainer->setIntAttr(ITEM_ATTRIBUTE_OPENCONTAINER, cid + 1);
							break;
						}
					}
				}
			}

			propWriteStream.clear();
			item->serializeAttr(propWriteStream);

			if (!query_insert.addRow(std::format("{:d}, {:d}, {:d}, {:d}, {:d}, {:s}", player->getGUID(), parentId,
			                                     runningId, item->getID(), item->getSubType(),
			                                     db.escapeString(propWriteStream.getStream())))) {
				return false;
			}
		}
	}
	return query_insert.execute();
}

bool IOLoginData::savePlayer(const std::shared_ptr<Player>& player)
{
	if (player->isDead()) {
		player->changeHealth(1);
	}

	Database& db = Database::getInstance();

	const auto& result =
	    db.storeQuery(std::format("SELECT `save` FROM `players` WHERE `id` = {:d}", player->getGUID()));
	if (!result) {
		return false;
	}

	if (result->getNumber<uint16_t>("save") == 0) {
		return db.executeQuery(
		    std::format("UPDATE `players` SET `lastlogin` = {:%Q}, `lastip` = INET6_ATON('{:s}') WHERE `id` = {:d}",
		                duration_cast<std::chrono::seconds>(player->lastLoginSaved.time_since_epoch()),
		                player->lastIP.to_string(), player->getGUID()));
	}

	// serialize conditions
	PropWriteStream propWriteStream;
	for (const auto& condition : player->conditions) {
		if (condition->isPersistent()) {
			condition->serialize(propWriteStream);
			propWriteStream.write<uint8_t>(CONDITIONATTR_END);
		}
	}

	// First, an UPDATE query to write the player itself
	std::ostringstream query;
	query << "UPDATE `players` SET ";
	query << "`level` = " << player->level << ',';
	query << "`group_id` = " << player->group->id << ',';
	query << "`vocation` = " << player->getVocationId() << ',';
	query << "`health` = " << player->health << ',';
	query << "`healthmax` = " << player->healthMax << ',';
	query << "`experience` = " << player->experience << ',';
	query << "`lookbody` = " << static_cast<uint32_t>(player->defaultOutfit.lookBody) << ',';
	query << "`lookfeet` = " << static_cast<uint32_t>(player->defaultOutfit.lookFeet) << ',';
	query << "`lookhead` = " << static_cast<uint32_t>(player->defaultOutfit.lookHead) << ',';
	query << "`looklegs` = " << static_cast<uint32_t>(player->defaultOutfit.lookLegs) << ',';
	query << "`looktype` = " << player->defaultOutfit.lookType << ',';
	query << "`lookaddons` = " << static_cast<uint32_t>(player->defaultOutfit.lookAddons) << ',';
	query << "`lookmount` = " << player->defaultOutfit.lookMount << ',';
	query << "`lookmounthead` = " << static_cast<uint32_t>(player->defaultOutfit.lookMountHead) << ',';
	query << "`lookmountbody` = " << static_cast<uint32_t>(player->defaultOutfit.lookMountBody) << ',';
	query << "`lookmountlegs` = " << static_cast<uint32_t>(player->defaultOutfit.lookMountLegs) << ',';
	query << "`lookmountfeet` = " << static_cast<uint32_t>(player->defaultOutfit.lookMountFeet) << ',';
	query << "`maglevel` = " << player->magLevel << ',';
	query << "`mana` = " << player->mana << ',';
	query << "`manamax` = " << player->manaMax << ',';
	query << "`manaspent` = " << player->manaSpent << ',';
	query << "`soul` = " << static_cast<uint16_t>(player->soul) << ',';
	query << "`town_id` = " << player->town->id << ',';

	const Position& loginPosition = player->getLoginPosition();
	query << "`posx` = " << loginPosition.getX() << ',';
	query << "`posy` = " << loginPosition.getY() << ',';
	query << "`posz` = " << loginPosition.getZ() << ',';

	query << "`cap` = " << (player->capacity / 100) << ',';
	query << "`sex` = " << static_cast<uint16_t>(player->sex) << ',';

	if (player->lastLoginSaved != std::chrono::system_clock::time_point{}) {
		query << "`lastlogin` = "
		      << duration_cast<std::chrono::seconds>(player->lastLoginSaved.time_since_epoch()).count() << ',';
	}

	if (!player->lastIP.is_unspecified()) {
		query << "`lastip` = INET6_ATON('" << player->lastIP.to_string() << "'),";
	}

	query << "`conditions` = " << db.escapeString(propWriteStream.getStream()) << ',';

	if (g_game.getWorldType() != WORLD_TYPE_PVP_ENFORCED) {
		auto skullTime = std::chrono::seconds::zero();

		if (player->skullTicks > std::chrono::seconds::zero()) {
			skullTime = duration_cast<std::chrono::seconds>(std::chrono::system_clock::now().time_since_epoch() +
			                                                player->skullTicks);
		}
		query << "`skulltime` = " << skullTime.count() << ',';

		Skulls_t skull = SKULL_NONE;
		if (player->getSkull() == SKULL_RED) {
			skull = SKULL_RED;
		} else if (player->getSkull() == SKULL_BLACK) {
			skull = SKULL_BLACK;
		}
		query << "`skull` = " << static_cast<int64_t>(skull) << ',';
	}

	query << "`lastlogout` = "
	      << duration_cast<std::chrono::seconds>(player->getLastLogout().time_since_epoch()).count() << ',';
	query << "`balance` = " << player->bankBalance << ',';
	query << "`offlinetraining_time` = "
	      << duration_cast<std::chrono::seconds>(player->getOfflineTrainingTime()).count() << ',';
	query << "`offlinetraining_skill` = " << player->getOfflineTrainingSkill() << ',';
	query << "`stamina` = " << player->getStaminaMinutes() << ',';

	query << "`skill_fist` = " << player->skills[SKILL_FIST].level << ',';
	query << "`skill_fist_tries` = " << player->skills[SKILL_FIST].tries << ',';
	query << "`skill_club` = " << player->skills[SKILL_CLUB].level << ',';
	query << "`skill_club_tries` = " << player->skills[SKILL_CLUB].tries << ',';
	query << "`skill_sword` = " << player->skills[SKILL_SWORD].level << ',';
	query << "`skill_sword_tries` = " << player->skills[SKILL_SWORD].tries << ',';
	query << "`skill_axe` = " << player->skills[SKILL_AXE].level << ',';
	query << "`skill_axe_tries` = " << player->skills[SKILL_AXE].tries << ',';
	query << "`skill_dist` = " << player->skills[SKILL_DISTANCE].level << ',';
	query << "`skill_dist_tries` = " << player->skills[SKILL_DISTANCE].tries << ',';
	query << "`skill_shielding` = " << player->skills[SKILL_SHIELD].level << ',';
	query << "`skill_shielding_tries` = " << player->skills[SKILL_SHIELD].tries << ',';
	query << "`skill_fishing` = " << player->skills[SKILL_FISHING].level << ',';
	query << "`skill_fishing_tries` = " << player->skills[SKILL_FISHING].tries << ',';
	query << "`direction` = " << static_cast<uint16_t>(player->getDirection()) << ',';

	if (!player->isOffline()) {
		query << "`onlinetime` = `onlinetime` + "
		      << duration_cast<std::chrono::seconds>(std::chrono::system_clock::now() - player->lastLoginSaved).count()
		      << ',';
	}
	query << "`blessings` = " << player->blessings.to_ulong();
	query << " WHERE `id` = " << player->getGUID();

	DBTransaction transaction;
	if (!transaction.begin()) {
		return false;
	}

	if (!db.executeQuery(query.str())) {
		return false;
	}

	// learned spells
	if (!db.executeQuery(std::format("DELETE FROM `player_spells` WHERE `player_id` = {:d}", player->getGUID()))) {
		return false;
	}

	DBInsert spellsQuery("INSERT INTO `player_spells` (`player_id`, `name`) VALUES ");
	for (const std::string& spellName : player->learnedInstantSpellList) {
		if (!spellsQuery.addRow(std::format("{:d}, {:s}", player->getGUID(), db.escapeString(spellName)))) {
			return false;
		}
	}

	if (!spellsQuery.execute()) {
		return false;
	}

	// item saving
	if (!db.executeQuery(std::format("DELETE FROM `player_items` WHERE `player_id` = {:d}", player->getGUID()))) {
		return false;
	}

	DBInsert itemsQuery(
	    "INSERT INTO `player_items` (`player_id`, `pid`, `sid`, `itemtype`, `count`, `attributes`) VALUES ");

	ItemBlockList itemList;
	for (int32_t slotId = CONST_SLOT_FIRST; slotId <= CONST_SLOT_LAST; ++slotId) {
		if (const auto& item = player->inventory[slotId]) {
			itemList.emplace_back(slotId, item);
		}
	}

	if (!saveItems(player, itemList, itemsQuery, propWriteStream)) {
		return false;
	}

	// save depot items (Layer 1: only if lazily loaded and modified)
	bool savedDepot = false;
	bool savedInbox = false;
	bool savedStoreInbox = false;
	if (player->isDepotLoaded()) {
		bool anyDepotDirty = false;
		for (auto&& [depotId, depotChest] : player->getDepotChests()) {
			if (depotChest->isDirty()) {
				anyDepotDirty = true;
				break;
			}
		}
		if (anyDepotDirty) {
			if (!db.executeQuery(std::format("DELETE FROM `player_depotitems` WHERE `player_id` = {:d}", player->getGUID()))) {
				return false;
			}

			DBInsert depotQuery(
			    "INSERT INTO `player_depotitems` (`player_id`, `pid`, `sid`, `itemtype`, `count`, `attributes`) VALUES ");
			itemList.clear();

			for (auto&& [depotId, depotChest] : player->getDepotChests()) {
				for (const auto& item : depotChest->getItemList()) {
					itemList.emplace_back(depotId, item);
				}
			}

			if (!saveItems(player, itemList, depotQuery, propWriteStream)) {
				return false;
			}
			savedDepot = true;
		}
	}

	// save inbox items (Layer 1: only if lazily loaded and modified)
	if (player->isInboxLoaded() && player->getInbox()->isDirty()) {
		if (!db.executeQuery(std::format("DELETE FROM `player_inboxitems` WHERE `player_id` = {:d}", player->getGUID()))) {
			return false;
		}

		DBInsert inboxQuery(
		    "INSERT INTO `player_inboxitems` (`player_id`, `pid`, `sid`, `itemtype`, `count`, `attributes`) VALUES ");
		itemList.clear();

		for (const auto& item : player->getInbox()->getItemList()) {
			itemList.emplace_back(0, item);
		}

		if (!saveItems(player, itemList, inboxQuery, propWriteStream)) {
			return false;
		}
		savedInbox = true;
	}

	// save store inbox items (Layer 1: only if lazily loaded and modified)
	if (player->isStoreInboxLoaded() && player->getStoreInbox()->isDirty()) {
		if (!db.executeQuery(
		        std::format("DELETE FROM `player_storeinboxitems` WHERE `player_id` = {:d}", player->getGUID()))) {
			return false;
		}

		DBInsert storeInboxQuery(
		    "INSERT INTO `player_storeinboxitems` (`player_id`, `pid`, `sid`, `itemtype`, `count`, `attributes`) VALUES ");
		itemList.clear();

		for (const auto& item : player->getStoreInbox()->getItemList()) {
			itemList.emplace_back(0, item);
		}

		if (!saveItems(player, itemList, storeInboxQuery, propWriteStream)) {
			return false;
		}
		savedStoreInbox = true;
	}

	if (!db.executeQuery(std::format("DELETE FROM `player_storage` WHERE `player_id` = {:d}", player->getGUID()))) {
		return false;
	}

	DBInsert storageQuery("INSERT INTO `player_storage` (`player_id`, `key`, `value`) VALUES ");

	for (const auto& [key, value] : player->getStorageMap()) {
		if (!storageQuery.addRow(std::format("{:d}, {:d}, {:d}", player->getGUID(), key, value))) {
			return false;
		}
	}

	if (!storageQuery.execute()) {
		return false;
	}

	// End the transaction — only clear dirty flags after commit succeeds.
	if (!transaction.commit()) {
		return false;
	}
	if (savedDepot) {
		for (auto&& [depotId, depotChest] : player->getDepotChests()) {
			depotChest->clearDirty();
		}
		// Synchronous save writes legacy sequential SIDs; keep migration flag set so
		// the next async per-depot save migrates atomically before selective range deletes.
		player->setDepotNeedsFullMigration(true);
	}
	if (savedInbox) {
		player->getInbox()->clearDirty();
	}
	if (savedStoreInbox) {
		player->getStoreInbox()->clearDirty();
	}
	return true;
}

void IOLoginData::loadDepotItems(const std::shared_ptr<Player>& player)
{
	if (!player || player->isDepotLoaded()) {
		return;
	}
	player->setDepotLoaded(true);
	if (g_savingPlayers.contains(player->getGUID())) {
		g_databaseTasks.flush();
	}
	Database& db = Database::getInstance();
	ItemMap itemMap;
	bool hasLegacySids = false;
	if (const auto& depotItemsRes = db.storeQuery(std::format(
	        "SELECT `pid`, `sid`, `itemtype`, `count`, `attributes` FROM `player_depotitems` WHERE `player_id` = {:d} ORDER BY `sid` DESC",
	        player->getGUID()))) {
		loadItems(itemMap, depotItemsRes);
		for (const auto& [sid, entry] : itemMap) {
			if (sid < 1000000) {
				hasLegacySids = true;
				break;
			}
		}
		for (auto&& [item, pid] : itemMap | std::views::reverse | std::views::values | std::views::as_const) {
			if (pid < 100) {
				if (const auto& depotChest = player->getDepotChest(pid, true)) {
					depotChest->internalAddThing(item);
				}
			} else {
				auto it2 = itemMap.find(pid);
				if (it2 == itemMap.end()) {
					continue;
				}
				if (const auto& container = it2->second.first->asContainer()) {
					container->internalAddThing(item);
				}
			}
		}
	}
	player->setDepotNeedsFullMigration(hasLegacySids);
	for (auto&& [depotId, depotChest] : player->getDepotChests()) {
		depotChest->clearDirty();
	}
}

void IOLoginData::loadInboxItems(const std::shared_ptr<Player>& player)
{
	if (!player || player->isInboxLoaded()) {
		return;
	}
	player->setInboxLoaded(true);
	if (g_savingPlayers.contains(player->getGUID())) {
		g_databaseTasks.flush();
	}
	Database& db = Database::getInstance();
	ItemMap itemMap;
	if (const auto& inboxItemsRes = db.storeQuery(std::format(
	        "SELECT `pid`, `sid`, `itemtype`, `count`, `attributes` FROM `player_inboxitems` WHERE `player_id` = {:d} ORDER BY `sid` DESC",
	        player->getGUID()))) {
		loadItems(itemMap, inboxItemsRes);
		for (auto&& [item, pid] : itemMap | std::views::reverse | std::views::values | std::views::as_const) {
			if (pid < 100) {
				player->getInbox()->internalAddThing(item);
			} else {
				auto it2 = itemMap.find(pid);
				if (it2 == itemMap.end()) {
					continue;
				}
				if (const auto& container = it2->second.first->asContainer()) {
					container->internalAddThing(item);
				}
			}
		}
	}
	player->getInbox()->clearDirty();
}

void IOLoginData::loadStoreInboxItems(const std::shared_ptr<Player>& player)
{
	if (!player || player->isStoreInboxLoaded()) {
		return;
	}
	player->setStoreInboxLoaded(true);
	if (g_savingPlayers.contains(player->getGUID())) {
		g_databaseTasks.flush();
	}
	Database& db = Database::getInstance();
	ItemMap itemMap;
	if (const auto& storeInboxItemsRes = db.storeQuery(std::format(
	        "SELECT `pid`, `sid`, `itemtype`, `count`, `attributes` FROM `player_storeinboxitems` WHERE `player_id` = {:d} ORDER BY `sid` DESC",
	        player->getGUID()))) {
		loadItems(itemMap, storeInboxItemsRes);
		for (auto&& [item, pid] : itemMap | std::views::reverse | std::views::values | std::views::as_const) {
			if (pid < 100) {
				player->getStoreInbox()->internalAddThing(item);
			} else {
				auto it2 = itemMap.find(pid);
				if (it2 == itemMap.end()) {
					continue;
				}
				if (const auto& container = it2->second.first->asContainer()) {
					container->internalAddThing(item);
				}
			}
		}
	}
	player->getStoreInbox()->clearDirty();
}

bool IOLoginData::savePlayerAsync(const std::shared_ptr<Player>& player)
{
	if (!player) {
		return false;
	}
	if (player->isDead()) {
		player->changeHealth(1);
	}
	const uint32_t guid = player->getGUID();
	Database& db = Database::getInstance();

	PropWriteStream propWriteStream;
	for (const auto& condition : player->conditions) {
		if (condition->isPersistent()) {
			condition->serialize(propWriteStream);
			propWriteStream.write<uint8_t>(CONDITIONATTR_END);
		}
	}

	std::ostringstream query;
	query << "UPDATE `players` SET ";
	query << "`level` = " << player->level << ',';
	query << "`group_id` = " << player->group->id << ',';
	query << "`vocation` = " << player->getVocationId() << ',';
	query << "`health` = " << player->health << ',';
	query << "`healthmax` = " << player->healthMax << ',';
	query << "`experience` = " << player->experience << ',';
	query << "`lookbody` = " << static_cast<uint32_t>(player->defaultOutfit.lookBody) << ',';
	query << "`lookfeet` = " << static_cast<uint32_t>(player->defaultOutfit.lookFeet) << ',';
	query << "`lookhead` = " << static_cast<uint32_t>(player->defaultOutfit.lookHead) << ',';
	query << "`looklegs` = " << static_cast<uint32_t>(player->defaultOutfit.lookLegs) << ',';
	query << "`looktype` = " << player->defaultOutfit.lookType << ',';
	query << "`lookaddons` = " << static_cast<uint32_t>(player->defaultOutfit.lookAddons) << ',';
	query << "`lookmount` = " << player->defaultOutfit.lookMount << ',';
	query << "`lookmounthead` = " << static_cast<uint32_t>(player->defaultOutfit.lookMountHead) << ',';
	query << "`lookmountbody` = " << static_cast<uint32_t>(player->defaultOutfit.lookMountBody) << ',';
	query << "`lookmountlegs` = " << static_cast<uint32_t>(player->defaultOutfit.lookMountLegs) << ',';
	query << "`lookmountfeet` = " << static_cast<uint32_t>(player->defaultOutfit.lookMountFeet) << ',';
	query << "`maglevel` = " << player->magLevel << ',';
	query << "`mana` = " << player->mana << ',';
	query << "`manamax` = " << player->manaMax << ',';
	query << "`manaspent` = " << player->manaSpent << ',';
	query << "`soul` = " << static_cast<uint16_t>(player->soul) << ',';
	query << "`town_id` = " << player->town->id << ',';

	const Position& loginPosition = player->getLoginPosition();
	query << "`posx` = " << loginPosition.getX() << ',';
	query << "`posy` = " << loginPosition.getY() << ',';
	query << "`posz` = " << loginPosition.getZ() << ',';
	query << "`cap` = " << (player->capacity / 100) << ',';
	query << "`sex` = " << static_cast<uint16_t>(player->sex) << ',';
	if (player->lastLoginSaved != std::chrono::system_clock::time_point{}) {
		query << "`lastlogin` = "
		      << duration_cast<std::chrono::seconds>(player->lastLoginSaved.time_since_epoch()).count() << ',';
	}
	if (!player->lastIP.is_unspecified()) {
		query << "`lastip` = INET6_ATON('" << player->lastIP.to_string() << "'),";
	}
	query << "`conditions` = " << db.escapeString(propWriteStream.getStream()) << ',';
	if (g_game.getWorldType() != WORLD_TYPE_PVP_ENFORCED) {
		auto skullTime = std::chrono::seconds::zero();
		if (player->skullTicks > std::chrono::seconds::zero()) {
			skullTime = duration_cast<std::chrono::seconds>(std::chrono::system_clock::now().time_since_epoch() +
			                                                player->skullTicks);
		}
		query << "`skulltime` = " << skullTime.count() << ',';
		Skulls_t skull = SKULL_NONE;
		if (player->getSkull() == SKULL_RED) skull = SKULL_RED;
		else if (player->getSkull() == SKULL_BLACK) skull = SKULL_BLACK;
		query << "`skull` = " << static_cast<int64_t>(skull) << ',';
	}
	query << "`lastlogout` = "
	      << duration_cast<std::chrono::seconds>(player->getLastLogout().time_since_epoch()).count() << ',';
	query << "`balance` = " << player->bankBalance << ',';
	query << "`offlinetraining_time` = "
	      << duration_cast<std::chrono::seconds>(player->getOfflineTrainingTime()).count() << ',';
	query << "`offlinetraining_skill` = " << player->getOfflineTrainingSkill() << ',';
	query << "`stamina` = " << player->getStaminaMinutes() << ',';
	query << "`skill_fist` = " << player->skills[SKILL_FIST].level << ',';
	query << "`skill_fist_tries` = " << player->skills[SKILL_FIST].tries << ',';
	query << "`skill_club` = " << player->skills[SKILL_CLUB].level << ',';
	query << "`skill_club_tries` = " << player->skills[SKILL_CLUB].tries << ',';
	query << "`skill_sword` = " << player->skills[SKILL_SWORD].level << ',';
	query << "`skill_sword_tries` = " << player->skills[SKILL_SWORD].tries << ',';
	query << "`skill_axe` = " << player->skills[SKILL_AXE].level << ',';
	query << "`skill_axe_tries` = " << player->skills[SKILL_AXE].tries << ',';
	query << "`skill_dist` = " << player->skills[SKILL_DISTANCE].level << ',';
	query << "`skill_dist_tries` = " << player->skills[SKILL_DISTANCE].tries << ',';
	query << "`skill_shielding` = " << player->skills[SKILL_SHIELD].level << ',';
	query << "`skill_shielding_tries` = " << player->skills[SKILL_SHIELD].tries << ',';
	query << "`skill_fishing` = " << player->skills[SKILL_FISHING].level << ',';
	query << "`skill_fishing_tries` = " << player->skills[SKILL_FISHING].tries << ',';
	query << "`direction` = " << static_cast<uint16_t>(player->getDirection()) << ',';
	if (!player->isOffline()) {
		query << "`onlinetime` = `onlinetime` + "
		      << duration_cast<std::chrono::seconds>(std::chrono::system_clock::now() - player->lastLoginSaved).count()
		      << ',';
	}
	query << "`blessings` = " << player->blessings.to_ulong();
	query << " WHERE `id` = " << guid << " AND `save` = 1";

	// Build immutable SQL snapshot (zero live Item/Player pointers leave Dispatcher)
	auto queriesPtr = std::make_shared<std::vector<std::string>>();
	auto& queries = *queriesPtr;
	queries.reserve(16);

	// Preserve stock `save = 0` behavior: only update lastlogin and lastip, skip all other writes.
	if (!player->isSaveEnabled()) {
		queries.push_back(std::format(
		    "UPDATE `players` SET `lastlogin` = {:%Q}, `lastip` = INET6_ATON('{:s}') WHERE `id` = {:d}",
		    duration_cast<std::chrono::seconds>(player->lastLoginSaved.time_since_epoch()),
		    player->lastIP.to_string(), guid));
	} else {
		queries.push_back(query.str());

		queries.push_back(std::format("DELETE FROM `player_spells` WHERE `player_id` = {:d}", guid));
		if (!player->learnedInstantSpellList.empty()) {
			std::string sp = "INSERT INTO `player_spells` (`player_id`, `name`) VALUES ";
			bool first = true;
			for (const std::string& spellName : player->learnedInstantSpellList) {
				if (!first) sp.push_back(',');
				first = false;
				sp.append(std::format("({:d}, {:s})", guid, db.escapeString(spellName)));
			}
			queries.push_back(std::move(sp));
		}

		// Equipped inventory (always serialized asynchronously so attribute-only edits on
		// equipped items such as parchment text/writer/date are never lost).
		ItemBlockList itemList;
		queries.push_back(std::format("DELETE FROM `player_items` WHERE `player_id` = {:d}", guid));
		for (int32_t slotId = CONST_SLOT_FIRST; slotId <= CONST_SLOT_LAST; ++slotId) {
			if (const auto& item = player->inventory[slotId]) {
				itemList.emplace_back(slotId, item);
			}
		}
		appendItemInserts(
		    player, itemList,
		    "INSERT INTO `player_items` (`player_id`, `pid`, `sid`, `itemtype`, `count`, `attributes`) VALUES ",
		    propWriteStream, queries);
		player->clearInventoryDirty();

		// Depot (granular per-depotId dirty save using disjoint SID ranges [(depotId+1)*1M .. (depotId+2)*1M),
		// strictly above the loader's reserved root namespace < 100. If legacy SIDs < 1M were loaded, migrate
		// all depots atomically on the first dirty save before using selective per-depot range deletes.)
		if (player->isDepotLoaded()) {
			bool anyDepotDirty = false;
			for (auto&& [depotId, depotChest] : player->getDepotChests()) {
				if (depotChest->isDirty()) {
					anyDepotDirty = true;
					break;
				}
			}
			if (anyDepotDirty) {
				if (player->needsDepotMigration()) {
					queries.push_back(std::format("DELETE FROM `player_depotitems` WHERE `player_id` = {:d}", guid));
					for (auto&& [depotId, depotChest] : player->getDepotChests()) {
						const int32_t sidStart = (static_cast<int32_t>(depotId) + 1) * 1000000;
						itemList.clear();
						for (const auto& item : depotChest->getItemList()) {
							itemList.emplace_back(depotId, item);
						}
						depotChest->clearDirty();
						appendItemInserts(
						    player, itemList,
						    "INSERT INTO `player_depotitems` (`player_id`, `pid`, `sid`, `itemtype`, `count`, `attributes`) VALUES ",
						    propWriteStream, queries, sidStart);
					}
					player->setDepotNeedsFullMigration(false);
				} else {
					for (auto&& [depotId, depotChest] : player->getDepotChests()) {
						if (!depotChest->isDirty()) {
							continue;
						}
						const int32_t sidStart = (static_cast<int32_t>(depotId) + 1) * 1000000;
						const int32_t sidEnd = sidStart + 1000000;
						queries.push_back(std::format(
						    "DELETE FROM `player_depotitems` WHERE `player_id` = {:d} AND `sid` >= {:d} AND `sid` < {:d}",
						    guid, sidStart, sidEnd));
						itemList.clear();
						for (const auto& item : depotChest->getItemList()) {
							itemList.emplace_back(depotId, item);
						}
						depotChest->clearDirty();
						appendItemInserts(
						    player, itemList,
						    "INSERT INTO `player_depotitems` (`player_id`, `pid`, `sid`, `itemtype`, `count`, `attributes`) VALUES ",
						    propWriteStream, queries, sidStart);
					}
				}
			}
		}

		// Inbox (Layer 1: only if loaded & dirty)
		if (player->isInboxLoaded() && player->getInbox()->isDirty()) {
			queries.push_back(std::format("DELETE FROM `player_inboxitems` WHERE `player_id` = {:d}", guid));
			itemList.clear();
			for (const auto& item : player->getInbox()->getItemList()) {
				itemList.emplace_back(0, item);
			}
			player->getInbox()->clearDirty();
			appendItemInserts(
			    player, itemList,
			    "INSERT INTO `player_inboxitems` (`player_id`, `pid`, `sid`, `itemtype`, `count`, `attributes`) VALUES ",
			    propWriteStream, queries);
		}

		// StoreInbox (Layer 1: only if loaded & dirty)
		if (player->isStoreInboxLoaded() && player->getStoreInbox()->isDirty()) {
			queries.push_back(std::format("DELETE FROM `player_storeinboxitems` WHERE `player_id` = {:d}", guid));
			itemList.clear();
			for (const auto& item : player->getStoreInbox()->getItemList()) {
				itemList.emplace_back(0, item);
			}
			player->getStoreInbox()->clearDirty();
			appendItemInserts(
			    player, itemList,
			    "INSERT INTO `player_storeinboxitems` (`player_id`, `pid`, `sid`, `itemtype`, `count`, `attributes`) VALUES ",
			    propWriteStream, queries);
		}

		// Storage map (Item 2: delta DELETE + UPSERT only for changed/deleted keys)
		const auto& delKeys = player->getDeletedStorageKeys();
		if (!delKeys.empty()) {
			std::string delQ = std::format("DELETE FROM `player_storage` WHERE `player_id` = {:d} AND `key` IN (", guid);
			bool first = true;
			for (uint32_t k : delKeys) {
				if (!first) delQ.push_back(',');
				first = false;
				delQ.append(std::to_string(k));
			}
			delQ.push_back(')');
			queries.push_back(std::move(delQ));
		}
		const auto& dirtyKeys = player->getDirtyStorageKeys();
		if (!dirtyKeys.empty()) {
			const auto& smap = player->getStorageMap();
			std::string st;
			const std::string hdr = "INSERT INTO `player_storage` (`player_id`, `key`, `value`) VALUES ";
			for (uint32_t k : dirtyKeys) {
				auto it = smap.find(k);
				if (it == smap.end()) continue;
				const auto row = std::format("({:d}, {:d}, {:d})", guid, k, it->second);
				if (st.empty()) {
					st = hdr + row;
				} else if (st.size() + row.size() + 64 > 512 * 1024) {
					st.append(" ON DUPLICATE KEY UPDATE `value` = VALUES(`value`)");
					queries.push_back(std::move(st));
					st = hdr + row;
				} else {
					st.push_back(',');
					st.append(row);
				}
			}
			if (!st.empty()) {
				st.append(" ON DUPLICATE KEY UPDATE `value` = VALUES(`value`)");
				queries.push_back(std::move(st));
			}
		}
		player->clearStorageDirty();
	}

	// Register per-player_id anti-dupe barrier before dispatching to DatabaseTasks.
	// Retry up to 3 times while holding the barrier if the transaction fails transiently.
	g_savingPlayers.insert(guid);
	auto finishBarrier = [guid]() {
		g_savingPlayers.erase(guid);
		auto it = g_saveWaiters.find(guid);
		if (it != g_saveWaiters.end()) {
			auto waiters = std::move(it->second);
			g_saveWaiters.erase(it);
			for (auto& cb : waiters) {
				if (cb) cb();
			}
		}
	};
	auto dispatchSave = std::make_shared<std::function<bool(int)>>();
	*dispatchSave = [guid, queriesPtr, dispatchSave, finishBarrier](int attempt) -> bool {
		return g_databaseTasks.addTransactionTask(*queriesPtr, [guid, queriesPtr, dispatchSave, finishBarrier, attempt](bool ok) {
			if (!ok && attempt < 3) {
				std::cout << "[Warning - IOLoginData::savePlayerAsync] Retrying save for player " << guid
				          << " (attempt " << (attempt + 1) << "/3)." << std::endl;
				if ((*dispatchSave)(attempt + 1)) {
					return;
				}
			}
			if (!ok) {
				std::cout << "[Error - IOLoginData::savePlayerAsync] Failed to save player " << guid
				          << " after 3 attempts." << std::endl;
			}
			finishBarrier();
		});
	};
	if (!(*dispatchSave)(1)) {
		// DatabaseTasks is not running; clear the barrier and let the caller fall back to synchronous savePlayer().
		finishBarrier();
		return false;
	}
	return true;
}

std::string IOLoginData::getNameByGuid(uint32_t guid)
{
	const auto& result =
	    Database::getInstance().storeQuery(std::format("SELECT `name` FROM `players` WHERE `id` = {:d}", guid));
	if (!result) {
		return {};
	}

	auto name = result->getString("name");
	return {name.data(), name.size()};
}

uint32_t IOLoginData::getGuidByName(const std::string& name)
{
	Database& db = Database::getInstance();

	const auto& result =
	    db.storeQuery(std::format("SELECT `id` FROM `players` WHERE `name` = {:s}", db.escapeString(name)));
	if (!result) {
		return 0;
	}
	return result->getNumber<uint32_t>("id");
}

bool IOLoginData::getGuidByNameEx(uint32_t& guid, bool& specialVip, std::string& name)
{
	Database& db = Database::getInstance();

	const auto& result = db.storeQuery(std::format(
	    "SELECT `name`, `id`, `group_id`, `account_id` FROM `players` WHERE `name` = {:s}", db.escapeString(name)));
	if (!result) {
		return false;
	}

	name = result->getString("name");
	guid = result->getNumber<uint32_t>("id");
	Group* group = g_game.groups.getGroup(result->getNumber<uint16_t>("group_id"));

	uint64_t flags;
	if (group) {
		flags = group->flags;
	} else {
		flags = 0;
	}

	specialVip = (flags & PlayerFlag_SpecialVIP) != 0;
	return true;
}

bool IOLoginData::formatPlayerName(std::string& name)
{
	Database& db = Database::getInstance();

	const auto& result =
	    db.storeQuery(std::format("SELECT `name` FROM `players` WHERE `name` = {:s}", db.escapeString(name)));
	if (!result) {
		return false;
	}

	name = result->getString("name");
	return true;
}

void IOLoginData::loadItems(ItemMap& itemMap, std::shared_ptr<DBResult> result)
{
	do {
		uint32_t sid = result->getNumber<uint32_t>("sid");
		uint32_t pid = result->getNumber<uint32_t>("pid");
		uint16_t type = result->getNumber<uint16_t>("itemtype");
		uint16_t count = result->getNumber<uint16_t>("count");

		auto attr = result->getString("attributes");

		if (const auto& item = Item::CreateItem(type, count)) {
			auto first = attr.data();
			item->unserializeAttr(first, first + attr.size());
			itemMap[sid] = std::make_pair(item, pid);
		}
	} while (result->next());
}

void IOLoginData::increaseBankBalance(uint32_t guid, uint64_t bankBalance)
{
	Database::getInstance().executeQuery(
	    std::format("UPDATE `players` SET `balance` = `balance` + {:d} WHERE `id` = {:d}", bankBalance, guid));
}

bool IOLoginData::hasBiddedOnHouse(uint32_t guid)
{
	Database& db = Database::getInstance();
	return db.storeQuery(std::format("SELECT `id` FROM `houses` WHERE `highest_bidder` = {:d} LIMIT 1", guid)).get();
}

std::vector<VIPEntry> IOLoginData::getVIPEntries(uint32_t accountId)
{
	std::vector<VIPEntry> entries;

	if (const auto& result = Database::getInstance().storeQuery(std::format(
	        "SELECT `player_id`, (SELECT `name` FROM `players` WHERE `id` = `player_id`) AS `name`, `description`, `icon`, `notify` FROM `account_viplist` WHERE `account_id` = {:d}",
	        accountId))) {
		do {
			entries.emplace_back(result->getNumber<uint32_t>("player_id"), result->getString("name"),
			                     result->getString("description"), result->getNumber<uint32_t>("icon"),
			                     result->getNumber<uint16_t>("notify") != 0);
		} while (result->next());
	}
	return entries;
}

void IOLoginData::addVIPEntry(uint32_t accountId, uint32_t guid, const std::string& description, uint32_t icon,
                              bool notify)
{
	Database& db = Database::getInstance();
	db.executeQuery(std::format(
	    "INSERT INTO `account_viplist` (`account_id`, `player_id`, `description`, `icon`, `notify`) VALUES ({:d}, {:d}, {:s}, {:d}, {:d})",
	    accountId, guid, db.escapeString(description), icon, notify));
}

void IOLoginData::editVIPEntry(uint32_t accountId, uint32_t guid, const std::string& description, uint32_t icon,
                               bool notify)
{
	Database& db = Database::getInstance();
	db.executeQuery(std::format(
	    "UPDATE `account_viplist` SET `description` = {:s}, `icon` = {:d}, `notify` = {:d} WHERE `account_id` = {:d} AND `player_id` = {:d}",
	    db.escapeString(description), icon, notify, accountId, guid));
}

void IOLoginData::removeVIPEntry(uint32_t accountId, uint32_t guid)
{
	Database::getInstance().executeQuery(
	    std::format("DELETE FROM `account_viplist` WHERE `account_id` = {:d} AND `player_id` = {:d}", accountId, guid));
}

void IOLoginData::updatePremiumTime(uint32_t accountId, std::chrono::system_clock::time_point endTime)
{
	Database::getInstance().executeQuery(
	    std::format("UPDATE `accounts` SET `premium_ends_at` = {:%Q} WHERE `id` = {:d}",
	                duration_cast<std::chrono::seconds>(endTime.time_since_epoch()), accountId));
}
