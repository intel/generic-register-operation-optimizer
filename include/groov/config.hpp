#pragma once

#include <groov/boost_extra.hpp>
#include <groov/identity.hpp>
#include <groov/make_spec.hpp>
#include <groov/resolve.hpp>

#include <async/concepts.hpp>

#include <stdx/bit.hpp>
#include <stdx/ct_string.hpp>
#include <stdx/static_assert.hpp>
#include <stdx/type_traits.hpp>
#include <stdx/utility.hpp>

#include <boost/mp11/algorithm.hpp>
#include <boost/mp11/list.hpp>
#include <boost/mp11/set.hpp>

#include <concepts>
#include <cstddef>
#include <iterator>
#include <limits>
#include <type_traits>

#ifndef ENABLE_GROOV_TEST
namespace groov::test {
using test_bus_list = stdx::type_map<>;
}
#endif

namespace groov::detail {
template <stdx::ct_string Name, typename T>
using get_bus = stdx::type_lookup_t<test::test_bus_list, stdx::cts_t<Name>, T>;
}

namespace groov {
namespace detail {
template <typename T> using name_of = typename T::name_t;
} // namespace detail

template <typename T>
concept named =
    stdx::is_value_specialization_of_v<decltype(T::name), stdx::ct_string>;

template <stdx::ct_string Name, named... Ts> struct named_container {
    constexpr static auto name = Name;
    using children_t = boost::mp11::mp_list<Ts...>;
};

template <typename T>
concept containerlike = requires { typename T::children_t; };

template <typename C, stdx::ct_string Name>
using get_child = decltype(resolve(C{}, path<Name>{}));

template <typename T>
concept fieldlike =
    named<T> and containerlike<T> and requires { typename T::type_t; };

namespace detail {
template <typename T, pathlike P> constexpr auto recursive_resolve(P);

template <typename L, pathlike P>
constexpr auto resolve_matches([[maybe_unused]] P p) {
    if constexpr (boost::mp11::mp_empty<L>::value) {
        return invalid_t{};
    } else if constexpr (boost::mp11::mp_size<L>::value > 1) {
        return ambiguous_t{};
    } else {
        return resolve(boost::mp11::mp_front<L>{}, p);
    }
}

template <typename T, pathlike P> constexpr auto recursive_resolve(P p) {
    constexpr auto r = root(p);
    using children_t = typename T::children_t;
    if constexpr (r == T::name) {
        auto const leftover_path = without_root(p);
        if constexpr (std::empty(leftover_path)) {
            return T{};
        } else {
            using matches =
                boost::mp11::mp_copy_if_q<children_t,
                                          resolves_q<decltype(leftover_path)>>;
            return resolve_matches<matches>(leftover_path);
        }
    } else {
        using matches = boost::mp11::mp_copy_if_q<children_t, resolves_q<P>>;
        return resolve_matches<matches>(p);
    }
}
} // namespace detail

template <stdx::ct_string Name, typename T, std::size_t Msb, std::size_t Lsb,
          write_function WriteFn = w::replace, fieldlike... SubFields>
    requires std::is_trivial_v<T>
struct field : named_container<Name, SubFields...> {
    using type_t = T;
    using write_fn_t = WriteFn;

    template <std::unsigned_integral RegType>
    constexpr static auto mask = stdx::bit_mask<RegType, Msb, Lsb>();

    template <std::unsigned_integral RegType>
    constexpr static auto children_mask =
        (RegType{} | ... | SubFields::template mask<T>);

    constexpr static auto field_mask = static_cast<type_t>(
        stdx::bit_mask<stdx::underlying_type_t<type_t>, Msb - Lsb>());

    template <std::unsigned_integral RegType>
    constexpr static auto identity_mask =
        detail::compute_identity_mask<write_fn_t, RegType, Msb, Lsb>();

    template <std::unsigned_integral RegType>
    constexpr static auto identity_value =
        detail::compute_identity_value<write_fn_t, RegType,
                                       identity_mask<RegType>>();

    constexpr static std::size_t width =
        std::integral_constant<std::size_t, Msb - Lsb + 1>{};

