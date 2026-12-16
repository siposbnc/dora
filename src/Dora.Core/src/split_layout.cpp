#include "dora/core/split_layout.h"

#include <algorithm>
#include <cwchar>
#include <set>

namespace dora::core
{
    namespace
    {
        std::unique_ptr<SplitNode> clone(const SplitNode& node)
        {
            auto copy = std::make_unique<SplitNode>();
            copy->pane = node.pane;
            copy->horizontal = node.horizontal;
            copy->ratio = node.ratio;
            if (!node.leaf())
            {
                copy->first = clone(*node.first);
                copy->second = clone(*node.second);
            }
            return copy;
        }

        void collect(const SplitNode& node, std::vector<std::uint32_t>& out)
        {
            if (node.leaf())
            {
                out.push_back(node.pane);
                return;
            }
            collect(*node.first, out);
            collect(*node.second, out);
        }

        SplitNode* find_in(SplitNode& node, std::uint32_t pane)
        {
            if (node.leaf()) return node.pane == pane ? &node : nullptr;
            if (auto found = find_in(*node.first, pane)) return found;
            return find_in(*node.second, pane);
        }

        // The parent of the leaf `pane`, or null (when it is the root or absent).
        SplitNode* parent_of(SplitNode& node, std::uint32_t pane)
        {
            if (node.leaf()) return nullptr;
            for (auto* child : { node.first.get(), node.second.get() })
            {
                if (child->leaf() && child->pane == pane) return &node;
                if (auto found = parent_of(*child, pane)) return found;
            }
            return nullptr;
        }

        void write(const SplitNode& node, std::wstring& out)
        {
            if (node.leaf())
            {
                out += L'p';
                out += std::to_wstring(node.pane);
                return;
            }
            wchar_t ratio[16];
            std::swprintf(ratio, std::size(ratio), L"%.3f", node.ratio);
            out += node.horizontal ? L'h' : L'v';
            out += ratio;
            out += L'(';
            write(*node.first, out);
            out += L',';
            write(*node.second, out);
            out += L')';
        }

        struct Parser
        {
            std::wstring_view text;
            std::size_t pos = 0;
            int depth = 0;

            std::unique_ptr<SplitNode> node()
            {
                if (pos >= text.size() || ++depth > 8) return nullptr;
                auto result = std::make_unique<SplitNode>();
                const wchar_t kind = text[pos++];
                if (kind == L'p')
                {
                    const auto start = pos;
                    while (pos < text.size() && text[pos] >= L'0' && text[pos] <= L'9') ++pos;
                    if (pos == start || pos - start > 6) return nullptr;
                    result->pane = static_cast<std::uint32_t>(std::wcstoul(std::wstring{ text.substr(start, pos - start) }.c_str(), nullptr, 10));
                }
                else if (kind == L'h' || kind == L'v')
                {
                    result->horizontal = kind == L'h';
                    const auto start = pos;
                    while (pos < text.size() && ((text[pos] >= L'0' && text[pos] <= L'9') || text[pos] == L'.')) ++pos;
                    if (pos == start) return nullptr;
                    result->ratio = std::clamp(std::wcstod(std::wstring{ text.substr(start, pos - start) }.c_str(), nullptr), 0.1, 0.9);
                    if (pos >= text.size() || text[pos++] != L'(') return nullptr;
                    result->first = node();
                    if (!result->first || pos >= text.size() || text[pos++] != L',') return nullptr;
                    result->second = node();
                    if (!result->second || pos >= text.size() || text[pos++] != L')') return nullptr;
                }
                else return nullptr;
                --depth;
                return result;
            }
        };
    }

    SplitLayout::SplitLayout() : m_root(std::make_unique<SplitNode>()) {}

    SplitLayout::SplitLayout(const SplitLayout& other) : m_root(clone(*other.m_root)), m_nextId(other.m_nextId) {}

    SplitLayout& SplitLayout::operator=(const SplitLayout& other)
    {
        if (this != &other)
        {
            m_root = clone(*other.m_root);
            m_nextId = other.m_nextId;
        }
        return *this;
    }

    std::vector<std::uint32_t> SplitLayout::panes() const
    {
        std::vector<std::uint32_t> out;
        collect(*m_root, out);
        return out;
    }

    std::size_t SplitLayout::count() const { return panes().size(); }

    bool SplitLayout::contains(std::uint32_t pane) const
    {
        const auto all = panes();
        return std::find(all.begin(), all.end(), pane) != all.end();
    }

    SplitNode* SplitLayout::find(std::uint32_t pane) { return find_in(*m_root, pane); }

    std::optional<std::uint32_t> SplitLayout::split(std::uint32_t pane, SplitSide side)
    {
        if (count() >= max_panes) return std::nullopt;
        auto* leaf = find(pane);
        if (!leaf) return std::nullopt;

        const std::uint32_t id = m_nextId++;
        auto old_pane = std::make_unique<SplitNode>();
        old_pane->pane = pane;
        auto new_pane = std::make_unique<SplitNode>();
        new_pane->pane = id;

        // The leaf becomes an inner node holding the old pane and the new one.
        leaf->horizontal = side == SplitSide::Left || side == SplitSide::Right;
        leaf->ratio = 0.5;
        const bool new_first = side == SplitSide::Left || side == SplitSide::Top;
        leaf->first = new_first ? std::move(new_pane) : std::move(old_pane);
        leaf->second = new_first ? std::move(old_pane) : std::move(new_pane);
        leaf->pane = 0;
        return id;
    }

    bool SplitLayout::remove(std::uint32_t pane)
    {
        auto* parent = parent_of(*m_root, pane);
        if (!parent) return false; // the root pane, or unknown
        const bool first = parent->first->leaf() && parent->first->pane == pane;
        auto survivor = std::move(first ? parent->second : parent->first);
        // The sibling takes the parent's place.
        parent->pane = survivor->pane;
        parent->horizontal = survivor->horizontal;
        parent->ratio = survivor->ratio;
        parent->first = std::move(survivor->first);
        parent->second = std::move(survivor->second);
        return true;
    }

    std::wstring SplitLayout::serialize() const
    {
        std::wstring out;
        write(*m_root, out);
        return out;
    }

    std::optional<SplitLayout> SplitLayout::parse(std::wstring_view text)
    {
        Parser parser{ text };
        auto root = parser.node();
        if (!root || parser.pos != text.size()) return std::nullopt;

        SplitLayout layout;
        layout.m_root = std::move(root);
        const auto ids = layout.panes();
        if (ids.empty() || ids.size() > max_panes) return std::nullopt;
        if (std::set<std::uint32_t>(ids.begin(), ids.end()).size() != ids.size()) return std::nullopt;
        layout.m_nextId = *std::max_element(ids.begin(), ids.end()) + 1;
        return layout;
    }
}
