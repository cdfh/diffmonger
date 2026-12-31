// Checks that deserialisation never trusts a length it has read
// (design.md §3.2, "Malformed id").
//
// Every vector Codec in libs/util reads a count and then that many elements.
// A count larger than the bytes left must throw std::runtime_error, which
// main() reports, and must allocate nothing on its account: a count trusted
// for an allocation throws std::bad_alloc or std::length_error instead.
//
// Shown to fail: with the length check removed
// from Codec<std::vector<T>>, the first "huge count" check aborts the test
// with std::bad_alloc (status 134).
//
// Also checks Deserialiser::finish(): shown to
// fail with finish()'s throw removed. And the length's
// type (Codec's Size: u32 by default, u8 for a slot's name and comment):
// the bytes written, a length too large to encode refused, decodeExactly().
//
// Needs only the headers of libs/util. Built by CMake as serialisation-test.

#include <diffmonger/util/Serialisation.hpp>

#include <cstdio>
#include <cstdlib>
#include <limits>
#include <string>
#include <vector>

using namespace diffmonger::serialisation;

namespace {

int failures = 0;

void check(bool const ok, char const *what)
{
    if (!ok)
    {
        std::fprintf(stderr, "FAIL: %s\n", what);
        ++failures;
    }
}

std::vector<std::byte> encode_count_then(DefaultSize const count,
                                         std::vector<std::byte> const &rest)
{
    std::vector<std::byte> out;
    Serialiser{out}.serialise(count);
    out.insert(out.end(), rest.begin(), rest.end());
    return out;
}

// Deserialises T from bytes; true if and only if it threw std::runtime_error.
// Anything else thrown escapes and ends the test, as it would end diffmonger.
template <typename T>
bool refused(std::vector<std::byte> const &bytes)
{
    try
    {
        Deserialiser{bytes}.deserialise<T>();
        return false;
    } catch (std::runtime_error const &)
    {
        return true;
    }
}

}

int main()
{
    std::vector<std::byte> const three{std::byte{1}, std::byte{2}, std::byte{3}};

    // Well formed: the count matches what follows.
    {
        auto const bytes = encode_count_then(3, three);
        Deserialiser d{bytes};
        auto const v = d.deserialise<std::vector<std::byte>>();
        check(v == three && d.empty(), "well-formed byte vector");
    }

    // A count of 2^30, and the largest possible: refused, not allocated.
    for (DefaultSize const count: {DefaultSize(1) << 30,
                                   std::numeric_limits<DefaultSize>::max()})
    {
        check(refused<std::vector<std::byte>>(encode_count_then(count, three)),
              "huge count, byte vector");
        check(refused<std::vector<std::string>>(encode_count_then(count, three)),
              "huge count, string vector");
    }

    // One more than the bytes left: refused.
    check(refused<std::vector<std::byte>>(encode_count_then(4, three)),
          "count one more than the bytes left");

    // A count within the bytes left whose elements run out: refused by
    // consume(), as before.
    check(refused<std::vector<std::string>>(encode_count_then(2, three)),
          "strings running out");

    // A string whose length is larger than the data: refused (the string Codec
    // already checked this; kept so that it stays so).
    check(refused<std::string>(encode_count_then(DefaultSize(1) << 30, three)),
          "huge string length");

    // finish(): refuses bytes left over, and accepts none.
    {
        auto const bytes = encode_count_then(3, three);
        Deserialiser d{bytes};
        d.deserialise<DefaultSize>();
        bool threw = false;
        try { d.finish(); } catch (std::runtime_error const &) { threw = true; }
        check(threw, "finish() with bytes left over");
        d.consume(3);
        d.finish();
    }

    // A u8 length: one byte, then the bytes; read back exactly.
    {
        std::string const name = "laptop";
        std::vector<std::byte> bytes;
        Serialiser{bytes}.serialise<std::string, uint8_t>(name);
        check(bytes.size() == 1 + name.size() && bytes[0] == std::byte{6},
              "u8 length written as one byte");
        Deserialiser d{bytes};
        check(d.deserialise<std::string, uint8_t>() == name && d.empty(),
              "u8 length read back");
    }

    // A u8 length larger than the bytes left: refused.
    {
        std::vector<std::byte> const bytes{std::byte{4}, std::byte{'a'}, std::byte{'b'}};
        bool threw = false;
        try { Deserialiser{bytes}.deserialise<std::string, uint8_t>(); }
        catch (std::runtime_error const &) { threw = true; }
        check(threw, "u8 length larger than the bytes left");
    }

    // Too long for its length's type: refused when encoding, nothing written.
    {
        std::vector<std::byte> bytes;
        bool threw = false;
        try { Serialiser{bytes}.serialise<std::string, uint8_t>(std::string(256, 'x')); }
        catch (std::runtime_error const &) { threw = true; }
        check(threw && bytes.empty(), "256 bytes with a u8 length");

        threw = false;
        try { Serialiser{bytes}.serialise<std::vector<std::byte>, uint8_t>(std::vector<std::byte>(256)); }
        catch (std::runtime_error const &) { threw = true; }
        check(threw && bytes.empty(), "256 elements with a u8 count");

        Serialiser{bytes}.serialise<std::string, uint8_t>(std::string(255, 'x'));
        check(bytes.size() == 256, "255 bytes with a u8 length");
    }

    // decodeExactly(): the value, or a refusal of bytes left over.
    {
        auto const bytes = encode(std::string("abc"));
        check(decodeExactly<std::string>(bytes) == "abc", "decodeExactly");
        auto longer = bytes;
        longer.push_back(std::byte{0});
        bool threw = false;
        try { decodeExactly<std::string>(longer); }
        catch (std::runtime_error const &) { threw = true; }
        check(threw, "decodeExactly with a byte left over");
    }

    // optional(T): 0, or 1 then the value; any other first byte refused.
    {
        using O = std::optional<uint16_t>;
        check(encode(O{}) == std::vector<std::byte>{std::byte{0}}, "optional: none is 0");
        check(encode(O{0x0102})
              == std::vector<std::byte>{std::byte{1}, std::byte{2}, std::byte{1}},
              "optional: 1 then the value");
        check(decodeExactly<O>(encode(O{})) == O{} && decodeExactly<O>(encode(O{7})) == O{7},
              "optional: read back");
        check(refused<O>({std::byte{2}, std::byte{0}, std::byte{0}}), "optional: first byte 2");
        check(refused<O>({std::byte{1}, std::byte{0}}), "optional: value cut short");
        check(refused<O>({}), "optional: empty");
    }

    if (failures)
    {
        std::fprintf(stderr, "%d check(s) failed\n", failures);
        return 1;
    }
    std::puts("serialisation-test: all checks passed");
    return 0;
}
