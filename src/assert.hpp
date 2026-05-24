#ifndef SRC_ASSERT_HPP
#define SRC_ASSERT_HPP

#include <stdexcept>
#include <string>

namespace diffmonger {

/**
 * Like assert(), but runs in release mode.
 * Useful for integration tests, which run in release mode for speed,
 * but that should have assertions checked.
 */
inline void always_assert(bool const condition, auto &&str)
{
    if (!condition)
        throw std::logic_error(std::string("Assertion failed: ").append(str));
}

}

#endif
