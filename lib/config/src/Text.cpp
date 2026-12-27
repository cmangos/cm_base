// SPDX-License-Identifier: MIT
#include "Text.h"

#include <algorithm>
#include <cstdlib>

namespace cm::config
{

namespace
{

constexpr std::string_view spaces = " \t\r\n\v\f";

// Takes the first line out of `text`, without its end.
std::string_view next_line(std::string_view& text)
{
    auto const end = text.find('\n');
    auto line = text.substr(0, end);
    text.remove_prefix(end == std::string_view::npos ? text.size() : end + 1);
    if (line.ends_with('\r'))
        line.remove_suffix(1);
    return line;
}

// "#    Name": a word alone, a little inside. Empty for any other line.
std::string_view title(std::string_view line)
{
    if (!line.starts_with('#'))
        return {};
    auto const start = line.find_first_not_of(" \t", 1);
    auto const word = trim(line.substr(1));
    return start == std::string_view::npos || start > 7 || word.find_first_of(" \t#") != std::string_view::npos ? std::string_view{} : word;
}

// "Name = value", and "# Name = value" too: an example that is not used.
std::string_view setting_name(std::string_view line)
{
    line = trim(line);
    if (line.starts_with('#'))
        line = trim(line.substr(1));
    auto const equals = line.find('=');
    auto const name = equals == std::string_view::npos ? std::string_view{} : trim(line.substr(0, equals));
    return name.find_first_of(" \t#") == std::string_view::npos ? name : std::string_view{};
}

// The comment just above a setting, or above those that are together with it.
std::string explain_above(std::string_view documentation, std::string_view wanted)
{
    std::vector<std::string_view> above;
    bool found = false;
    while (!found && !documentation.empty())
    {
        auto const line = next_line(documentation);
        found = !line.starts_with('#') && lower(setting_name(line)) == wanted;
        if (!found)
            above.push_back(line);
    }
    if (!found)
        return {};

    if (!above.empty() && trim(above.back()).empty())
        above.pop_back();
    else
        while (!above.empty() && !above.back().starts_with('#') && !setting_name(above.back()).empty())
            above.pop_back();
    auto first = above.size();
    while (first > 0 && above[first - 1].starts_with('#') && !above[first - 1].starts_with("##"))
        --first;
    while (first < above.size() && trim(above[first].substr(1)).empty())
        ++first;
    std::string out;
    for (; first < above.size(); ++first)
    {
        auto line = above[first].substr(1);
        if (line.starts_with(' '))
            line.remove_prefix(1);
        out.append("    ").append(line).append("\n");
    }
    return out;
}

} // namespace

std::string lower(std::string_view text)
{
    std::string out{text};
    std::ranges::transform(out, out.begin(), [](char c) { return c >= 'A' && c <= 'Z' ? static_cast<char>(c - 'A' + 'a') : c; });
    return out;
}

std::string_view trim(std::string_view text) noexcept
{
    auto const first = text.find_first_not_of(spaces);
    return first == std::string_view::npos ? std::string_view{} : text.substr(first, text.find_last_not_of(spaces) - first + 1);
}

std::string_view clean_value(std::string_view text) noexcept
{
    text = trim(text);
    while (text.starts_with('"'))
        text.remove_prefix(1);
    while (text.ends_with('"'))
        text.remove_suffix(1);
    return text;
}

bool is_number(std::string_view text)
{
    std::string const copy{text};
    char* end = nullptr;
    std::strtod(copy.c_str(), &end);
    return !copy.empty() && end == copy.c_str() + copy.size();
}

std::optional<std::string> as_number(std::string_view text)
{
    auto const word = lower(text);
    if (word == "true" || word == "yes" || word == "on")
        return "1";
    if (word == "false" || word == "no" || word == "off")
        return "0";
    auto const sign = text.starts_with('-') || text.starts_with('+') ? std::size_t{1} : std::size_t{0};
    auto const is_digit = [&](std::size_t at) { return at < text.size() && text[at] >= '0' && text[at] <= '9'; };
    auto out = std::string{text};
    if (!is_digit(sign))
    {
        if (sign >= text.size() || text[sign] != '.' || !is_digit(sign + 1))
            return std::nullopt;
        out.insert(sign, "0"); // .5
    }
    auto const value = std::strtod(out.c_str(), nullptr);
    return value >= -2147483648.0 && value <= 2147483647.0 ? std::optional{out} : std::nullopt;
}

Parsed parse(std::string_view text)
{
    if (text.starts_with("\xEF\xBB\xBF")) // the mark that some editors of Windows put first
        text.remove_prefix(3);
    Parsed out;
    for (std::size_t number = 1; !text.empty(); ++number)
    {
        auto const line = trim(next_line(text));
        if (line.empty() || line.front() == '#' || line.front() == '[')
            continue;
        auto const equals = line.find('=');
        auto const name = trim(line.substr(0, equals));
        if (equals == std::string_view::npos || name.empty() || line.find('\0') != std::string_view::npos)
        {
            out.wrong.push_back({number, std::string{line}});
            continue;
        }
        auto const value = trim(line.substr(equals + 1));
        out.entries.push_back({std::string{name}, std::string{clean_value(value)}, value.starts_with('"')});
    }
    return out;
}

Entry const* find_entry(std::vector<Entry> const& entries, std::string_view name)
{
    auto const wanted = lower(name);
    auto const found = std::find_if(entries.rbegin(), entries.rend(), [&](Entry const& entry) { return lower(entry.name) == wanted; });
    return found == entries.rend() ? nullptr : &*found;
}

std::string explain(std::string_view documentation, std::string_view name)
{
    if (name.empty())
        return {};
    auto const wanted = lower(name);
    auto const whole = documentation;
    while (!documentation.empty() && lower(title(next_line(documentation))) != wanted)
        ;
    std::string out;
    while (!documentation.empty())
    {
        auto const line = next_line(documentation);
        if (!line.starts_with('#') || line.starts_with("##") || trim(line.substr(1)).empty())
            break;
        if (!title(line).empty())
        {
            if (out.empty())
                continue; // another name with the same explanation
            break;
        }
        // Its own alignment is kept: a text begins at the ninth column
        out.append("    ").append(line.substr(std::min(line.find_first_not_of(' ', 1), std::size_t{9}))).append("\n");
    }
    return out.empty() ? explain_above(whole, wanted) : out;
}

bool is_example(std::string_view documentation, std::string_view name)
{
    auto const wanted = lower(name);
    while (!documentation.empty())
        if (auto const line = next_line(documentation); line.starts_with('#') && lower(setting_name(line)) == wanted)
            return true;
    return false;
}

} // namespace cm::config
