#pragma once
#include <array>
#include <meta>

struct Address {
    unsigned postcode;
};

struct Customer {
    unsigned account;
private:
    unsigned internal;
public:
    Address destination;
};

namespace meta = std::meta;

template<class Record, unsigned Index, class Tag>
struct PublicColumn {
    static constexpr auto field =
        meta::nonstatic_data_members_of(^^Record, meta::access_context::unprivileged())[Index];
    using type = typename [:meta::type_of(field):];
};

consteval meta::info normalize(meta::info value) {
    return meta::remove_cvref(value);
}

consteval meta::info normalize(unsigned) {
    return ^^Customer;
}

template<auto Key, class Tag>
struct Result {
    using type = typename [:normalize(Key):];
};

template<auto Item, class Tag>
struct Description {
    using type = typename [:meta::is_type(Item) ? Item : meta::type_of(Item):];
};

template<class From, class To>
struct Shipment {
    From sender;
    To receiver;
};

template<class From, class To>
using ReturnTrip = Shipment<To, From>;

template<class Route, class Tag>
struct Endpoints {
    using origin = typename [:meta::template_arguments_of(^^Route).front():];
    using destination = typename [:meta::template_arguments_of(^^Route).back():];
    static constexpr auto count = meta::template_arguments_of(^^Route).size();
    using final_stop = typename [:meta::template_arguments_of(^^Route)[count - 1]:];
    using reverse = typename [:meta::substitute(^^ReturnTrip, meta::template_arguments_of(^^Route)):];
};

struct Dispatch {
    using Sender = Customer;
    Customer billing;
    Address shipping;
};

consteval meta::info named_field(meta::info record, std::string_view name) {
    for (auto member : meta::nonstatic_data_members_of(record, meta::access_context::unprivileged())) {
        if (meta::identifier_of(member) == name)
            return member;
    }
    return {};
}

template<class Record>
consteval meta::info recipient(bool invoice) {
    if (invoice)
        return named_field(^^Record, "billing");
    return named_field(^^Record, "shipping");
}

template<class Request, class Tag>
struct Contacts {
    static Request order;
    using payer = decltype(order.[:recipient<Request>(true):]);
    using destination = decltype(order.[:recipient<Request>(false):]);
};

template<class Record>
consteval auto public_field(unsigned index) {
    constexpr auto type = ^^Record;
    constexpr auto access = meta::access_context::unprivileged();
    const auto fields = meta::nonstatic_data_members_of(type, access);
    if (index >= fields.size())
        return fields.front();
    return fields[index];
}

template<class Record, bool Outgoing = false>
consteval meta::info endpoint(unsigned index) {
    if constexpr (Outgoing)
        return ^^Record::Sender;
    else
        return meta::type_of(public_field<Record>(index));
}

template<class Request, unsigned Index, class Tag>
struct Delivery {
    using sender = typename [:endpoint<Request, true>(Index):];
    using receiver = typename [:endpoint<Request>(Index):];
};

template<class From, class To, unsigned Copies>
struct Packet {
    From sender;
    To recipients[Copies];
};

template<class Original, unsigned Extra, class Tag>
struct Reprint {
    static constexpr auto count =
        meta::extract<unsigned>(meta::template_arguments_of(^^Original).back());
    using type = typename [:meta::substitute(^^Packet,
        {^^Customer, ^^Address, meta::reflect_constant(count + Extra)}):];
};

template<class From, class To>
using Destination = To;

template<template<class, class> class Select, class From, class To>
struct Channel {
    Select<From, To> contact;
};

template<class Tag, class... Stops>
struct Manifest {
    static constexpr meta::info types[] = {^^Stops...};
    using recipient = typename [:meta::substitute(^^Destination, types):];
    using packet = typename [:meta::substitute(^^Packet, {^^Stops..., meta::reflect_constant(2u)}):];
    static constexpr std::array<meta::info, sizeof...(Stops) + 1> route = {^^Destination, ^^Stops...};
    using channel = typename [:meta::substitute(^^Channel, route):];
    using origin = typename [:route[1]:];
};
