// Loads the bundled resources/gameval tables, the copy beside this exe that the
// debugger itself would read, through the real GameVal class.
//
// This checks that the tables load and are the right files. It does not show
// that they are current: an older table that is complete can still pass.
//
// The names below come from the current game cache. When a regenerated table
// moves one of them, check the new value against the game and update it here.
#include "gameval/GameVal.h"
#include "support/Check.h"

#include <Windows.h>

#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

namespace
{

using nxtdbg::gameval::GameVal;

struct TableCase
{
    const char *kind;   // the name GameVal is asked for
    const char *file;   // the table it must load
};

// Every table GameVal can reach, except component (it has no ListIds).
constexpr TableCase kTables[] = {
    { "item",   "obj"        }, { "sprite", "graphic"   }, { "varp",   "var_player" },
    { "if",     "interface"  }, { "npc",    "npc"       }, { "loc",    "loc"        },
    { "varbit", "varbit"     }, { "struct", "struct"    }, { "enum",   "enum"       },
    { "param",  "param"      }, { "inv",    "inv"       }, { "seq",    "seq"        },
    { "model",  "model"      }, { "dbrow",  "dbrow"     }, { "quest",  "quest"      },
    { "varc",   "var_client" },
};

GameVal LoadedGameVal()
{
    GameVal g;
    g.Init();
    return g;
}

// The text of a table file; empty when it is missing.
std::string TableText(const std::string &table)
{
    char        exe[MAX_PATH] = {};
    const DWORD n             = GetModuleFileNameA(nullptr, exe, MAX_PATH);
    std::string dir(exe, n);
    dir.resize(dir.find_last_of('\\') + 1);
    std::ifstream     f(dir + "resources\\gameval\\" + table + ".json", std::ios::binary);
    return std::string((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
}

// The "count" a table declares; -1 when the field is missing.
long long DeclaredCount(const std::string &text)
{
    constexpr char kKey[] = "\"count\":";
    const size_t   at     = text.find(kKey);
    return at == std::string::npos ? -1
                                   : std::strtoll(text.c_str() + at + std::strlen(kKey), nullptr, 10);
}

// The "type" a table declares; empty when the field is missing.
std::string DeclaredType(const std::string &text)
{
    constexpr char kKey[] = "\"type\": \"";
    const size_t   at     = text.find(kKey);
    if (at == std::string::npos)
    {
        return {};
    }
    const size_t begin = at + std::strlen(kKey);
    return text.substr(begin, text.find('"', begin) - begin);
}

// Checks that the file holds the table it is named after, so one table copied
// over another fails, and returns the entry count it declares.
long long CheckTableHeader(const char *file)
{
    const std::string text     = TableText(file);
    const long long   declared = DeclaredCount(text);
    test::CheckStr((std::string("  type: ") + file).c_str(), DeclaredType(text).c_str(), file);
    test::CheckTrue((std::string("  has entries: ") + file).c_str(), declared > 0);
    return declared;
}

void CheckName(const char *what, const char *got, const char *want)
{
    test::CheckStr(what, got ? got : "(no name)", want);
}

void TestEveryEntryLoads()
{
    GameVal g = LoadedGameVal();
    for (const TableCase &t : kTables)
    {
        std::vector<int> ids;
        g.ListIds(t.kind, ids);
        const long long declared = CheckTableHeader(t.file);
        test::CheckEq((std::string("  entries loaded: ") + t.file).c_str(),
                      static_cast<long long>(ids.size()), declared);
    }
    // Every component name is INTERFACE__COMPONENT, so "__" matches them all.
    std::vector<GameVal::Match> none;
    const long long declared = CheckTableHeader("component");
    test::CheckEq("  entries loaded: component",
                  static_cast<long long>(g.Search("component", "__", false, 0, none)), declared);
}

void TestKnownNames()
{
    GameVal g = LoadedGameVal();
    CheckName("  component 1477:408", g.ComponentName(1477, 408),
              "TOPLEVEL_V2__CHEEVO_PATHS_WINDOW_CLOSE_BUTTON");
    CheckName("  component 1477:409", g.ComponentName(1477, 409), "TOPLEVEL_V2__EMOTES_WINDOW");
    CheckName("  interface 1477", g.NameForCacheType("if", 1477), "TOPLEVEL_V2");
    CheckName("  item 995", g.NameForCacheType("item", 995), "COINS");
    CheckName("  loc 3", g.NameForCacheType("loc", 3), "MCANNONDOOR");
    // The varp and varbit files are two halves of one cache table: a wrong split
    // point shifts every varbit id.
    CheckName("  varp 0", g.NameForCacheType("varp", 0), "LASTCASTSPELL");
    CheckName("  varbit 0", g.NameForCacheType("varbit", 0), "ZAROS_SPELLBOOK");
    CheckName("  varbit 5000", g.NameForCacheType("varbit", 5000), "DUEL3_WORNSLOTS");
}

void TestNameToId()
{
    GameVal                     g = LoadedGameVal();
    std::vector<GameVal::Match> hits;
    const size_t total = g.Search("component", "toplevel_v2__emotes_window", true, 10, hits);
    test::CheckEq("  one exact match", static_cast<long long>(total), 1);
    test::CheckEq("  its id is 1477:409", hits.empty() ? -1 : hits.front().id,
                  (1477 << 16) | 409);
}

}   // namespace

int main()
{
    return test::RunTests({
        { "every entry of every reachable table loads", TestEveryEntryLoads },
        { "known names", TestKnownNames },
        { "name to id", TestNameToId },
    });
}
