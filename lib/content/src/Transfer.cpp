// SPDX-License-Identifier: MIT
#include "Transfer.h"

#include "Base.h"

#include <algorithm>
#include <map>
#include <optional>
#include <set>
#include <vector>

namespace cm::content
{

namespace
{

struct NoCase
{
    bool operator()(std::string const& a, std::string const& b) const { return sqlite3_stricmp(a.c_str(), b.c_str()) < 0; }
};

bool same(std::string const& a, std::string const& b)
{
    return sqlite3_stricmp(a.c_str(), b.c_str()) == 0;
}

std::string quoted_name(std::string const& name)
{
    std::string text = "\"";
    for (char const c : name)
        text.append(c == '"' ? 2 : 1, c);
    return text + '"';
}

struct Column
{
    std::string name, type;
    bool required = false; // NOT NULL
    bool has_default = false;
    bool key = false;
};

struct Step
{
    std::string action, table, name, new_name;
};

// What happened to a table since: its name now, and those of its columns.
struct Fate
{
    std::string name;
    bool dropped = false;
    std::map<std::string, std::string, NoCase> renamed; // old name -> name now
    std::set<std::string, NoCase> dropped_columns;      // old names
};

class Transfer
{
public:
    Transfer(std::string version_table, std::function<void(std::string const&)> const& say) : m_version_table{std::move(version_table)}, m_say{say} {}

    cm::expected<std::uint64_t, std::string> run(std::filesystem::path const& old, std::string const& old_schema, std::filesystem::path const& fresh)
    {
        if (!m_base.open(fresh, SQLITE_OPEN_READWRITE) || !m_base.run("ATTACH DATABASE ? AS old", {utf8(old)}))
            return failed("open");
        // From here to the end, nobody else reads or writes the old one: what they would write would be lost.
        sqlite3_busy_timeout(m_base.get(), 1000);
        if (m_base.text("PRAGMA old.journal_mode = DELETE") != "delete" || !m_base.execute("PRAGMA old.locking_mode = EXCLUSIVE; BEGIN EXCLUSIVE"))
            return cm::unexpected(utf8(old) + " cannot be updated: another program uses it. Is a server still running?");

        if (auto error = read_steps(old_schema); !error.empty())
            return cm::unexpected(std::move(error));

        std::vector<std::string> tables;
        if (!m_base.run("SELECT name FROM old.sqlite_master WHERE type = 'table'", {}, [&](sqlite3_stmt* row) { tables.push_back(text_of(row, 0)); }))
            return failed("read");
        std::uint64_t rows = 0;
        for (auto const& table : tables)
        {
            if (same(table, m_version_table) || table.starts_with("sqlite_") || table.starts_with("content_"))
                continue;
            auto const done = copy(table);
            if (!done)
                return done;
            rows += *done;
        }
        if (!m_base.execute("COMMIT"))
            return failed("written");
        add_objects();
        if (auto const check = m_base.text("PRAGMA main.quick_check(1)"); check != "ok")
            return cm::unexpected("The new database is not good: " + check.value_or(m_base.error()) + ".");
        return rows;
    }

private:
    [[nodiscard]] cm::unexpected<std::string> failed(std::string const& what) const { return cm::unexpected("It cannot be " + what + ": " + m_base.error() + "."); }

    std::string read_steps(std::string const& old_schema)
    {
        auto const position = m_base.text("SELECT position FROM main.content_history WHERE action = 'version' AND name = ?", {old_schema});
        if (!position)
            return "Its version is " + old_schema + ", and this program does not know how to update it. Was it used by a later version of this program?";
        if (!m_base.run("SELECT action, tbl, name, new_name FROM main.content_history WHERE position > CAST(? AS INTEGER) ORDER BY position", {*position},
                [&](sqlite3_stmt* row) { m_steps.push_back({text_of(row, 0), text_of(row, 1), text_of(row, 2), text_of(row, 3)}); }))
            return m_base.error();
        return {};
    }

    [[nodiscard]] Fate fate_of(std::string const& table, std::vector<Column> const& columns) const
    {
        Fate fate{.name = table, .dropped = false, .renamed = {}, .dropped_columns = {}};
        for (auto const& column : columns)
            fate.renamed[column.name] = column.name;
        for (auto const& step : m_steps)
        {
            if (!same(step.table, fate.name))
                continue;
            if (step.action == "drop_table")
            {
                fate.dropped = true;
                return fate;
            }
            if (step.action == "rename_table")
                fate.name = step.new_name;
            for (auto& [old_name, name] : fate.renamed)
                if (same(name, step.name) && !fate.dropped_columns.contains(old_name))
                {
                    if (step.action == "rename_column")
                        name = step.new_name;
                    else if (step.action == "drop_column")
                        fate.dropped_columns.insert(old_name);
                    break;
                }
        }
        return fate;
    }

    std::vector<Column> columns_of(std::string const& schema, std::string const& table)
    {
        std::vector<Column> columns;
        static_cast<void>(m_base.run("PRAGMA " + schema + ".table_info(" + quoted_name(table) + ")", {}, [&](sqlite3_stmt* row) {
            columns.push_back({text_of(row, 1), text_of(row, 2), sqlite3_column_int(row, 3) != 0, sqlite3_column_type(row, 4) != SQLITE_NULL, sqlite3_column_int(row, 5) != 0});
        }));
        return columns;
    }

