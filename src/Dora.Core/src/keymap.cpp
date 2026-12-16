#include "dora/core/keymap.h"

#include <algorithm>
#include <cwchar>

namespace dora::core
{
    namespace
    {
        const std::vector<KeyChord> none;

        std::vector<std::wstring_view> split(std::wstring_view text, wchar_t separator)
        {
            std::vector<std::wstring_view> parts;
            while (true)
            {
                const auto pos = text.find(separator);
                parts.push_back(text.substr(0, pos));
                if (pos == std::wstring_view::npos) break;
                text.remove_prefix(pos + 1);
            }
            return parts;
        }

        std::optional<KeyChord> parse_chord(std::wstring_view text)
        {
            const auto colon = text.find(L':');
            if (colon == std::wstring_view::npos || colon == 0 || colon + 1 >= text.size()) return std::nullopt;
            const std::wstring mods{ text.substr(0, colon) };
            const std::wstring key{ text.substr(colon + 1) };
            wchar_t* end = nullptr;
            const auto m = std::wcstoul(mods.c_str(), &end, 10);
            if (*end || m > 7) return std::nullopt;
            const auto k = std::wcstoul(key.c_str(), &end, 10);
            if (*end || k == 0 || k > 255) return std::nullopt;
            return KeyChord{ static_cast<std::uint32_t>(k), static_cast<std::uint32_t>(m) };
        }
    }

    Keymap::Keymap(Bindings defaults) : m_defaults(std::move(defaults)), m_bindings(m_defaults) {}

    const std::vector<KeyChord>& Keymap::chords(std::wstring_view command) const
    {
        auto it = m_bindings.find(std::wstring{ command });
        return it == m_bindings.end() ? none : it->second;
    }

    std::optional<std::wstring> Keymap::command_for(KeyChord chord) const
    {
        for (const auto& [command, chords] : m_bindings)
        {
            if (std::find(chords.begin(), chords.end(), chord) != chords.end()) return command;
        }
        return std::nullopt;
    }

    std::optional<std::wstring> Keymap::assign(std::wstring const& command, std::optional<KeyChord> chord)
    {
        if (!m_bindings.contains(command)) return std::nullopt;
        std::optional<std::wstring> previous_owner;
        if (chord)
        {
            for (auto& [other, chords] : m_bindings)
            {
                if (other == command) continue;
                const auto before = chords.size();
                std::erase(chords, *chord);
                if (chords.size() != before) previous_owner = other;
            }
            m_bindings[command] = { *chord };
        }
        else m_bindings[command].clear();
        return previous_owner;
    }

    std::optional<std::wstring> Keymap::assign_at(std::wstring const& command, std::size_t index, std::optional<KeyChord> chord)
    {
        auto it = m_bindings.find(command);
        if (it == m_bindings.end()) return std::nullopt;
        auto& chords = it->second;
        if (!chord)
        {
            if (index < chords.size()) chords.erase(chords.begin() + static_cast<std::ptrdiff_t>(index));
            return std::nullopt;
        }
        std::optional<std::wstring> previous_owner;
        for (auto& [other, other_chords] : m_bindings)
        {
            if (other == command) continue;
            const auto before = other_chords.size();
            std::erase(other_chords, *chord);
            if (other_chords.size() != before) previous_owner = other;
        }
        // Already one of this command's keys: nothing to add twice.
        const auto existing = std::find(chords.begin(), chords.end(), *chord);
        if (existing != chords.end())
        {
            if (index < chords.size() && existing - chords.begin() != static_cast<std::ptrdiff_t>(index))
                chords.erase(chords.begin() + static_cast<std::ptrdiff_t>(index)); // the slot being changed goes
            return previous_owner;
        }
        if (index < chords.size()) chords[index] = *chord;
        else chords.push_back(*chord);
        return previous_owner;
    }

    void Keymap::reset() { m_bindings = m_defaults; }

    std::wstring Keymap::serialize_changes() const
    {
        std::wstring out;
        for (const auto& [command, chords] : m_bindings)
        {
            auto it = m_defaults.find(command);
            if (it != m_defaults.end() && it->second == chords) continue;
            if (!out.empty()) out += L';';
            out += command + L'=';
            for (std::size_t i = 0; i < chords.size(); ++i)
            {
                if (i) out += L',';
                out += std::to_wstring(chords[i].modifiers) + L':' + std::to_wstring(chords[i].key);
            }
        }
        return out;
    }

    void Keymap::apply_changes(std::wstring_view text)
    {
        if (text.empty()) return;
        for (auto entry : split(text, L';'))
        {
            const auto equals = entry.find(L'=');
            if (equals == std::wstring_view::npos) continue;
            const std::wstring command{ entry.substr(0, equals) };
            if (!m_bindings.contains(command)) continue;
            std::vector<KeyChord> chords;
            const auto list = entry.substr(equals + 1);
            if (!list.empty())
            {
                for (auto part : split(list, L','))
                {
                    if (auto chord = parse_chord(part)) chords.push_back(*chord);
                }
            }
            // A chord taken by this command is taken away from any other (the saved text wins).
            for (const auto& chord : chords)
            {
                for (auto& [other, other_chords] : m_bindings)
                {
                    if (other != command) std::erase(other_chords, chord);
                }
            }
            m_bindings[command] = std::move(chords);
        }
    }
}
