#pragma once

struct Invoice {
    unsigned customer_id;
    unsigned invoice_id;
};

namespace Billing {
inline constexpr unsigned batch_size = 8;
}

inline constexpr auto policy = ^^Billing;
inline constexpr auto key = ^^Invoice::invoice_id;
extern const Invoice invoices[];
inline constexpr auto records = __builtin_meta_object_of(^^invoices);
static_assert(__builtin_meta_alignment_of(records) == alignof(Invoice));

struct LedgerRow;
consteval {
    decltype(^^int) columns[] = {
        __builtin_meta_data_member_spec(^^unsigned, "subtotal", -1, -1, false),
        __builtin_meta_data_member_spec(^^unsigned, "税额", -1, -1, false),
    };
    __builtin_meta_define_aggregate(^^LedgerRow, columns, 2);
}
inline constexpr auto ledger = ^^LedgerRow;

namespace Packet {
static union {
    unsigned sequence;
    int error;
};
}
constexpr auto packet_storage = __builtin_meta_member_at(^^Packet, 1);

struct BatchSize {
    unsigned count;
    constexpr BatchSize(unsigned n) : count(n) {}
    constexpr BatchSize(const BatchSize& other)
        : count(other.count ? other.count : Billing::batch_size) {}
};
inline constexpr BatchSize requested{0};
inline constexpr auto normalized = __builtin_meta_constant_of(^^requested);

template<class T>
struct Balance {
    using Currency = T;
    struct Format {};
    T amount;
};
struct Statement : LedgerRow, Balance<long> {
    unsigned subtotal;
};
inline constexpr auto balance = ^^Balance;
