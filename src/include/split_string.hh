#pragma once

#include <ranges>
#include <string_view>
#include <vector>

/// The parts of a text, split at each delimiter. Views into the text
inline std::vector<std::string_view>
SplitString(std::string_view text, char delimiter)
{
    std::vector<std::string_view> out;
    for (auto part : std::views::split(text, delimiter))
    {
        out.emplace_back(part.begin(), part.end());
    }

    return out;
}

/// The non-empty lines of a text, without the newlines. Views into the text
inline std::vector<std::string_view>
SplitLines(std::string_view text)
{
    std::vector<std::string_view> out;
    for (auto line : std::views::split(text, '\n'))
    {
        if (!line.empty())
        {
            out.emplace_back(line.begin(), line.end());
        }
    }

    return out;
}
