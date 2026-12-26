// SPDX-License-Identifier: MIT
// A database of SQLite whose content is published for a program, the world of a game server for example: downloaded when it is not
// there, replaced as a whole when the program needs another one, and the changes of its user made again in it.
//
//     auto const ready = cm::content::prepare({.database = "world.db", .published_name = "tbc-world",
//         .schema = "s2496_01_mangos_mask_widen", .address = "https://...", .ask = ..., .say = ...});
//     if (!ready)
//         return fail(ready.error());
//
// Or a database whose rows are precious, the characters for example: published empty, and only its tables. When they change, a new one is
// made, everything is copied in it, and the old one is kept. It needs one more table in what is published, content_history (position,
// action, tbl, name, new_name): the versions since the oldest one that can be updated, in order, `version` with its name; and what
// a copy cannot guess, after the version that it changes: rename_table, drop_table, rename_column, drop_column.
//
// Two versions are in the table `db_version`, as the names of two columns: required_<schema>, which must be that of the program, and
// content_<content>. What is published, at `address`, for each schema:
//
//     tbc-world-<schema>.zip     one file, .sqlite or .db
//     tbc-world-<schema>.txt     lines `name = value`: schema, content, date (YYYY-MM-DD), size and sha256 of the zip
//
// The zip stays beside the database, and one that is put there by hand is used without any network.
// A newer content for the same schema is offered once, never taken without an answer.
//
// The database that is replaced is never deleted: world.before-<schema>.db, then world.before-<schema>.1.db... A program that needs
// its version again, after a return to an older one, takes it back.
//
// The changes of the user are files, <folder of the database>/custom/<kind>/*.sql, kept in custom.db: see Custom.h.
#pragma once

#include <cm/bytes/Expected.h>

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <optional>
#include <string>
#include <vector>

struct sqlite3;

namespace cm::content
{

enum class Level : unsigned char
{
    info,
    problem,
};

// The same as cm::config::Ask: the number of the choice, from 0; nothing when nobody answers.
using Ask = std::function<std::optional<std::size_t>(std::string const& question, std::vector<std::string> const& choices, std::size_t otherwise)>;

// What the user asks for, to help a server that has a problem.
enum class Action : unsigned char
{
    none,
    update,  // take the newest content, without a question
    repair,  // put a clean one, whatever is there
    restore, // put back the one that was there before the last replacement
};

struct Options
{
    std::filesystem::path database;
    std::string published_name; // tbc-world
    std::string schema;         // that the program needs, without required_
    // The table that has the versions.
    std::string version_table = "db_version";
    // Its rows are kept, and it has no content: neither an update nor a change of the user is looked for.
    bool keep_rows = false;
    // Where the files are published, http or https. Empty: nothing is ever downloaded.
    std::string address{};
    // What the database is for people, and the name of the folder of the changes: custom/world.
    std::string kind = "world";
    Action action = Action::none;
    // How people ask for an action, before its name: "mangosd --world".
    std::string command{};
    // The functions that the SQL of the changes may use.
    std::function<bool(sqlite3*)> add_functions{};
    Ask ask{};
    // Lines for people, as things happen.
    std::function<void(Level, std::string const&)> say{};
    // How much is downloaded: called often.
    std::function<void(std::uint64_t done, std::uint64_t total)> progress{};
    // To look for a newer content when everything is ready: a server that starts does not wait longer for the answer. (The search of
    // the address by the system, when the network is broken, has its own limit.)
    std::chrono::milliseconds look_limit{5000};
    // A download stops when nothing comes for this long. It then goes on where it was, after a moment.
    std::chrono::milliseconds silence_limit{30000};
    std::chrono::milliseconds retry_after{2000};
};

// Before the program opens the database. The error is for people, whole; the database that was there is still there then. The changes
// of the user never stop a program: a problem with them is said.
[[nodiscard]] cm::expected<void, std::string> prepare(Options const& options);

// The version of its tables; empty when it is not there, or cannot be read.
[[nodiscard]] std::string schema_of(std::filesystem::path const& database, std::string const& version_table);

// Where everything is, its versions and its problems: lines for people, and for those who help them. Nothing is changed.
[[nodiscard]] std::string describe(Options const& options);

} // namespace cm::content
