export module amount;

export struct Amount {
    int units;

    template<class T>
    constexpr T convert() const { return T(units); }
};

export inline constexpr auto convert = ^^Amount::convert;
