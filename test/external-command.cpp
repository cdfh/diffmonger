// Checks that a command run through ssh (design.md §4.15,
// {concept:ssh-args}) runs with exactly the words it was given, whatever
// bytes they hold, as the same command run as it is does.
//
//   external-command-test <the directory of the dummy ssh> [iterations [seed]]
//
// It is the one unit test that runs programs, since what it checks depends
// on them: ExternalCommand::throughSsh()'s argv() is run as diffmonger runs
// it, ssh being the dummy (test/dummy-ssh/ssh), which gives the string ssh
// would send to sh, as sshd gives it to a login shell; and the far side's
// sh, with its printf, decodes the words ({concept:requires-sh}). The
// command is printf '%s\0', which writes each of its arguments followed by
// a NUL. Only this machine's sh is tested, as login shell and as decoder;
// the reading of the string by the other login shells is argued in
// design-rationale.md (“Why commands run through `ssh` are sent this way”).
//
// The words: every byte but NUL, each a word of its own and all in one
// word; and random vectors, half their bytes drawn from those that a
// shell, printf or the encoding treats specially.
//
// Shown to fail (sh being dash), each on a copy
// of src/ExternalCommand.cpp: the script without the x after a word (7 of
// the 203 vectors), and without the one before it (14); % sent as itself
// (201); a backslash sent as itself (203); a single quote sent as itself
// (sh stops at a syntax error, which ends the test). And, with bash as sh
// in a UTF-8 locale, the script without LC_ALL=C (1).

#include "ExternalCommand.hpp"
#include "sysutil-extra.hpp"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <random>
#include <string>
#include <string_view>
#include <vector>

using namespace diffmonger;

namespace {

int failures = 0;

using Words = std::vector<std::string>;

void check(Words const &words)
{
    std::string expected;
    for (auto const &word: words)
        expected += word + '\0';

    Words const print{"printf", R"(%s\0)"};

    for (auto const &command: {ExternalCommand::local(print),
                               ExternalCommand::throughSsh({"-p", "2222", "user@host"}, print)})
    {
        auto const extended = command->extended(words);
        if (systemvp_str(*extended) != expected)
        {
            std::fprintf(stderr, "FAIL: words changed: %s\n", extended->describe().c_str());
            ++failures;
        }
    }
}

}

int main(int argc, char *argv[])
{
    if (argc < 2 || argc > 4 || !std::filesystem::exists(std::filesystem::path(argv[1]) / "ssh"))
    {
        std::fprintf(stderr, "Usage: %s <the directory of the dummy ssh> [iterations [seed]]\n",
                     argv[0]);
        return EXIT_FAILURE;
    }
    int const iterations = argc > 2 ? std::atoi(argv[2]) : 200;
    unsigned long const seed = argc > 3 ? std::strtoul(argv[3], nullptr, 10) : 1;

    char const *const path = std::getenv("PATH");
    ::setenv("PATH", (std::string(argv[1]) + ":" + (path ? path : "/usr/bin:/bin")).c_str(), 1);

    Words each, all{""};
    for (int b = 1; b != 256; ++b)
    {
        each.emplace_back(1, static_cast<char>(b));
        all.front() += static_cast<char>(b);
    }
    check(each);
    check(all);
    check({""});

    std::mt19937_64 rng(seed);
    auto const uniform = [&rng] (size_t const lo, size_t const hi)
    { return std::uniform_int_distribution<size_t>(lo, hi)(rng); };

    constexpr std::string_view special = "'\"\\$`!%-=~*?[]{}()<>|&;#^ \t\n\rx01\xc3\xa9";

    for (int i = 0; i != iterations; ++i)
    {
        Words words(uniform(1, 6));
        for (auto &word: words)
        {
            word.resize(uniform(0, 10));
            std::generate(word.begin(), word.end(), [&]
            {
                return uniform(0, 1) ? special[uniform(0, special.size() - 1)]
                                     : static_cast<char>(uniform(1, 255));
            });
        }
        check(words);
    }

    if (failures != 0)
        return EXIT_FAILURE;
    std::puts("PASS");
    return EXIT_SUCCESS;
}
