#ifndef DIFFMONGER_UTIL_SERIALISATION_HPP
#define DIFFMONGER_UTIL_SERIALISATION_HPP

#include <diffmonger/util/PasswordBuffer.hpp>
#include <diffmonger/util/array.hpp>

#include <array>
#include <concepts>
#include <cstdint>
#include <limits>
#include <string>
#include <cstring>
#include <type_traits>
#include <optional>
#include <span>
#include <vector>
#include <cassert>
#include <stdexcept>
#include <chrono>

namespace diffmonger::serialisation
{

template <typename IntType>
[[nodiscard]] std::array<std::byte, sizeof(IntType)> to_bytes(IntType value)
{
    using UnsignedType = std::make_unsigned_t<IntType>;

    static_assert(std::is_integral_v<IntType>);
    static_assert(std::numeric_limits<UnsignedType>::is_modulo);

    UnsignedType const uvalue = static_cast<UnsignedType>(value);

    alignas(alignof(IntType)) std::array<std::byte, sizeof(IntType)> out;

    for (size_t i = 0; i != sizeof(IntType); ++i)
        out[i] = static_cast<std::byte>(static_cast<uint8_t>(uvalue >> (i*8)));

    return out;
}

template <>
[[nodiscard]] inline std::array<std::byte, 1> to_bytes(std::byte const value)
{
    return { value };
}

template <typename IntType>
[[nodiscard]] IntType from_bytes(std::span<std::byte const, sizeof(IntType)> const bytes)
{
    using UnsignedType = std::make_unsigned_t<IntType>;

    static_assert(std::is_integral_v<IntType>);
    static_assert(std::numeric_limits<UnsignedType>::is_modulo);

    UnsignedType uvalue = 0;

    for (size_t i = 0; i != sizeof(IntType); ++i)
        uvalue |= static_cast<UnsignedType>(bytes[i]) << (i*8);

    return static_cast<IntType>(uvalue);
}

template <>
[[nodiscard]] inline std::byte from_bytes(std::span<std::byte const, 1> const bytes)
{
    return bytes[0];
}


class Serialiser;
class Deserialiser;

/**
 * Size is the type of the length or count that precedes a string, a vector
 * or a span (design.md §3: `bytes` and `list` are prefixed with a u32; a
 * slot's name and comment with a u8). Other types ignore it. Elements of a
 * vector are encoded with the default.
 */
using DefaultSize = uint32_t;

template <typename T, std::unsigned_integral Size = DefaultSize>
struct Codec;

class Serialiser
{
public:
    explicit Serialiser(std::vector<std::byte> &buffer)
        : buffer(buffer)
    {}

    template <typename T, std::unsigned_integral Size = DefaultSize>
    Serialiser &serialise(T const &value)
    {
        Codec<T, Size>::serialise(*this, value);
        return *this;
    }

    void write_bytes(std::span<std::byte const> bytes)
    {
        buffer.insert(buffer.end(), bytes.begin(), bytes.end());
    }

private:
    std::vector<std::byte> &buffer;
};


class Deserialiser
{
public:
    explicit Deserialiser(std::span<std::byte const> data)
        : ptr(data.data()), end(data.data() + data.size())
    {}

    template <typename T, std::unsigned_integral Size = DefaultSize>
    T deserialise()
    {
        return Codec<T, Size>::deserialise(*this);
    }

    template <typename T, std::unsigned_integral Size = DefaultSize>
    Deserialiser &deserialise(T &out)
    {
        out = deserialise<T, Size>();
        return *this;
    }

    /**
     * The next nbytes bytes. nbytes is a uint64_t, wide enough for any length
     * read from data, so that it is checked against what remains before any
     * narrowing to size_t.
     */
    std::span<std::byte const> consume(uint64_t const nbytes)
    {
        assert(end >= ptr);

        if (static_cast<uint64_t>(end - ptr) < nbytes)
            throw std::runtime_error("Insufficient data (corrupt stream)");

        std::byte const *start = ptr;
        ptr += nbytes;

        return { start, static_cast<size_t>(nbytes) };
    }

    bool empty() const { return ptr == end; }

    /**
     * Throws unless every byte has been consumed. Every reader of a whole
     * file or message ends with this: anything left over is malformed
     * (design.md §3.2, §9.6).
     */
    void finish() const
    {
        if (!empty())
            throw std::runtime_error("Bytes left over (corrupt stream)");
    }

    /** The number of bytes not yet consumed. */
    size_t remaining() const
    {
        assert(end >= ptr);
        return static_cast<size_t>(end - ptr);
    }

private:
    std::byte const *ptr;
    std::byte const *end;
};


template <typename T, std::unsigned_integral Size>
struct Codec
{
    static void serialise(Serialiser &, T const &)
    {
        static_assert(sizeof(T) == 0,
            "No Codec<T>::serialise defined for this type");
    }

    static T deserialise(Deserialiser &)
    {
        static_assert(sizeof(T) == 0,
            "No Codec<T>::deserialise defined for this type");
    }
};


template <std::integral T>
struct Codec<T>
{
    static void serialise(Serialiser &s, T const &value)
    {
        auto const bytes = to_bytes(value);
        s.write_bytes(bytes);
    }

