// SPDX-License-Identifier: MIT
// The rows of a database, into a new one whose tables have changed.
#pragma once

#include <cm/bytes/Expected.h>

#include <cstdint>
#include <filesystem>
#include <functional>
#include <string>

namespace cm::content
{

// `fresh` is one that was published, with the table that tells what changed since the older versions (Content.h). It gets everything
// that is in `old`: the columns of the same name, or of the name that they have now; and what its user added, tables and columns. The
// rows that were published are replaced. All or nothing. `old` is not changed, and nobody else can use it meanwhile.
[[nodiscard]] cm::expected<std::uint64_t, std::string> transfer(std::filesystem::path const& old, std::string const& old_schema, std::filesystem::path const& fresh,
    std::string const& version_table, std::function<void(std::string const&)> const& say);

} // namespace cm::content
