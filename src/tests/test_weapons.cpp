#define BOOST_TEST_MODULE weapons

#include "../otpch.h"

#include "../weapons.h"

#include <boost/test/unit_test.hpp>

BOOST_AUTO_TEST_CASE(test_split_damage_without_element)
{
	auto [physical, element] = splitDamageByAttack(-100, 40, 0);
	BOOST_TEST(physical == -100);
	BOOST_TEST(element == 0);
}

BOOST_AUTO_TEST_CASE(test_split_damage_proportionally)
{
	auto [physical, element] = splitDamageByAttack(-100, 10, 40);
	BOOST_TEST(physical == -20);
	BOOST_TEST(element == -80);
}

BOOST_AUTO_TEST_CASE(test_split_damage_keeps_total)
{
	for (int32_t damage = -300; damage <= 300; ++damage) {
		auto [physical, element] = splitDamageByAttack(damage, 24, 11);
		BOOST_TEST(physical + element == damage);
	}
}

BOOST_AUTO_TEST_CASE(test_split_damage_without_physical_attack)
{
	for (int32_t physicalAttack : {0, -5}) {
		auto [physical, element] = splitDamageByAttack(-100, physicalAttack, 20);
		BOOST_TEST(physical == 0);
		BOOST_TEST(element == -100);
	}
}
