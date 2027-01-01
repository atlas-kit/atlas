#define BOOST_TEST_MODULE http_create_character

#include "../../otpch.h"

#include "../../base64.h"
#include "../../configmanager.h"
#include "../../database.h"
#include "../router.h"
#include "vocations.h"

#include <boost/test/unit_test.hpp>

namespace routes = tfs::http::routes;

struct CreateCharacterFixture
{
	CreateCharacterFixture()
	{
		setString(ConfigManager::MYSQL_HOST, "0.0.0.0");
		setString(ConfigManager::MYSQL_USER, "atlas");
		setString(ConfigManager::MYSQL_PASS, "atlas");
		setString(ConfigManager::MYSQL_DB, "atlas");
		setNumber(ConfigManager::SQL_PORT, 3306);

		tfs::http::tests::mock_vocations();

		db.connect();
		deleteAccount();

		auto result = db.storeQuery(
		    "INSERT INTO `accounts` (`name`, `email`, `password`) VALUES ('create_character', 'create.character@example.com', SHA1('bar')) RETURNING `id`");
		accountId = result->getNumber<uint64_t>("id");
	}

	~CreateCharacterFixture() { deleteAccount(); }

	// the handler commits its own transaction, so the account must be explicitly deleted
	void deleteAccount() { db.executeQuery("DELETE FROM `accounts` WHERE `name` = 'create_character'"); }

	void createSession(std::string_view token, std::string_view expiredAt, std::string_view sessionIP = "74.125.224.72")
	{
		BOOST_REQUIRE(db.executeQuery(std::format(
		    "INSERT INTO `sessions` (`token`, `account_id`, `ip`, `expired_at`) VALUES ({:s}, {:d}, INET6_ATON({:s}), {:s})",
		    db.escapeString(token), accountId, db.escapeString(sessionIP), expiredAt)));
	}

	boost::json::value createCharacter(std::string_view token, std::string_view name, std::string_view sex)
	{
		return routes::handle_create_character(
		    {
		        {"type", "CreateCharacter"},
		        {"sessionkey", tfs::base64::encode(token)},
		        {"charactername", name},
		        {"charactersex", sex},
		    },
		    ip);
	}

	Database& db = Database::getInstance();

	std::string_view ip = "74.125.224.72";
	uint64_t accountId = 0;
};

BOOST_FIXTURE_TEST_CASE(test_create_character_expired_session, CreateCharacterFixture)
{
	createSession("expired-session0", "NOW() - INTERVAL 1 DAY");

	auto&& body = createCharacter("expired-session0", "Expired Session", "male");

	BOOST_TEST(body.at("errorCode").as_int64() == 1);
	BOOST_TEST(!db.storeQuery("SELECT 1 FROM `players` WHERE `name` = 'Expired Session'"));
}

BOOST_FIXTURE_TEST_CASE(test_create_character_session_expiring_later, CreateCharacterFixture)
{
	createSession("active-session00", "NOW() + INTERVAL 1 DAY");

	auto&& body = createCharacter("active-session00", "Active Session", "male");

	BOOST_TEST(body.as_object().contains("session"));
}

BOOST_FIXTURE_TEST_CASE(test_create_character_session_from_another_ip, CreateCharacterFixture)
{
	createSession("other-ip-session", "NULL", "74.125.224.73");

	auto&& body = createCharacter("other-ip-session", "Another Address", "male");

	BOOST_TEST(body.at("errorCode").as_int64() == 1);
	BOOST_TEST(!db.storeQuery("SELECT 1 FROM `players` WHERE `name` = 'Another Address'"));
}

BOOST_FIXTURE_TEST_CASE(test_create_character_session_from_loopback, CreateCharacterFixture)
{
	createSession("loopback-session", "NULL", "127.0.0.1");

	auto&& body = createCharacter("loopback-session", "Local Address", "male");

	BOOST_TEST(body.as_object().contains("session"));
}

BOOST_FIXTURE_TEST_CASE(test_create_character_limit, CreateCharacterFixture)
{
	createSession("limited-session0", "NULL");

	DBInsert insert("INSERT INTO `players` (`account_id`, `name`) VALUES");
	for (int i = 0; i < 20; ++i) {
		insert.addRow(std::format("{:d}, 'Limit {:d}'", accountId, i));
	}
	BOOST_REQUIRE(insert.execute());

	auto&& body = createCharacter("limited-session0", "One Extra", "male");

	BOOST_TEST(body.at("errorCode").as_int64() == 1);
	BOOST_TEST(!db.storeQuery("SELECT 1 FROM `players` WHERE `name` = 'One Extra'"));
}

BOOST_FIXTURE_TEST_CASE(test_create_character_outfit_matches_sex, CreateCharacterFixture)
{
	createSession("outfit-session00", "NULL");

	for (const auto& [sex, name, lookType] :
	     {std::tuple{"female", "Created Female", 136}, std::tuple{"male", "Created Male", 128}}) {
		auto&& body = createCharacter("outfit-session00", name, sex);
		BOOST_REQUIRE(body.as_object().contains("playdata"));

		auto result = db.storeQuery(std::format("SELECT `looktype` FROM `players` WHERE `name` = '{:s}'", name));
		BOOST_REQUIRE(result);
		BOOST_TEST(result->getNumber<int>("looktype") == lookType);
	}
}
