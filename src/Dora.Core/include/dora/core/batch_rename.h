#pragma once

#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <utility>
#include <vector>

namespace dora::core
{
    enum class RenameMode : std::uint8_t
    {
        Replace, // find -> replace in each name
        Number,  // a pattern with {n}, numbered in the given order
    };

    struct RenameRule
    {
        RenameMode mode = RenameMode::Replace;
        // Replace
        std::wstring find;
        std::wstring replace;
        bool match_case = false;
        bool regex = false;             // ECMAScript; $1... in `replace`
        bool include_extension = false; // else only the part before the extension changes
        // Number: {n} is where the number goes (at the end after a space when missing).
        // The extension is kept.
        std::wstring pattern;
        std::int64_t start = 1;
    };

    struct RenameItem
    {
        std::wstring name;
        bool folder = false; // folders have no extension: the whole name is used
    };

    enum class RenameProblem : std::uint8_t
    {
        None,
        Empty,
        InvalidCharacter,   // \ / : * ? " < > | or a control character
        TrailingSpaceOrDot, // Windows would drop them
        Reserved,           // CON, NUL, COM1...
        TooLong,            // over 255 characters
        Duplicate,          // two items would get the same name
        Exists,             // another item in the folder already has it
    };

    struct RenamePreview
    {
        std::wstring old_name;
        std::wstring new_name;
        RenameProblem problem = RenameProblem::None;
        bool changed() const { return old_name != new_name; } // case-only changes count
    };

    struct RenamePreviewResult
    {
        std::vector<RenamePreview> rows; // same order as the items
        bool pattern_error = false;      // the regular expression is not valid (rows unchanged)
        std::size_t changes = 0;
        std::size_t problems = 0;
    };

    // What the rule makes of each item. `others` are the names in the folder that are not being
    // renamed (to find clashes). Names compare ignoring case, as on Windows.
    RenamePreviewResult preview_renames(std::span<const RenameItem> items, RenameRule const& rule,
                                        std::span<const std::wstring> others);

    // The renames to do, in order, for rows without problems: (from, to) names. Where a new name
    // is another item's current name (a swap, a shift), that item goes through a temporary name
    // first, so no step ever lands on a name still in use.
    std::vector<std::pair<std::wstring, std::wstring>> rename_steps(std::span<const RenamePreview> rows);

    // Why a name can't be used (None when it can). Used for single renames too.
    RenameProblem check_name(std::wstring const& name);
}
