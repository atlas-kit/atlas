#define BOOST_TEST_MODULE http_create_account

#include "../../otpch.h"

#include "../../configmanager.h"
#include "../../database.h"
#include "../router.h"
#include "vocations.h"

#include <boost/test/unit_test.hpp>

using namespace std::chrono;

namespace routes = tfs::http::routes;

struct CreateAccountFixture
{
	CreateAccountFixture()
	{
		setString(ConfigManager::MYSQL_HOST, "0.0.0.0");
		setString(ConfigManager::MYSQL_USER, "atlas");
		setString(ConfigManager::MYSQL_PASS, "atlas");
		setString(ConfigManager::MYSQL_DB, "atlas");
		setNumber(ConfigManager::SQL_PORT, 3306);

		tfs::http::tests::mock_vocations();

		db.connect();
		deleteAccounts();
	}

	~CreateAccountFixture() { deleteAccounts(); }

	// the handler commits its own transaction, so the created accounts must be explicitly deleted
	void deleteAccounts()
	{
		db.executeQuery(
		    "DELETE FROM `accounts` WHERE `email` IN ('newuser@example.com', 'a.rather.long.address.for.testing@mail.example.com', 'outfit.female@example.com', 'outfit.male@example.com')");
	}

	Database& db = Database::getInstance();

	std::string_view ip = "74.125.224.72";

	seconds now = duration_cast<seconds>(system_clock::now().time_since_epoch());
};

using status = boost::beast::http::status;

BOOST_FIXTURE_TEST_CASE(test_create_account_missing_character_name, CreateAccountFixture)
{
	auto&& body = tfs::http::routes::handle_create_account(
	    {
	        {"type", "CreateAccountAndCharacter"},
	        {"email", "test@example.com"},
	        {"password", "password"},
	        {"charactersex", "female"},
	    },
	    ip);

	BOOST_TEST(body.at("errorCode").as_int64() == 6);
}

BOOST_FIXTURE_TEST_CASE(test_create_account_empty_character_name, CreateAccountFixture)
{
	auto&& body = routes::handle_create_account(
	    {
	        {"type", "CreateAccountAndCharacter"},
	        {"email", "test@example.com"},
	        {"password", "password"},
	        {"charactername", ""},
	        {"charactersex", "female"},
	    },
	    ip);

	BOOST_TEST(body.at("errorCode").as_int64() == 6);
}

BOOST_FIXTURE_TEST_CASE(test_create_account_invalid_email_formats, CreateAccountFixture)
{
	auto invalid_emails = {
	    "plainaddress",     // missing @
	    "@missinguser.com", // missing user
	    "user@.com",        // missing domain name
	    // "user@domain..com",     // double dot
	    "user@domain@extra.com" // multiple @
	};

	for (const auto& email : invalid_emails) {
		auto&& body = routes::handle_create_account(
		    {
		        {"type", "CreateAccountAndCharacter"},
		        {"email", email},
		        {"password", "password"},
		        {"charactername", "New Char"},
		        {"charactersex", "female"},
		    },
		    ip);

		BOOST_TEST(body.at("errorCode").as_int64() == 59);
	}
}

BOOST_FIXTURE_TEST_CASE(test_create_account_missing_email, CreateAccountFixture)
{
	auto&& body = routes::handle_create_account(
	    {
	        {"type", "CreateAccountAndCharacter"},
	        {"password", "password"},
	        {"charactername", "New Char"},
	        {"charactersex", "female"},
	    },
	    ip);

	BOOST_TEST(body.at("errorCode").as_int64() == 57);
}

BOOST_FIXTURE_TEST_CASE(test_create_account_empty_password, CreateAccountFixture)
{
	auto&& body = routes::handle_create_account(
	    {
	        {"type", "CreateAccountAndCharacter"},
	        {"email", "test@example.com"},
	        {"password", ""},
	        {"charactername", "New Char"},
	        {"charactersex", "female"},
	    },
	    ip);

	BOOST_TEST(body.at("errorCode").as_int64() == 87);
}

BOOST_FIXTURE_TEST_CASE(test_create_account_success, CreateAccountFixture)
{
	auto&& body = routes::handle_create_account(
	    {
	        {"type", "CreateAccountAndCharacter"},
	        {"email", "newuser@example.com"},
	        {"password", "StrongPass123!"},
	        {"charactername", "New Char"},
	        {"charactersex", "female"},
	    },
	    ip);

	BOOST_TEST(body.at("session").is_object());
	BOOST_TEST(body.at("playdata").is_object());

	auto result = db.storeQuery("SELECT `email` FROM `accounts` WHERE `email` = 'newuser@example.com'");
	BOOST_REQUIRE(result);

	BOOST_TEST(result->getString("email") == "newuser@example.com");
}

BOOST_FIXTURE_TEST_CASE(test_create_account_long_email, CreateAccountFixture)
{
	constexpr std::string_view email = "a.rather.long.address.for.testing@mail.example.com";
	static_assert(email.size() > 32);

	auto&& body = routes::handle_create_account(
	    {
	        {"type", "CreateAccountAndCharacter"},
	        {"email", email},
	        {"password", "StrongPass123!"},
	        {"charactername", "Longmail Char"},
	        {"charactersex", "male"},
	    },
	    ip);

	BOOST_REQUIRE(body.as_object().contains("session"));

	auto result = db.storeQuery(std::format("SELECT `name` FROM `accounts` WHERE `email` = '{:s}'", email));
	BOOST_REQUIRE(result);
	BOOST_TEST(result->getString("name") == email);
}

BOOST_FIXTURE_TEST_CASE(test_create_account_outfit_matches_sex, CreateAccountFixture)
{
	constexpr auto expected = std::to_array<std::tuple<std::string_view, std::string_view, std::string_view, int64_t>>({
	    {"female", "outfit.female@example.com", "Outfit Female", 136},
	    {"male", "outfit.male@example.com", "Outfit Male", 128},
	});

	for (const auto& [sex, email, name, lookType] : expected) {
		auto&& body = routes::handle_create_account(
		    {
		        {"type", "CreateAccountAndCharacter"},
		        {"email", email},
		        {"password", "StrongPass123!"},
		        {"charactername", name},
		        {"charactersex", sex},
		    },
		    ip);

		BOOST_REQUIRE(body.as_object().contains("playdata"));

		const auto& character = body.at("playdata").at("characters").as_array().at(0);
		BOOST_TEST(character.at("ismale").as_bool() == (sex == "male"));
		BOOST_TEST(character.at("outfitid").to_number<int64_t>() == lookType);
	}
}
