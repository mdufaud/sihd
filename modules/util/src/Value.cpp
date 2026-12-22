#include <cmath>
#include <cstring>
#include <limits>
#include <stdexcept>
#include <string>

#include <sihd/util/Value.hpp>

namespace sihd::util
{

namespace
{

template <typename T>
int64_t read_signed(const uint8_t *buf)
{
    T value;
    memcpy(&value, buf, sizeof(T));
    return value;
}

// converting a double outside the integer range is UB: saturate instead
template <typename T>
T saturated(double value)
{
    // max() has no exact double, the power of two above it has
    const double end = std::ldexp(1.0, std::numeric_limits<T>::digits);
    if (std::isnan(value))
        return 0;
    if (value >= end)
        return std::numeric_limits<T>::max();
    if (value < static_cast<double>(std::numeric_limits<T>::min()))
        return std::numeric_limits<T>::min();
    return static_cast<T>(value);
}

} // namespace

Value::Value(): data({.n = 0}), type(TYPE_NONE) {}

Value::Value(float val): data({.f = val}), type(TYPE_FLOAT) {}

Value::Value(double val): data({.d = val}), type(TYPE_DOUBLE) {}

Value::Value(const uint8_t *buf, Type type)
{
    const size_t type_size = type::size(type);
    if (buf == nullptr)
        throw std::invalid_argument("Value: buffer cannot be nullptr");
    if (type_size == 0 || type_size > sizeof(PrimitiveTypeHolder))
        throw std::invalid_argument("Value: no buffer constructor for this type");
    this->type = type;
    memset(&this->data, 0, sizeof(this->data));
    memcpy(&this->data, buf, type_size);
    if (type == TYPE_CHAR)
        this->data.n = read_signed<char>(buf);
    else if (type == TYPE_BYTE)
        this->data.n = read_signed<int8_t>(buf);
    else if (type == TYPE_SHORT)
        this->data.n = read_signed<int16_t>(buf);
    else if (type == TYPE_INT)
        this->data.n = read_signed<int32_t>(buf);
}

bool Value::empty() const
{
    return this->type == TYPE_NONE;
}

void Value::clear()
{
    this->type = TYPE_NONE;
    this->data.n = 0;
}

Value Value::from_bool_string(std::string_view str)
{
    if (const auto val = str::convert_from_string<bool>(str))
        return Value(*val);
    return {};
}

Value Value::from_char_string(std::string_view str)
{
    if (const auto val = str::convert_from_string<char>(str))
        return Value(*val);
    return {};
}

Value Value::from_int_string(std::string_view str)
{
    constexpr uint16_t binary_base = 2;
    constexpr uint16_t decimal_base = 10;
    constexpr uint16_t hexa_base = 16;

    uint16_t base = decimal_base;
    uint8_t prefix_size = 0;
    bool is_signed = true;

    if (str::starts_with(str, "0b"))
    {
        prefix_size = 2;
        base = binary_base;
    }
    else if (str::starts_with(str, "0x"))
    {
        prefix_size = 2;
        base = hexa_base;
    }
    else if (str::starts_with(str, "u"))
    {
        is_signed = false;
        prefix_size = 1;
    }

    if (is_signed)
    {
        if (const auto val = str::convert_from_string<int64_t>(str.substr(prefix_size), base))
            return Value(*val);
    }
    else
    {
        if (const auto val = str::convert_from_string<uint64_t>(str.substr(prefix_size), base))
            return Value(*val);
    }

    return {};
}

Value Value::from_float_string(std::string_view str)
{
    if (str.find('.') == std::string_view::npos)
        return {};
    if (str::ends_with(str, "f"))
    {
        if (const auto parsed = str::convert_from_string<float>(str))
            return Value(*parsed);
    }
    else
    {
        if (const auto dbl = str::convert_from_string<double>(str))
            return Value(*dbl);
    }
    return {};
}

Value Value::from_any_string(std::string_view str)
{
    Value ret;

    ret = Value::from_float_string(str);
    if (ret.empty())
        ret = Value::from_int_string(str);
    if (ret.empty())
        ret = Value::from_bool_string(str);
    if (ret.empty())
        ret = Value::from_char_string(str);
    return ret;
}

std::string Value::str() const
{
    if (this->type == TYPE_FLOAT)
        return std::to_string(this->data.f);
    else if (this->type == TYPE_DOUBLE)
        return std::to_string(this->data.d);
    else if (this->type == TYPE_BOOL)
        return this->data.n != 0 ? "true" : "false";
    else if (this->type == TYPE_ULONG)
        return std::to_string(this->data.un);
    return std::to_string(this->data.n);
}

bool Value::is_float() const
{
    return this->type == TYPE_FLOAT || this->type == TYPE_DOUBLE;
}

double Value::to_double() const
{
    if (this->type == TYPE_FLOAT)
        return this->data.f;
    else if (this->type == TYPE_DOUBLE)
        return this->data.d;
    else if (type::is_unsigned(this->type))
        return static_cast<double>(this->data.un);
    return static_cast<double>(this->data.n);
}

Value Value::cast(Type type) const
{
    if (type == TYPE_FLOAT)
        return Value(static_cast<float>(this->to_double()));
    if (type == TYPE_DOUBLE)
        return Value(this->to_double());
    Value cast_value = *this;
    if (this->is_float())
    {
        const double value = this->to_double();
        // a negative value keeps its signed bits, as an integer does
        if (type == TYPE_ULONG && value > 0)
            cast_value.data.un = saturated<uint64_t>(value);
        else
            cast_value.data.n = saturated<int64_t>(value);
    }
    cast_value.type = type;
    return cast_value;
}

int Value::compare_mixed(uint64_t uint_val, int64_t int_val)
{
    if (int_val < 0)
        return 1;
    return Value::order(uint_val, static_cast<uint64_t>(int_val));
}

int Value::compare_mixed(int64_t int_val, uint64_t uint_val)
{
    if (int_val < 0)
        return -1;
    return Value::order(static_cast<uint64_t>(int_val), uint_val);
}

int Value::compare_float(float cmp_val) const
{
    if (this->type == TYPE_FLOAT)
    {
        float epsilon = std::numeric_limits<float>::epsilon();
        if (std::abs(this->data.f - cmp_val) < epsilon)
            return 0;
        return this->data.f < cmp_val ? -1 : 1;
    }
    else if (this->type == TYPE_DOUBLE)
    {
        double epsilon = std::numeric_limits<double>::epsilon();
        double double_cmp_val = (double)cmp_val;
        if (std::abs(this->data.d - double_cmp_val) < epsilon)
            return 0;
        return this->data.d < double_cmp_val ? -1 : 1;
    }
    return this->compare<float>(cmp_val);
}

int Value::compare_double(double cmp_val) const
{
    if (this->type == TYPE_FLOAT)
    {
        float epsilon = std::numeric_limits<float>::epsilon();
        double double_val = (double)this->data.f;
        if (std::abs(double_val - cmp_val) < epsilon)
            return 0;
        return double_val < cmp_val ? -1 : 1;
    }
    else if (this->type == TYPE_DOUBLE)
    {
        double epsilon = std::numeric_limits<double>::epsilon();
        if (std::abs(this->data.d - cmp_val) < epsilon)
            return 0;
        return this->data.d < cmp_val ? -1 : 1;
    }
    return this->compare<double>(cmp_val);
}

int Value::compare_float_epsilon(float cmp_val, float epsilon) const
{
    if (this->type == TYPE_FLOAT)
    {
        if (std::abs(this->data.f - cmp_val) < epsilon)
            return 0;
        return this->data.f < cmp_val ? -1 : 1;
    }
    else if (this->type == TYPE_DOUBLE)
    {
        double double_cmp_val = (double)cmp_val;
        if (std::abs(this->data.d - double_cmp_val) < epsilon)
            return 0;
        return this->data.d < double_cmp_val ? -1 : 1;
    }
    return this->compare<float>(cmp_val);
}

int Value::compare_double_epsilon(double cmp_val, double epsilon) const
{
    if (this->type == TYPE_FLOAT)
    {
        double double_val = (double)this->data.f;
        if (std::abs(double_val - cmp_val) < epsilon)
            return 0;
        return double_val < cmp_val ? -1 : 1;
    }
    else if (this->type == TYPE_DOUBLE)
    {
        if (std::abs(this->data.d - cmp_val) < epsilon)
            return 0;
        return this->data.d < cmp_val ? -1 : 1;
    }
    return this->compare<double>(cmp_val);
}

template <>
int Value::compare(const Value & val) const
{
    if (this->is_float() || val.is_float())
        return this->order(this->to_double(), val.to_double());

    if (type::is_unsigned(this->type))
    {
        if (type::is_unsigned(val.type))
            return this->order(this->data.un, val.data.un);
        return this->compare_mixed(this->data.un, val.data.n);
    }
    if (type::is_unsigned(val.type))
        return this->compare_mixed(this->data.n, val.data.un);
    return this->order(this->data.n, val.data.n);
}

template <>
bool Value::operator==(const float & val) const
{
    return this->compare_float(val) == 0;
}

template <>
bool Value::operator!=(const float & val) const
{
    return this->compare_float(val) != 0;
}

template <>
bool Value::operator>(const float & val) const
{
    return this->compare_float(val) > 0;
}

template <>
bool Value::operator>=(const float & val) const
{
    return this->compare_float(val) >= 0;
}

template <>
bool Value::operator<(const float & val) const
{
    return this->compare_float(val) < 0;
}

template <>
bool Value::operator<=(const float & val) const
{
    return this->compare_float(val) <= 0;
}

template <>
bool Value::operator==(const double & val) const
{
    return this->compare_double(val) == 0;
}

template <>
bool Value::operator!=(const double & val) const
{
    return this->compare_double(val) != 0;
}

template <>
bool Value::operator>(const double & val) const
{
    return this->compare_double(val) > 0;
}

template <>
bool Value::operator>=(const double & val) const
{
    return this->compare_double(val) >= 0;
}

template <>
bool Value::operator<(const double & val) const
{
    return this->compare_double(val) < 0;
}

template <>
bool Value::operator<=(const double & val) const
{
    return this->compare_double(val) <= 0;
}

} // namespace sihd::util
