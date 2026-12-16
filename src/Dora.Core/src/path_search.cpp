#include "dora/core/path_search.h"

#include <windows.h>

#include <algorithm>
#include <cwctype>
#include <set>

namespace dora::core
{
    namespace
    {
        constexpr std::size_t beam_width = 40;

        std::wstring lower(std::wstring_view s)
        {
            std::wstring out{ s };
            if (!out.empty())
                ::LCMapStringEx(LOCALE_NAME_INVARIANT, LCMAP_LOWERCASE, out.data(), static_cast<int>(out.size()), out.data(),
                                static_cast<int>(out.size()), nullptr, nullptr, 0);
            return out;
        }

        bool is_word_break(wchar_t c) noexcept
        {
            return c == L' ' || c == L'-' || c == L'_' || c == L'.' || c == L'(' || c == L'[' || c == L'+';
        }

        // 0 = no match; 3 = start of the name; 2 = start of a word inside it; 1 = anywhere.
        int match_quality(std::wstring const& name_lower, std::wstring const& token_lower)
        {
            if (token_lower.empty()) return 1;
            int best = 0;
            for (std::size_t pos = name_lower.find(token_lower); pos != std::wstring::npos;
                 pos = name_lower.find(token_lower, pos + 1))
            {
                const int q = pos == 0 ? 3 : (is_word_break(name_lower[pos - 1]) ? 2 : 1);
                best = std::max(best, q);
                if (best == 3) break;
            }
            return best;
        }

        std::wstring join(std::wstring const& dir, std::wstring const& name)
        {
            if (!dir.empty() && (dir.back() == L'\\' || dir.back() == L'/')) return dir + name;
            return dir + L"\\" + name;
        }

        std::wstring last_segment(std::wstring const& path)
        {
            std::wstring p = path;
            while (p.size() > 3 && (p.back() == L'\\' || p.back() == L'/')) p.pop_back();
            const auto slash = p.find_last_of(L"\\/");
            return slash == std::wstring::npos ? p : p.substr(slash + 1);
        }

        std::vector<std::wstring> split_words(std::wstring_view text)
        {
            std::vector<std::wstring> words;
            std::wstring current;
            for (wchar_t c : text)
            {
                if (c == L' ' || c == L'\t')
                {
                    if (!current.empty()) words.push_back(std::move(current));
                    current.clear();
                }
                else current += c;
            }
            if (!current.empty()) words.push_back(std::move(current));
            return words;
        }

        struct State
        {
            std::wstring path;
            int score = 0;
            bool is_root = false; // a drive or start point itself, not a matched folder
        };

        void keep_best(std::vector<State>& states)
        {
            std::stable_sort(states.begin(), states.end(), [](State const& a, State const& b) {
                if (a.score != b.score) return a.score > b.score;
                return a.path.size() < b.path.size();
            });
            // Same path reached twice: keep the better one.
            std::set<std::wstring> seen;
            std::vector<State> unique;
            for (auto& s : states)
            {
                if (seen.insert(lower(s.path)).second) unique.push_back(std::move(s));
                if (unique.size() >= beam_width) break;
            }
            states = std::move(unique);
        }

        std::vector<PathSuggestion> to_results(std::vector<State> const& states, std::size_t max_results)
        {
            std::vector<PathSuggestion> out;
            for (auto const& s : states)
            {
                if (s.is_root) continue;
                out.push_back({ s.path, s.score });
                if (out.size() >= max_results) break;
            }
            return out;
        }
    }

    bool looks_like_path(std::wstring_view text) noexcept
    {
        if (text.find_first_of(L"\\/") != std::wstring_view::npos) return true;
        return text.size() >= 2 && text[1] == L':';
    }

    std::vector<PathSuggestion> suggest_paths(std::wstring_view query, std::vector<std::wstring> const& start_points,
                                              ListFolders const& list_folders, std::stop_token stop, std::size_t max_results)
    {
        // Trim.
        while (!query.empty() && (query.front() == L' ' || query.front() == L'"')) query.remove_prefix(1);
        while (!query.empty() && (query.back() == L'"')) query.remove_suffix(1);
        if (query.empty()) return {};

        if (looks_like_path(query))
        {
            // "D:\Pro" -> folders in D:\ matching "Pro". "D:" alone -> folders in D:\.
            std::wstring text{ query };
            if (text.size() >= 2 && text[1] == L':') text[0] = static_cast<wchar_t>(std::towupper(text[0])); // "d:" -> "D:"
            if (text.size() == 2 && text[1] == L':') text += L'\\';
            const auto slash = text.find_last_of(L"\\/");
            const std::wstring parent = text.substr(0, slash + 1);
            const std::wstring wanted = lower(text.substr(slash + 1));
            if (parent.empty() || stop.stop_requested()) return {};
            std::vector<State> states;
            for (auto const& name : list_folders(parent))
            {
                const int q = match_quality(lower(name), wanted);
                if (q > 0) states.push_back({ join(parent, name), q * 10 - static_cast<int>(std::min<std::size_t>(name.size(), 9)) });
            }
            keep_best(states);
            return to_results(states, max_results);
        }

        auto words = split_words(query);
        if (words.empty()) return {};

        // Where to start: a one-letter first word is a drive; otherwise the given start points.
        std::vector<State> states;
        std::size_t next_word = 0;
        if (words[0].size() == 1 && std::iswalpha(words[0][0]))
        {
            std::wstring drive = std::wstring(1, static_cast<wchar_t>(std::towupper(words[0][0]))) + L":\\";
            states.push_back({ drive, 0, true });
            next_word = 1;
            if (words.size() == 1) return {}; // just "d": nothing to suggest below the drive yet
        }
        else
        {
            for (auto const& start : start_points) states.push_back({ start, 0, true });
        }

        for (std::size_t w = next_word; w < words.size(); ++w)
        {
            if (stop.stop_requested()) return {};
            const std::wstring word = lower(words[w]);
            std::vector<State> next;
            for (auto const& state : states)
            {
                // Narrow the folder already matched ("program" then "files" on "Program Files").
                if (!state.is_root)
                {
                    const int q = match_quality(lower(last_segment(state.path)), word);
                    if (q > 0) next.push_back({ state.path, state.score + q * 10 - 5, false });
                }
                // Or go one level deeper.
                if (stop.stop_requested()) return {};
                for (auto const& name : list_folders(state.path))
                {
                    const int q = match_quality(lower(name), word);
                    if (q > 0)
                    {
                        const int length_penalty = static_cast<int>(std::min<std::size_t>(name.size(), 9));
                        next.push_back({ join(state.path, name), state.score + q * 10 - length_penalty, false });
                    }
                }
            }
            if (next.empty()) return {};
            keep_best(next);
            states = std::move(next);
        }
        return to_results(states, max_results);
    }
}