    template <std::unsigned_integral RegType>
    constexpr static auto extract(RegType value) -> type_t {
        return static_cast<type_t>((value & mask<RegType>) >> Lsb);
    }

    template <std::unsigned_integral RegType>
    constexpr static auto insert(RegType &dest, type_t value) -> void {
        dest = static_cast<RegType>((dest & ~mask<RegType>) |
                                    (static_cast<RegType>(value) << Lsb));
    }

    template <pathlike P> constexpr static auto resolve(P p) {
        return detail::recursive_resolve<field>(p);
    }
};

namespace detail {
template <typename T> constexpr auto maybe_invoke(T value) {
    if constexpr (requires { value(); } and not requires { T::value; }) {
        return value();
    } else {
        return value;
    }
}
} // namespace detail
template <typename R> constexpr auto get_address() {
    return detail::maybe_invoke(R::address);
}

template <stdx::ct_string Name, std::unsigned_integral T, auto Address,
          write_function WriteFn = w::replace, fieldlike... Fields>
struct reg : field<Name, T, std::numeric_limits<T>::digits - 1, 0u, WriteFn,
                   Fields...> {
    using address_t = decltype(detail::maybe_invoke(Address));
    constexpr static auto address = Address;

    constexpr static auto children_mask =
        field<Name, T, std::numeric_limits<T>::digits - 1, 0u, WriteFn,
              Fields...>::template children_mask<T>;

    constexpr static T unused_mask =
        identity_write_function<WriteFn>
            ? reg::template mask<T> & ~children_mask
            : T{};
    constexpr static auto unused_identity_value =
        detail::compute_identity_value<WriteFn, T, unused_mask>();

    template <std::same_as<T> RegType>
    constexpr static auto extract(RegType value) {
        return value;
    }

    template <std::same_as<T> RegType>
    constexpr static auto insert(RegType &dest, RegType value) -> void {
        dest = value;
    }

    template <pathlike P> constexpr static auto resolve(P p) {
        return detail::recursive_resolve<reg>(p);
    }
};

template <typename Reg> struct reg_with_value : Reg {
    typename Reg::type_t value;
};

template <typename T>
concept registerlike = fieldlike<T> and requires {
    typename T::address_t;
    { get_address<T>() } -> std::same_as<typename T::address_t>;
};

template <typename T, typename Reg>
concept bus_for = requires(typename Reg::type_t data) {
    {
        T::template read<Reg::name, typename Reg::type_t{}>(get_address<Reg>())
    } -> async::sender;
    {
        T::template write<Reg::name, typename Reg::type_t{},
                          typename Reg::type_t{}, typename Reg::type_t{}>(
            get_address<Reg>(), data)
    } -> async::sender;
};

template <stdx::ct_string Name, typename Bus, registerlike... Registers>
    requires(... and bus_for<Bus, Registers>)
struct group : named_container<Name, Registers...> {
    using bus_t = detail::get_bus<Name, Bus>;

    template <pathlike P> constexpr static auto resolve(P p) {
        return detail::recursive_resolve<group>(p);
    }

    constexpr auto operator()(pathlike auto const &...ps) const
        requires(sizeof...(ps) > 0)
    {
        return make_spec(*this, ps...);
    }

