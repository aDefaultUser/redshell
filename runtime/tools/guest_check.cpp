// Links every lifted function and validates the dispatch table.
#include <cstdio>

#include "functions.h"

int main() {
    redshell::guest::register_functions();
    const auto table = redshell::function_table();
    for (size_t i = 1; i < table.size(); ++i) {
        if (table[i - 1].address >= table[i].address) {
            std::fprintf(stderr, "dispatch table is not sorted at %08X\n", table[i].address);
            return 1;
        }
    }
    for (const auto& entry : table) {
        if (redshell::find_function(entry.address) != entry.function) {
            std::fprintf(stderr, "lookup failed for %08X\n", entry.address);
            return 1;
        }
    }
    std::printf("%zu lifted functions linked, %08X..%08X, dispatch table OK\n", table.size(), table.front().address,
                table.back().address);
    return 0;
}
