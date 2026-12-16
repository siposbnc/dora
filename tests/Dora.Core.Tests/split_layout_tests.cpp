#include <doctest.h>

#include "dora/core/session.h"
#include "dora/core/split_layout.h"

using namespace dora::core;

TEST_CASE("a new layout is one pane")
{
    SplitLayout layout;
    CHECK(layout.count() == 1);
    CHECK(layout.panes() == std::vector<std::uint32_t>{ 0 });
    CHECK(layout.serialize() == L"p0");
    CHECK_FALSE(layout.remove(0)); // the last pane stays
}

TEST_CASE("splitting puts the new pane on the asked side")
{
    SplitLayout layout;
    const auto right = layout.split(0, SplitSide::Right);
    REQUIRE(right.has_value());
    CHECK(layout.panes() == std::vector<std::uint32_t>{ 0, *right });
    CHECK(layout.root().horizontal);

    const auto above = layout.split(*right, SplitSide::Top);
    REQUIRE(above.has_value());
    CHECK(layout.panes() == std::vector<std::uint32_t>{ 0, *above, *right });
    CHECK(layout.serialize() == L"h0.500(p0,v0.500(p2,p1))");

    const auto left = layout.split(0, SplitSide::Left);
    REQUIRE(left.has_value());
    CHECK(layout.count() == 4);
    CHECK_FALSE(layout.split(0, SplitSide::Bottom).has_value()); // at most four
    CHECK_FALSE(layout.split(99, SplitSide::Right).has_value());
}

TEST_CASE("removing a pane gives its area to the neighbour")
{
    SplitLayout layout;
    const auto b = *layout.split(0, SplitSide::Right);
    const auto c = *layout.split(b, SplitSide::Bottom);
    REQUIRE(layout.remove(b));
    CHECK(layout.panes() == std::vector<std::uint32_t>{ 0, c });
    CHECK(layout.serialize() == L"h0.500(p0,p2)");
    REQUIRE(layout.remove(0));
    CHECK(layout.serialize() == L"p2");
    CHECK(layout.count() == 1);
}

TEST_CASE("layouts round-trip through text and reject damage")
{
    SplitLayout layout;
    const auto b = *layout.split(0, SplitSide::Right);
    layout.split(b, SplitSide::Bottom);
    layout.root().ratio = 0.3;

    const auto parsed = SplitLayout::parse(layout.serialize());
    REQUIRE(parsed.has_value());
    CHECK(parsed->serialize() == L"h0.300(p0,v0.500(p1,p2))");
    // New ids continue after the highest one.
    auto copy = *parsed;
    CHECK(copy.split(0, SplitSide::Top) == 3u);

    CHECK_FALSE(SplitLayout::parse(L"").has_value());
    CHECK_FALSE(SplitLayout::parse(L"h0.5(p0,p0)").has_value());          // repeated pane
    CHECK_FALSE(SplitLayout::parse(L"h0.5(p0,p1").has_value());           // cut short
    CHECK_FALSE(SplitLayout::parse(L"x").has_value());
    CHECK_FALSE(SplitLayout::parse(L"h0.5(p0,h0.5(p1,h0.5(p2,h0.5(p3,p4))))").has_value()); // five panes
    CHECK(SplitLayout::parse(L"h5(p0,p1)")->root().ratio == doctest::Approx(0.9)); // clamped
}

TEST_CASE("sessions keep the splits and fall back to one split")
{
    Session s;
    s.tabs.push_back({ L"C:\\a", {}, 0 });
    s.tabs.push_back({ L"D:\\b", {}, 1 });
    s.tabs.push_back({ L"D:\\c", {}, 1 });
    s.layout = L"h0.500(p0,p1)";
    s.pane_tabs = { 0, 2 };
    s.active = 2;

    const auto parsed = parse_session(serialize_session(s));
    REQUIRE(parsed.has_value());
    CHECK(parsed->layout == L"h0.500(p0,p1)");
    CHECK(parsed->tabs[1].pane == 1);
    CHECK(parsed->tabs[2].pane == 1);
    CHECK(parsed->pane_tabs == std::vector<std::size_t>{ 0, 2 });
    CHECK(parsed->active == 2);

    // A file from before splits (no layout lines): one split.
    const auto old = parse_session(L"dora-session\t1\nactive\t0\ntab\tname\tasc\tC:\\a\n");
    REQUIRE(old.has_value());
    CHECK(old->layout.empty());
    CHECK(old->tabs[0].pane == 0);
}
