#include "dora/core/batch_rename.h"

#include "dora/core/sort.h"

#include <windows.h>

#include <algorithm>
#include <optional>
#include <regex>
#include <unordered_map>
#include <unordered_set>

namespace dora::core
{
    namespace
    {
        std::wstring upper(std::wstring_view text)
        {
            std::wstring out{ text };
            if (!out.empty()) ::CharUpperBuffW(out.data(), static_cast<DWORD>(out.size()));
            return out;
        }

        // Every occurrence of `find` replaced, left to right, without rescanning replaced text.
        std::wstring replace_all(std::wstring const& text, std::wstring const& find, std::wstring const& with, bool match_case)
        {
            if (find.empty()) return text;
            const std::wstring hay = match_case ? text : upper(text);
            const std::wstring needle = match_case ? find : upper(find);
            std::wstring out;
            std::size_t at = 0;
            for (;;)
            {
                const auto hit = hay.find(needle, at);
                if (hit == std::wstring::npos) break;
                out.append(text, at, hit - at);
                out += with;
                at = hit + needle.size();
            }
            out.append(text, at, std::wstring::npos);
            return out;
        }

        std::wstring padded(std::int64_t number, std::size_t width)
        {
            auto text = std::to_wstring(number);
            if (text.size() < width) text.insert(0, width - text.size(), L'0');
            return text;
        }
    }

    RenameProblem check_name(std::wstring const& name)
    {
        if (name.empty()) return RenameProblem::Empty;
        if (name.size() > 255) return RenameProblem::TooLong;
        for (auto c : name)
        {
            if (c < 32 || std::wstring_view{ L"\\/:*?\"<>|" }.find(c) != std::wstring_view::npos) return RenameProblem::InvalidCharacter;
        }
        if (name.back() == L' ' || name.back() == L'.') return RenameProblem::TrailingSpaceOrDot;
        // CON, PRN, AUX, NUL, COM1-9, LPT1-9, also with an extension ("nul.txt").
        auto base = upper(name.substr(0, name.find(L'.')));
        while (!base.empty() && base.back() == L' ') base.pop_back();
        static const std::unordered_set<std::wstring> reserved{ L"CON", L"PRN", L"AUX", L"NUL" };
        if (reserved.contains(base)) return RenameProblem::Reserved;
        if (base.size() == 4 && (base.starts_with(L"COM") || base.starts_with(L"LPT")) && base[3] >= L'1' && base[3] <= L'9')
            return RenameProblem::Reserved;
        return RenameProblem::None;
    }

    RenamePreviewResult preview_renames(std::span<const RenameItem> items, RenameRule const& rule, std::span<const std::wstring> others)
    {
        RenamePreviewResult result;
        result.rows.reserve(items.size());

        std::optional<std::wregex> pattern;
        if (rule.mode == RenameMode::Replace && rule.regex && !rule.find.empty())
        {
            try
            {
                auto flags = std::regex_constants::ECMAScript;
                if (!rule.match_case) flags |= std::regex_constants::icase;
                pattern.emplace(rule.find, flags);
            }
            catch (std::regex_error const&)
            {
                result.pattern_error = true;
            }
        }

        const std::int64_t start = std::max<std::int64_t>(0, rule.start);
        const std::size_t width = std::to_wstring(start + static_cast<std::int64_t>(items.empty() ? 0 : items.size() - 1)).size();

        for (std::size_t i = 0; i < items.size(); ++i)
        {
            auto const& item = items[i];
            RenamePreview row;
            row.old_name = item.name;
            // The part that changes and the extension that stays.
            std::wstring stem = item.name, ext;
            const bool keep_ext = !item.folder && (rule.mode == RenameMode::Number || !rule.include_extension);
            if (keep_ext)
            {
                ext = std::wstring{ extension_of(item.name) };
                stem = item.name.substr(0, item.name.size() - ext.size());
            }

            if (rule.mode == RenameMode::Number)
            {
                const auto number = padded(start + static_cast<std::int64_t>(i), width);
                std::wstring name = rule.pattern;
                if (const auto at = name.find(L"{n}"); at != std::wstring::npos)
                    name = replace_all(name, L"{n}", number, true);
                else
                    name = name.empty() ? number : name + L" " + number;
                stem = std::move(name);
            }
            else if (result.pattern_error || rule.find.empty())
            {
                // unchanged
            }
            else if (pattern)
            {
                try
                {
                    stem = std::regex_replace(stem, *pattern, rule.replace);
                }
                catch (std::regex_error const&)
                {
                    result.pattern_error = true;
                }
            }
            else
            {
                stem = replace_all(stem, rule.find, rule.replace, rule.match_case);
            }
            row.new_name = stem + ext;
            result.rows.push_back(std::move(row));
        }

        // Clashes: among the new names, and with the names that stay as they are.
        std::unordered_map<std::wstring, std::size_t> counts;
        for (auto const& row : result.rows) ++counts[upper(row.new_name)];
        std::unordered_set<std::wstring> taken;
        for (auto const& name : others) taken.insert(upper(name));

        for (auto& row : result.rows)
        {
            if (!row.changed()) continue;
            ++result.changes;
            const auto key = upper(row.new_name);
            row.problem = check_name(row.new_name);
            if (row.problem == RenameProblem::None && counts[key] > 1) row.problem = RenameProblem::Duplicate;
            if (row.problem == RenameProblem::None && taken.contains(key)) row.problem = RenameProblem::Exists;
            if (row.problem != RenameProblem::None) ++result.problems;
        }
        return result;
    }

    std::vector<std::pair<std::wstring, std::wstring>> rename_steps(std::span<const RenamePreview> rows)
    {
        std::unordered_set<std::wstring> current; // names held now by the items being renamed
        for (auto const& row : rows)
        {
            if (row.changed() && row.problem == RenameProblem::None) current.insert(upper(row.old_name));
        }

        std::vector<std::pair<std::wstring, std::wstring>> first, direct, last;
        std::size_t temp = 0;
        for (auto const& row : rows)
        {
            if (!row.changed() || row.problem != RenameProblem::None) continue;
            const auto key = upper(row.new_name);
            // Its new name is still another item's name (not just its own in other case).
            if (current.contains(key) && key != upper(row.old_name))
            {
                std::wstring parked = L"~dora-rename-" + std::to_wstring(++temp) + L"~" + row.old_name;
                first.emplace_back(row.old_name, parked);
                last.emplace_back(std::move(parked), row.new_name);
            }
            else
            {
                direct.emplace_back(row.old_name, row.new_name);
            }
        }
        std::vector<std::pair<std::wstring, std::wstring>> steps;
        steps.reserve(first.size() + direct.size() + last.size());
        for (auto* part : { &first, &direct, &last }) steps.insert(steps.end(), part->begin(), part->end());
        return steps;
    }
}
