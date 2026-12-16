#include <doctest.h>

#include "dora/core/keymap.h"

using namespace dora::core;

namespace
{
    constexpr std::uint32_t ctrl = KeyChord::Ctrl;
    constexpr std::uint32_t shift = KeyChord::Shift;

    Keymap sample()
    {
        return Keymap({
            { L"tab.close", { { 'W', ctrl }, { 0x73, ctrl } } }, // Ctrl+W, Ctrl+F4
            { L"tab.new", { { 'T', ctrl } } },
            { L"split.right", { { 0xDC, ctrl } } },
            { L"split.close", {} },
        });
    }
}

TEST_CASE("chords find their command")
{
    auto map = sample();
    CHECK(map.command_for({ 'W', ctrl }) == L"tab.close");
    CHECK(map.command_for({ 0x73, ctrl }) == L"tab.close");
    CHECK(map.command_for({ 'W', ctrl | shift }) == std::nullopt);
    CHECK(map.chords(L"split.close").empty());
    CHECK(map.chords(L"unknown").empty());
}

TEST_CASE("assigning a chord moves it from its old command")
{
    auto map = sample();
    const auto previous = map.assign(L"split.close", KeyChord{ 'W', ctrl });
    CHECK(previous == L"tab.close");
    CHECK(map.command_for({ 'W', ctrl }) == L"split.close");
    CHECK(map.chords(L"tab.close") == std::vector<KeyChord>{ { 0x73, ctrl } });

    CHECK_FALSE(map.assign(L"tab.new", std::nullopt).has_value()); // cleared
    CHECK(map.chords(L"tab.new").empty());
    CHECK_FALSE(map.assign(L"no.such", KeyChord{ 'X', ctrl }).has_value());
}

TEST_CASE("only changes are saved, and they come back")
{
    auto map = sample();
    CHECK(map.serialize_changes().empty());
    map.assign(L"split.close", KeyChord{ 'W', ctrl });
    map.assign(L"tab.new", std::nullopt);
    const auto text = map.serialize_changes();
    CHECK(text == L"split.close=1:87;tab.close=1:115;tab.new=");

    auto restored = sample();
    restored.apply_changes(text);
    CHECK(restored.bindings() == map.bindings());

    restored.reset();
    CHECK(restored.bindings() == sample().bindings());
}

TEST_CASE("damaged saved text is ignored piece by piece")
{
    auto map = sample();
    map.apply_changes(L"tab.new=1:84,9:1,x;nothing=1:2;split.right=0:999;=;;garbage");
    CHECK(map.chords(L"tab.new") == std::vector<KeyChord>{ { 'T', ctrl } });
    CHECK(map.chords(L"split.right").empty()); // its only chord was invalid
    CHECK(map.chords(L"tab.close").size() == 2);
}

TEST_CASE("commands can have several keys, each changed on its own")
{
    auto map = sample();
    // Add a second key, change the first, remove one.
    CHECK_FALSE(map.assign_at(L"tab.new", 1, KeyChord{ 'N', ctrl }).has_value());
    CHECK(map.chords(L"tab.new") == std::vector<KeyChord>{ { 'T', ctrl }, { 'N', ctrl } });
    CHECK(map.assign_at(L"tab.new", 0, KeyChord{ 'W', ctrl }) == L"tab.close"); // taken from Close tab
    CHECK(map.chords(L"tab.new") == std::vector<KeyChord>{ { 'W', ctrl }, { 'N', ctrl } });
    CHECK(map.chords(L"tab.close") == std::vector<KeyChord>{ { 0x73, ctrl } });
    map.assign_at(L"tab.new", 0, std::nullopt);
    CHECK(map.chords(L"tab.new") == std::vector<KeyChord>{ { 'N', ctrl } });
    // A key the command already has is not added twice.
    map.assign_at(L"tab.new", 1, KeyChord{ 'N', ctrl });
    CHECK(map.chords(L"tab.new").size() == 1);
    // Round trip keeps all of them.
    map.assign_at(L"split.close", 0, KeyChord{ 'Q', ctrl });
    map.assign_at(L"split.close", 1, KeyChord{ 'Q', ctrl | shift });
    auto restored = sample();
    restored.apply_changes(map.serialize_changes());
    CHECK(restored.chords(L"split.close") == std::vector<KeyChord>{ { 'Q', ctrl }, { 'Q', ctrl | shift } });
}