    cm::expected<std::uint64_t, std::string> copy(std::string const& table)
    {
        auto const old_columns = columns_of("old", table);
        auto const fate = fate_of(table, old_columns);
        if (fate.dropped)
            return std::uint64_t{0};
        auto const target = "main." + quoted_name(fate.name);
        auto columns = columns_of("main", fate.name);
        if (columns.empty()) // the user made it, or a module
        {
            auto const made = m_base.text("SELECT sql FROM old.sqlite_master WHERE type = 'table' AND name = ?", {table});
            if (!made || !m_base.execute(made->c_str()))
                return failed("written (" + table + ")");
            columns = old_columns;
            m_added.insert(table);
        }

        std::string names, values;
        auto const add = [&](std::string const& name, std::string const& value) {
            names += (names.empty() ? "" : ", ") + quoted_name(name);
            values += (values.empty() ? "" : ", ") + value;
        };
        // As MySQL does for a column that must have a value.
        auto const zero = [](Column const& column) {
            auto type = column.type;
            std::ranges::transform(type, type.begin(), [](char c) { return c >= 'a' && c <= 'z' ? static_cast<char>(c - 32) : c; });
            auto const has = [&](char const* part) { return type.find(part) != std::string::npos; };
            return std::string{has("INT") || has("REAL") || has("FLOA") || has("DOUB") || has("DEC") || has("NUM") ? "0" : "''"};
        };
        std::set<std::string, NoCase> given;
        for (auto const& old_column : old_columns)
        {
            if (fate.dropped_columns.contains(old_column.name))
                continue;
            auto const& name = fate.renamed.at(old_column.name);
            auto const found = std::ranges::find_if(columns, [&](Column const& column) { return same(column.name, name); });
            auto const value = "o." + quoted_name(old_column.name);
            if (found == columns.end())
            {
                if (!m_base.run("ALTER TABLE " + target + " ADD COLUMN " + quoted_name(name) + " " + old_column.type))
                    return failed("written (" + table + "." + name + ")");
                m_say("The column " + table + "." + name + " is not one of this program: it is kept.");
                add(name, value);
            }
            else
                add(found->name, found->required && !found->key ? "ifnull(" + value + ", " + zero(*found) + ")" : value);
            given.insert(name);
        }
        for (auto const& column : columns)
            if (column.required && !column.has_default && !column.key && !given.contains(column.name))
                add(column.name, zero(column));

        auto const source = "old." + quoted_name(table);
        if (!names.empty() && (!m_base.run("DELETE FROM " + target) || !m_base.run("INSERT INTO " + target + " (" + names + ") SELECT " + values + " FROM " + source + " AS o")))
            return failed("written (" + table + ")");
        auto const before = m_base.text("SELECT count(*) FROM " + source);
        auto const after = m_base.text("SELECT count(*) FROM " + target);
        if (!before || before != after)
            return cm::unexpected("The table " + table + " has " + before.value_or("?") + " rows, and only " + after.value_or("?") + " could be copied.");
        // The next number that SQLite gives must not be one that was used already.
        if (m_base.text("SELECT count(*) FROM old.sqlite_master WHERE name = 'sqlite_sequence'") == "1" && m_base.text("SELECT count(*) FROM main.sqlite_master WHERE name = 'sqlite_sequence'") == "1")
            if (auto const used = m_base.text("SELECT seq FROM old.sqlite_sequence WHERE name = ?", {table}))
                if (!m_base.run("DELETE FROM main.sqlite_sequence WHERE name = ?", {fate.name})
                    || !m_base.run("INSERT INTO main.sqlite_sequence (name, seq) VALUES (?, CAST(? AS INTEGER))", {fate.name, *used}))
                    return failed("written (" + table + ")");
        return std::stoull(*before);
    }

    // The indexes of the tables that were added, and the triggers and the views of the user. None of them has data.
    void add_objects()
    {
        std::vector<std::pair<std::string, std::string>> objects;
        static_cast<void>(m_base.run("SELECT type, name, tbl_name, sql FROM old.sqlite_master WHERE type <> 'table' AND sql IS NOT NULL ORDER BY type = 'trigger'", {}, [&](sqlite3_stmt* row) {
            if (text_of(row, 0) != "index" || m_added.contains(text_of(row, 2)))
                objects.emplace_back(text_of(row, 1), text_of(row, 3));
        }));
        for (auto const& [name, sql] : objects)
            if (!m_base.execute(sql.c_str()))
                m_say(name + " could not be made again: " + m_base.error() + ". The data is there.");
    }

    std::string m_version_table;
    std::function<void(std::string const&)> const& m_say;
    Base m_base;
    std::vector<Step> m_steps;
    std::set<std::string, NoCase> m_added;
};

} // namespace

cm::expected<std::uint64_t, std::string> transfer(std::filesystem::path const& old, std::string const& old_schema, std::filesystem::path const& fresh,
    std::string const& version_table, std::function<void(std::string const&)> const& say)
{
    return Transfer{version_table, say}.run(old, old_schema, fresh);
}

} // namespace cm::content
