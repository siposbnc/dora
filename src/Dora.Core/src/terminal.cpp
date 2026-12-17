#include "dora/core/terminal.h"

namespace dora::core
{
    std::wstring strip_json_comments(std::wstring_view text)
    {
        // Pass 1: blank out comments.
        std::wstring out{ text };
        bool in_string = false;
        for (std::size_t i = 0; i < out.size(); ++i)
        {
            const wchar_t c = out[i];
            if (in_string)
            {
                if (c == L'\\') ++i; // the escaped character
                else if (c == L'"') in_string = false;
                continue;
            }
            if (c == L'"') in_string = true;
            else if (c == L'/' && i + 1 < out.size() && out[i + 1] == L'/')
            {
                while (i < out.size() && out[i] != L'\n') out[i++] = L' ';
            }
            else if (c == L'/' && i + 1 < out.size() && out[i + 1] == L'*')
            {
                out[i] = out[i + 1] = L' ';
                i += 2;
                while (i < out.size() && !(out[i] == L'*' && i + 1 < out.size() && out[i + 1] == L'/'))
                {
                    if (out[i] != L'\n') out[i] = L' ';
                    ++i;
                }
                if (i < out.size()) out[i] = L' ';
                if (i + 1 < out.size()) out[++i] = L' ';
            }
        }

        // Pass 2: drop commas that only have white space before a closing } or ].
        std::wstring result;
        result.reserve(out.size());
        in_string = false;
        for (std::size_t i = 0; i < out.size(); ++i)
        {
            const wchar_t c = out[i];
            if (in_string)
            {
                result.push_back(c);
                if (c == L'\\' && i + 1 < out.size()) result.push_back(out[++i]);
                else if (c == L'"') in_string = false;
                continue;
            }
            if (c == L'"') in_string = true;
            if (c == L',')
            {
                std::size_t j = i + 1;
                while (j < out.size() && (out[j] == L' ' || out[j] == L'\t' || out[j] == L'\r' || out[j] == L'\n')) ++j;
                if (j < out.size() && (out[j] == L'}' || out[j] == L']')) continue;
            }
            result.push_back(c);
        }
        return result;
    }

    std::wstring terminal_arguments(std::wstring_view folder, std::wstring_view profile)
    {
        auto escape = [](std::wstring_view value) {
            std::wstring text;
            for (wchar_t c : value)
            {
                if (c == L';') text += L"\\;";
                else text.push_back(c);
            }
            return text;
        };
        std::wstring dir = escape(folder);
        if (!dir.empty() && dir.back() == L'\\') dir += L'.'; // "C:\" would end in \" (an escaped quote)
        std::wstring args;
        if (!profile.empty()) args = L"-p \"" + escape(profile) + L"\" ";
        args += L"-d \"" + dir + L"\"";
        return args;
    }
}
