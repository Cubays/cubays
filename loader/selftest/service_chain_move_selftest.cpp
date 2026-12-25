// Offline selftest for the order of the inserts (service_chain_move_logic.h): what one move does to the others, and every
// order reached from every order. No Cubase.
#include <algorithm>
#include <cstdio>
#include <vector>
#include "service_chain_move_logic.h"

using namespace cucu::service::chain::logic;

static int g_fail = 0, g_run = 0;
#define CHECK(c) do { ++g_run; if (!(c)) { ++g_fail; std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); } } while (0)

static void testOneMove()
{
    CHECK((afterMove({ 1, 2, 0, 0 }, 0, 2) == Rack{ 0, 2, 1, 0 }));       // an empty target
    CHECK((afterMove({ 1, 2, 3, 0 }, 0, 1) == Rack{ 0, 1, 2, 3 }));       // the others move down to the next empty slot
    CHECK((afterMove({ 1, 2, 0, 3 }, 3, 0) == Rack{ 3, 1, 2, 0 }));       // not further than that
    CHECK((afterMove({ 1, 2, 3, 4 }, 3, 1) == Rack{ 1, 4, 2, 3 }));       // the gap it leaves is the next empty one
    CHECK((afterMove({ 1, 2, 3, 4 }, 0, 2) == Rack{ 2, 3, 1, 4 }));       // none below: they move up
    CHECK((afterMove({ 1, 0, 3, 4 }, 2, 3) == Rack{ 1, 0, 4, 3 }));
    CHECK((afterMove({ 1, 2 }, 0, 0) == Rack{ 1, 2 }));
    CHECK((afterMove({ 0, 2 }, 0, 1) == Rack{ 0, 2 }));
    CHECK((afterMove({ 1, 2 }, 0, 2) == Rack{ 1, 2 }) && (afterMove({ 1, 2 }, -1, 0) == Rack{ 1, 2 }));
}

static void testSets()
{
    CHECK(sameSet({ 1, 0, 2 }, { 2, 1, 0 }));
    CHECK(!sameSet({ 1, 0, 2 }, { 2, 1 }) && !sameSet({ 1, 0, 2 }, { 2, 0, 0 }) && !sameSet({ 1, 0, 2 }, { 1, 3, 0 }));
    CHECK(!sameSet({ 1, 1, 0 }, { 1, 0, 1 }));
    CHECK(sameSet({}, {}));
}

// Every order of `plugins` plug-ins in `slots` slots from every other one.
static void testAll(int slots, int plugins)
{
    Rack first(static_cast<size_t>(slots), 0);
    for (int i = 0; i < plugins; ++i) first[i] = static_cast<uint64_t>(i + 1);
    std::sort(first.begin(), first.end());
    std::vector<Rack> all;
    do all.push_back(first); while (std::next_permutation(first.begin(), first.end()));
    bool reached = true, small = true, intoEmpty = true;
    for (const Rack& from : all)
        for (const Rack& to : all) {
            Rack r = from;
            int wrong = 0;
            for (int i = 0; i < slots; ++i) wrong += from[i] && from[i] != to[i];
            const auto moves = planMoves(from, to);
            for (const SlotMove& m : moves) {
                if (plugins < slots && r[m.to]) intoEmpty = false;
                r = afterMove(r, m.from, m.to);
            }
            reached = reached && r == to;
            // one for each plug-in that has to go somewhere, and one more for each pair at most that changes places
            small = small && static_cast<int>(moves.size()) <= (plugins < slots ? wrong + wrong / 2 : std::max(0, plugins - 1));
        }
    CHECK(reached);
    CHECK(small);
    CHECK(intoEmpty);
}

int main()
{
    testOneMove();
    testSets();
    for (int slots = 1; slots <= 5; ++slots)
        for (int plugins = 0; plugins <= slots; ++plugins) testAll(slots, plugins);
    std::printf("cubays.exp.chain move selftest: %d checks, %d failed\n", g_run, g_fail);
    return g_fail ? 1 : 0;
}
