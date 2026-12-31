#ifndef DIFFMONGER_UTIL_PARSER_PARAMETERS_HPP
#define DIFFMONGER_UTIL_PARSER_PARAMETERS_HPP

#include <diffmonger/util/parser/Parser.hpp>

#include <string>
#include <string_view>
#include <optional>
#include <vector>
#include <map>
#include <charconv>
#include <cassert>
#include <stdexcept>
#include <type_traits>
#include <tuple>
#include <iomanip>
#include <utility>
#include <filesystem>
#include <sstream>

// A parameter's value, from the values given on the command line: the
// processors, each a step that takes the previous one's result (the
// parameter's chain), and ParameterHelper, a Parameter of a type, a value
// and a chain. The value forms of the processors, for their help pages, are
// in Documenter.hpp.

namespace diffmonger::parameter {

// Not worth having a base class; more fiddly than it's worth.
// Could also "if constexpr" on the Type within the definitions,
// but the return type of get() depends upon Type, and so the code
// would be mildly harder to interpret.
template <typename Type, typename T>
class Storage;

template <typename T>
class Storage<Parameter::Required, T>
{
public:
    using value_type = T;

    template <typename U>
    void set(U &&value) { this->value.emplace(std::forward<U>(value)); }

    T const &get() const { return _get(*this); }
    T &get() { return _get(*this); }
private:
    static auto &_get(auto &self)
    {
        if (self.value)
            return self.value.value();
        else
            throw argument_error("Required value not given");
    }

    std::optional<T> value;
};

template <typename T>
class Storage<Parameter::Defaulted, T>
{
public:
    using value_type = T;

    template <typename U>
    Storage(U &&initial_value)
        : value(std::forward<U>(initial_value))
    {}

    template <typename U>
    void set(U &&value) { this->value.emplace(std::forward<U>(value)); }

    T const &get() const { return _get(*this); }
    T &get() { return _get(*this); }
private:
    static auto &_get(auto &self)
    {
        assert(self.value);
        return self.value.value();
    }
    std::optional<T> value;
};

template <typename T>
class Storage<Parameter::Optional, T>
{
public:
    using value_type = T;

    template <typename U>
    void set(U &&value) { this->value.emplace(std::forward<U>(value)); }
    // These methods exist just to provide type-polymorphic access to value.
    // Otherwise, value could just be made public.
    std::optional<T> const &get() const { return value; }
    std::optional<T> &get() { return value; }
private:
    std::optional<T> value;
};

class Scalar
{
public:
    template <typename T>
    auto process(T &&args) const
    {
        if (std::as_const(args).size() != 1)
            throw argument_error("Wrong number of args");
        else
            return front(std::forward<T>(args));
    }

private:
    template <typename T>
    static auto front(T const &x)
    { return x.front(); }

    template <typename T>
    static auto front(T &&x)
    { return std::move(std::forward<T>(x).front()); }
};

class Vector
{
public:
    // Note: {in} may be both vector<string_view> and vector<string>.
    // This is because it may come from the command line arguments (string_view case),
    // or it may come from a defaulted_value (string case).
    std::vector<std::string> process(auto &&in) const
    {
        std::vector<std::string> out;
        for (auto const &x: in)
            out.emplace_back(x);
        return out;
    }
};

/**
 * After Vector: a command to run, the program first, and its arguments. The
 * empty list (name:) is an argument error.
 */
struct CommandToRun
{
    std::vector<std::string> process(std::vector<std::string> in) const
    {
        if (in.empty())
            throw argument_error("an empty command: the program to run is needed");
        return in;
    }
};

template <typename T=int64_t>
struct Integer
{
    T process(std::string_view const arg) const
    {
        // The whole argument: "12x" is not 12.
        T out{};
        if (auto const r = std::from_chars(arg.begin(), arg.end(), out);
            r.ec != std::errc{} || r.ptr != arg.end())
            throw argument_error(std::string{"invalid number: "}.append(arg));

        return out;
    }
};

template <typename T>
struct Choice
{
    using result_type = std::pair<std::string const &, T const &>;
    using MapT = std::map<std::string, T, std::less<>>;

    MapT map;

    Choice(MapT map)
        : map(std::move(map))
    {}

    result_type process(std::string_view const arg) const
    {
        auto const it = map.find(arg);

        if (it == map.end())
            throw argument_error(
                (std::stringstream{} << "invalid value for choice: " <<
                 std::quoted(arg)).str());
        else
            return {it->first, it->second};
    }
};

/** A path, as given: only its value form is its own. */
struct Path
{
    auto process(auto &&x) const { return std::forward<decltype(x)>(x); }
};

struct ExistingFile
{
    auto process(std::filesystem::path x) const
    {
        if (!std::filesystem::exists(x))
            throw std::runtime_error(
                std::string("File does not exist: ").append(x.native()));
        else
            return x;
    }
};

struct Boolean : Choice<bool>
{
    Boolean() : Choice<bool>(MapT{{"true", true}, {"false", false}})
    {}
    bool process(auto &&arg) const
    {
        return Choice::process(std::forward<decltype(arg)>(arg)).second;
    }
};

namespace detail {

template <int I, typename Arg, typename ...Classes>
inline auto process(Arg &&value, std::tuple<Classes...> const &chain)
{
    if constexpr (I == std::tuple_size_v<std::tuple<Classes...>>)
        return std::forward<Arg>(value);
    else
        return process<I + 1>(std::get<I>(chain).process(std::forward<Arg>(value)), chain);
}
}

template <typename Type, typename T, typename ...Classes>
struct ParameterHelper : Parameter
{
    using Chain = std::tuple<Classes...>;
    using Storage_ = Storage<Type, T>;
    using value_type = T;

    ParameterHelper(
        Type type,
        std::string name)
        : ParameterHelper(std::move(type),
                          std::move(name),
                          Chain{})
    {
    }

    explicit ParameterHelper(std::string name)
        : ParameterHelper(Type{},
                          std::move(name),
                          Chain{})
    {
    }

    template <typename Type_, typename Chain_>
    ParameterHelper(
        Type_ &&type,
        std::string name,
        Chain_ &&chain_)
        : Parameter(std::move(name), Parameter::VariantT{std::forward<Type_>(type)}),
          chain(std::forward<Chain_>(chain_)),
          storage(
              [&]
              {
                  if constexpr (std::is_same_v<std::decay_t<Type_>, Parameter::Defaulted>)
                      return Storage<Type_, value_type>{
                          detail::process<0>(
                              std::get<Parameter::Defaulted>(Parameter::type).defaultValue,
                              this->chain)};
                  else
                      return Storage<Type_, value_type>{};
              }())
    {
    }

    void set(std::vector<std::string_view> values) override
    {
        storage.set(detail::process<0>(std::move(values), chain));
        given = true;
    }

    /**
     * Whether the parameter was given on the command line (a Defaulted one
     * holds its default otherwise).
     */
    bool wasGiven() const { return given; }

    void check() const override { get(); }

    auto &get() { return _get(*this); }
    auto &get() const { return _get(*this); }

protected:
    /** Read by a documented parameter, whose value form is its chain's. */
    Chain chain;

private:
    Storage_ storage;
    bool given = false;

    static auto &_get(auto &&self)
    {
        try
        {
            return self.storage.get();
        } catch (argument_error const &e)
        {
            throw argument_error(std::string("Regarding parameter ")
                                     .append(self.name).append(": ")
                                     .append(e.what()));
        }
    }
};

}

#endif