  private:
    friend constexpr auto operator/(group g, pathlike auto const &p) {
        return g(p);
    }
};

namespace detail {
template <typename G> struct group_resolves_q {
    template <pathlike P> using fn = is_resolvable_t<G, P>;
};

// NOLINTNEXTLINE(readability-function-cognitive-complexity)
template <typename G, typename L> constexpr auto check_valid_config() -> void {
    using duplicates_t = boost::mpx::mp_duplicates<L>;
    constexpr auto no_duplicates = boost::mp11::mp_empty<duplicates_t>::value;
    if constexpr (not no_duplicates) {
        STATIC_ASSERT(no_duplicates, "Duplicate path ({}) passed to group ({})",
                      boost::mp11::mp_front<duplicates_t>::to_string(),
                      G::name);
    }

    using unresolved_t = boost::mp11::mp_remove_if_q<L, group_resolves_q<G>>;
    constexpr auto resolved = boost::mp11::mp_empty<unresolved_t>::value;
    if constexpr (not resolved) {
        STATIC_ASSERT(resolved, "Unresolvable path ({}) passed to group ({})",
                      boost::mp11::mp_front<unresolved_t>::to_string(),
                      G::name);
    }

    stdx::template_for_each<L>([]<typename P>() {
        using rest = boost::mp11::mp_remove<L, P>;
        using resolvers_t = boost::mp11::mp_copy_if_q<rest, resolves_q<P>>;
        constexpr auto has_resolver = boost::mp11::mp_empty<resolvers_t>::value;
        if constexpr (not has_resolver) {
            STATIC_ASSERT(
                has_resolver, "Redundant path ({}) passed to group ({})",
                boost::mp11::mp_front<resolvers_t>::to_string(), G::name);
        }
    });
}

template <typename Group> struct register_for_path_q {
    template <pathlike P> using fn = get_child<Group, root(P{})>;
};

template <typename Group> struct register_for_paths_q {
    template <typename L>
    using fn = typename register_for_path_q<Group>::template fn<
        boost::mp11::mp_front<L>>;
};

template <typename Paths> struct fields_for_reg_q {
    template <typename R> struct resolve_path_t {
        template <typename P> using fn = resolve_t<R, P>;
    };

    template <typename R>
    using fields_t = boost::mp11::mp_transform_q<resolve_path_t<R>, Paths>;

    template <typename R>
    using fn = boost::mp11::mp_remove<fields_t<R>, invalid_t>;
};

template <typename M1, typename M2>
using bitwise_or_t =
    std::integral_constant<typename M1::value_type, M1::value | M2::value>;

template <typename Reg> struct mask_q {
    template <typename Obj>
    using fn = std::integral_constant<typename Reg::type_t,
                                      Obj::template mask<typename Reg::type_t>>;
};

template <typename Reg> struct id_mask_q {
    template <typename Obj>
    using fn = std::integral_constant<
        typename Reg::type_t,
        Obj::template identity_mask<typename Reg::type_t>>;
};

template <typename Reg> struct id_value_q {
    template <typename Obj>
    using fn = std::integral_constant<
        typename Reg::type_t,
        Obj::template identity_value<typename Reg::type_t>>;
};

template <typename ObjList, template <typename...> typename QFn, typename Reg>
using bitwise_accum_t =
    boost::mp11::mp_fold<boost::mp11::mp_transform_q<QFn<Reg>, ObjList>,
                         std::integral_constant<typename Reg::type_t, 0>,
                         bitwise_or_t>;

template <typename Paths> struct field_mask_for_reg_q {
    template <typename R>
    using fn = bitwise_accum_t<typename fields_for_reg_q<Paths>::template fn<R>,
                               mask_q, R>;
};

template <typename Obj>
using get_children =
    stdx::conditional_t<boost::mp11::mp_empty<typename Obj::children_t>::value,
                        boost::mp11::mp_list<Obj>, typename Obj::children_t>;

template <typename ObjList>
using expand_children =
    boost::mp11::mp_flatten<boost::mp11::mp_transform<get_children, ObjList>>;

template <typename ObjList>
using maybe_expand_children =
    std::enable_if_t<not std::is_same_v<ObjList, expand_children<ObjList>>,
                     expand_children<ObjList>>;

template <typename ObjList>
using all_fields_t = boost::mp11::mp_back<boost::mp11::mp_iterate<
    ObjList, boost::mp11::mp_identity_t, maybe_expand_children>>;
} // namespace detail

struct blocking;
struct non_blocking;

struct enable_t {};
constexpr auto enable = enable_t{};
struct disable_t {};
constexpr auto disable = disable_t{};
struct set_t {};
constexpr auto set = set_t{};
struct clear_t {};
constexpr auto clear = clear_t{};

template <typename Bus, typename RegType>
consteval auto transform_mask(RegType mask) -> RegType {
    if constexpr (requires { Bus::transform_mask(RegType{}); }) {
        return Bus::transform_mask(mask);
    } else {
        return std::numeric_limits<RegType>::max();
    }
}
} // namespace groov
