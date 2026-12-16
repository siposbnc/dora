#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace dora::core
{
    // How the window is split into panes ("splits"): a binary tree whose leaves are panes and
    // whose inner nodes divide their area side by side or one above the other. Up to max_panes.
    struct SplitNode
    {
        // Leaf
        std::uint32_t pane = 0;
        // Inner node: first/second share the area; ratio is the first one's share (0..1).
        bool horizontal = true;  // true: side by side (first left), false: stacked (first on top)
        double ratio = 0.5;
        std::unique_ptr<SplitNode> first;
        std::unique_ptr<SplitNode> second;

        bool leaf() const noexcept { return !first; }
    };

    enum class SplitSide
    {
        Left,
        Right,
        Top,
        Bottom,
    };

    class SplitLayout
    {
    public:
        static constexpr std::size_t max_panes = 4;

        SplitLayout();                       // one pane, id 0
        SplitLayout(const SplitLayout& other);
        SplitLayout& operator=(const SplitLayout& other);
        SplitLayout(SplitLayout&&) noexcept = default;
        SplitLayout& operator=(SplitLayout&&) noexcept = default;

        const SplitNode& root() const noexcept { return *m_root; }
        SplitNode& root() noexcept { return *m_root; }

        // Pane ids in reading order (left to right, top to bottom within each split).
        std::vector<std::uint32_t> panes() const;
        std::size_t count() const;
        bool contains(std::uint32_t pane) const;

        // Puts a new pane next to `pane` on `side` (the two share pane's old area equally).
        // Returns the new pane's id, or nothing if the window already has max_panes or `pane` is unknown.
        std::optional<std::uint32_t> split(std::uint32_t pane, SplitSide side);

        // Takes a pane out; its neighbour gets its area. The last pane cannot be removed.
        bool remove(std::uint32_t pane);

        // "h0.5(p0,v0.6(p1,p2))". Ratios are kept to three decimals.
        std::wstring serialize() const;
        // Nothing for text that is not a valid layout (unknown or repeated pane ids, too many panes...).
        static std::optional<SplitLayout> parse(std::wstring_view text);

        // The node holding `pane`, or null.
        SplitNode* find(std::uint32_t pane);

    private:
        std::unique_ptr<SplitNode> m_root;
        std::uint32_t m_nextId = 1;
    };
}
