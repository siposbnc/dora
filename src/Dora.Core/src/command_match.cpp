#include "dora/core/command_match.h"

#include <windows.h>

#include <string>

namespace dora::core
{
    namespace
    {
        wchar_t fold(wchar_t c)
        {
            // CharLowerW with a single character in the low word lowers just that character.
            return static_cast<wchar_t>(reinterpret_cast<ULONG_PTR>(::CharLowerW(reinterpret_cast<LPWSTR>(static_cast<ULONG_PTR>(c)))));
        }

        bool word_start(std::wstring_view text, std::size_t i)
        {
            if (i == 0) return true;
            const wchar_t before = text[i - 1];
            return !::IsCharAlphaNumericW(before) && ::IsCharAlphaNumericW(text[i]);
        }

        // Letters of `query` in order. With prefer_words, a letter that does not continue the
        // previous one is first looked for at the start of a later word.
        std::optional<TextMatch> subsequence(std::wstring const& folded, std::wstring_view text, std::wstring const& query,
                                             bool prefer_words)
        {
            TextMatch match;
            std::size_t next = 0; // first text index the next letter may use
            for (std::size_t q = 0; q < query.size(); ++q)
            {
                const wchar_t c = query[q];
                std::size_t found = std::wstring::npos;
                if (q > 0 && next < folded.size() && folded[next] == c) found = next; // continues a run
                if (found == std::wstring::npos && prefer_words)
                {
                    for (std::size_t i = next; i < folded.size(); ++i)
                    {
                        if (folded[i] == c && word_start(text, i))
                        {
                            found = i;
                            break;
                        }
                    }
                }
                if (found == std::wstring::npos) found = folded.find(c, next);
                if (found == std::wstring::npos) return std::nullopt;

                const bool run = q > 0 && found == next;
                if (run) match.score += 10;
                else if (word_start(text, found)) match.score += 8;
                else match.score -= static_cast<int>(found - next) + 4; // a jump into the middle of a word
                match.positions.push_back(found);
                next = found + 1;
            }
            return match;
        }
    }

    std::optional<TextMatch> command_match(std::wstring_view text, std::wstring_view query)
    {
        std::wstring q;
        for (wchar_t c : query)
        {
            if (c != L' ') q.push_back(fold(c));
        }
        if (q.empty()) return TextMatch{};
        std::wstring folded;
        folded.reserve(text.size());
        for (wchar_t c : text) folded.push_back(fold(c));

        // The typed letters as one piece: best at the start of a word, then earliest.
        std::size_t best = std::wstring::npos;
        for (std::size_t at = folded.find(q); at != std::wstring::npos; at = folded.find(q, at + 1))
        {
            if (best == std::wstring::npos) best = at;
            if (word_start(text, at))
            {
                best = at;
                break;
            }
        }
        if (best != std::wstring::npos)
        {
            TextMatch match;
            match.score = 1000 + (word_start(text, best) ? 500 : 0) - static_cast<int>(best);
            for (std::size_t i = 0; i < q.size(); ++i) match.positions.push_back(best + i);
            return match;
        }

        // Scattered letters ("nt" for New tab). Preferring word starts can miss a match that
        // exists, so fall back to the leftmost one.
        auto match = subsequence(folded, text, q, true);
        if (!match) match = subsequence(folded, text, q, false);
        if (match) match->score += 500;
        return match;
    }
}
