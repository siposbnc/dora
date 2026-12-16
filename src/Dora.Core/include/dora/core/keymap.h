#pragma once

#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace dora::core
{
    // One key with modifiers. `key` is a Windows virtual-key code (VK_*), so a binding means the
    // same physical key whatever the keyboard layout prints on it.
    struct KeyChord
    {
        enum Modifier : std::uint32_t
        {
            Ctrl = 1,
            Shift = 2,
            Alt = 4,
        };
        std::uint32_t key = 0;
        std::uint32_t modifiers = 0;

        friend bool operator==(const KeyChord&, const KeyChord&) = default;
        friend auto operator<=>(const KeyChord&, const KeyChord&) = default;
    };

    // Which keys run which command. Commands are named by stable ids ("tab.close"); every command
    // can have any number of chords, or none. Only differences from the defaults are saved.
    class Keymap
    {
    public:
        using Bindings = std::map<std::wstring, std::vector<KeyChord>>;

        explicit Keymap(Bindings defaults = {});

        const std::vector<KeyChord>& chords(std::wstring_view command) const;
        // The command a chord runs, if any.
        std::optional<std::wstring> command_for(KeyChord chord) const;

        // Gives `command` exactly this chord (or none, when `chord` is empty). A chord can run one
        // command only: another command that had it loses it; its id is returned.
        std::optional<std::wstring> assign(std::wstring const& command, std::optional<KeyChord> chord);
        // One of a command's chords: replaces chord `index` (or adds one when index == count), or
        // removes it when `chord` is empty. Same rule: another command that had the chord loses it.
        std::optional<std::wstring> assign_at(std::wstring const& command, std::size_t index, std::optional<KeyChord> chord);
        void reset(); // back to the defaults

        const Bindings& bindings() const noexcept { return m_bindings; }
        const Bindings& defaults() const noexcept { return m_defaults; }

        // "tab.close=1:87,1:115;split.close=" : only commands whose chords differ from the
        // defaults (an empty list means "none"). Unknown commands and broken parts are ignored.
        std::wstring serialize_changes() const;
        void apply_changes(std::wstring_view text);

    private:
        Bindings m_defaults;
        Bindings m_bindings;
    };
}