    static T deserialise(Deserialiser &d)
    {
        auto const span = d.consume(sizeof(T));

        return from_bytes<T>(
            std::span<std::byte const, sizeof(T)>(
                span.data(), sizeof(T)));
    }
};


template <>
struct Codec<std::byte>
{
    static void serialise(Serialiser &s, std::byte const &b)
    {
        s.write_bytes(std::span{ &b, 1 });
    }

    static std::byte deserialise(Deserialiser &d)
    {
        auto const span = d.consume(1);
        return span[0];
    }
};


template <std::unsigned_integral Size>
void serialiseSize(Serialiser &s, size_t const size)
{
    if (size > std::numeric_limits<Size>::max())
        throw std::runtime_error(
            "Too large to encode: " + std::to_string(size) + " exceeds "
            + std::to_string(std::numeric_limits<Size>::max()));

    s.serialise(static_cast<Size>(size));
}


template <std::unsigned_integral Size>
struct Codec<std::string, Size>
{
    static void serialise(Serialiser &s, std::string const &str)
    {
        serialiseSize<Size>(s, str.size());
        s.write_bytes(std::as_bytes(std::span(str.data(), str.size())));
    }

    static std::string deserialise(Deserialiser &d)
    {
        auto bytes = d.consume(d.deserialise<Size>());

        return std::string(
            reinterpret_cast<char const *>(bytes.data()),
            bytes.size());
    }
};


template <typename T, std::unsigned_integral Size>
struct Codec<std::vector<T>, Size>
{
    static void serialise(Serialiser &s, std::vector<T> const &v)
    {
        serialiseSize<Size>(s, v.size());
        for (auto const &x: v)
            s.serialise(x);
    }

    static std::vector<T> deserialise(Deserialiser &d)
    {
        Size const n = d.deserialise<Size>();

        // A length read from the data is never trusted for an allocation
        // (design.md §3.2, "Malformed id"). Every element takes at least one
        // byte (no Codec here encodes a value in zero bytes), so a count
        // larger than the bytes left is malformed, and is refused before
        // anything is allocated. The allocation is then bounded by the
        // data's own size.
        static_assert(!std::is_empty_v<T>,
                      "an element must take at least one byte");
        if (n > d.remaining())
            throw std::runtime_error(
                "Length larger than the data left (corrupt stream)");

        std::vector<T> v;
        v.reserve(n);

        for (Size i = 0; i != n; ++i)
            v.push_back(d.deserialise<T>());

        return v;
    }
};


/**
 * optional(T) (design.md §3): a byte 0 for none, or a byte 1 then a T. Any
 * other first byte is malformed.
 */
template <typename T>
struct Codec<std::optional<T>>
{
    static void serialise(Serialiser &s, std::optional<T> const &x)
    {
        if (x)
            s.serialise(uint8_t{1}).serialise(*x);
        else
            s.serialise(uint8_t{0});
    }

    static std::optional<T> deserialise(Deserialiser &d)
    {
        switch (d.deserialise<uint8_t>())
        {
        case 0: return std::nullopt;
        case 1: return d.deserialise<T>();
        default: throw std::runtime_error("optional: a first byte other than 0 or 1");
        }
    }
};

template <typename T, size_t N>
struct Codec<std::array<T, N>>
{
    static void serialise(Serialiser &s, std::array<T, N> const &a)
    {
        for (auto const &x: a)
            s.serialise(x);
    }

    static std::array<T, N> deserialise(Deserialiser &d)
    {
        std::array<T, N> a{};

        for (auto &x : a)
            x = d.deserialise<T>();

        return a;
    }
};


template <typename T, std::unsigned_integral Size>
struct Codec<std::span<T>, Size>
{
    static void serialise(Serialiser &s, std::span<T const> sp)
    {
        serialiseSize<Size>(s, sp.size());
        for (auto const &x: sp)
            s.serialise(x);
    }

    static std::span<T> deserialise(Deserialiser &)
    {
        static_assert(sizeof(T) == 0,
            "Deserialising std::span is not supported (no ownership)");
    }
};


template <typename Clock, typename Duration>
struct Codec<std::chrono::time_point<Clock, Duration>>
{
    static void serialise(Serialiser &s, std::chrono::time_point<Clock, Duration> const x)
    {
        s.serialise(x.time_since_epoch().count());
    }

    static auto deserialise(Deserialiser &s)
    {
        typename Duration::rep count;
        s.deserialise(count);
        return std::chrono::time_point<Clock, Duration>{Duration{count}};
    }
};

template <typename T>
std::vector<std::byte> encode(T const &value)
{
    std::vector<std::byte> out;
    Serialiser{out}.serialise(value);
    return out;
}


template <typename T>
T decodeExactly(std::span<std::byte const> const bytes)
{
    Deserialiser d{bytes};
    T out = d.deserialise<T>();
    d.finish();
    return out;
}

} // namespace diffmonger::serialisation

#endif
