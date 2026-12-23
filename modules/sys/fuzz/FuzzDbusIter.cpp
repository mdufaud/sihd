#include <array>
#include <cstddef>
#include <cstdint>
#include <fuzz_helper.hpp>
#include <string>
#include <vector>

#include <dbus/dbus.h>

#include <sihd/sys/linux/dbus.hpp>

#include "../src/linux/dbus/Impl.hpp"
#include <fuzzer/FuzzedDataProvider.h>

using namespace sihd::sys::linux_::dbus;
using namespace sihd::util;

namespace
{
using Wrap = Message (*)(::DBusMessage *);

// an explicit instantiation may name a private member: the message is adopted with no public api for it
template <Wrap wrap>
struct WrapAccess
{
        friend Message adopt_message(::DBusMessage *message) { return wrap(message); }
};

Message adopt_message(::DBusMessage *message);

template struct WrapAccess<&Message::Impl::wrap>;

constexpr int max_depth = 4;

std::string make_text(FuzzedDataProvider & provider)
{
    return test::consume_word(provider, 0, 8);
}

// depth bounds a variant holding variants: libdbus aborts past its own nesting limit
void append_value(FuzzedDataProvider & provider,
                  ::DBusMessageIter & iter,
                  const std::string & signature,
                  int depth = 0);

// one complete type
std::string make_signature(FuzzedDataProvider & provider, int depth)
{
    constexpr std::array<char, 12> basics = {'y', 'b', 'n', 'q', 'i', 'u', 'x', 't', 'd', 's', 'o', 'g'};
    const int kind = depth < max_depth ? provider.ConsumeIntegralInRange<int>(0, 5) : 0;
    switch (kind)
    {
        case 1:
            return "a" + make_signature(provider, depth + 1);
        case 2:
            return "(" + make_signature(provider, depth + 1) + make_signature(provider, depth + 1) + ")";
        case 3:
            return "v";
        case 4:
            return std::string("a{") + (provider.ConsumeBool() ? 's' : provider.PickValueInArray(basics))
                   + make_signature(provider, depth + 1) + "}";
        case 5:
            return "ay";
        default:
            return std::string(1, provider.PickValueInArray(basics));
    }
}

template <typename T>
void append_basic(::DBusMessageIter & iter, int type, T value)
{
    test::fuzz_check(dbus_message_iter_append_basic(&iter, type, &value), "a value is appended");
}

// length of the complete type starting at `at`
size_t type_length(const std::string & signature, size_t at)
{
    size_t end = at;
    while (signature[end] == 'a')
        ++end;
    int open = signature[end] == '(' || signature[end] == '{';
    while (open > 0)
    {
        ++end;
        open += signature[end] == '(' || signature[end] == '{';
        open -= signature[end] == ')' || signature[end] == '}';
    }
    return end + 1 - at;
}

void append_value(FuzzedDataProvider & provider, ::DBusMessageIter & iter, const std::string & signature, int depth)
{
    const char type = signature[0];
    ::DBusMessageIter sub;
    switch (type)
    {
        case 'y':
            append_basic(iter, type, provider.ConsumeIntegral<uint8_t>());
            break;
        case 'b':
            append_basic<dbus_bool_t>(iter, type, provider.ConsumeBool() ? 1 : 0);
            break;
        case 'n':
            append_basic(iter, type, provider.ConsumeIntegral<int16_t>());
            break;
        case 'q':
            append_basic(iter, type, provider.ConsumeIntegral<uint16_t>());
            break;
        case 'i':
            append_basic(iter, type, provider.ConsumeIntegral<int32_t>());
            break;
        case 'u':
            append_basic(iter, type, provider.ConsumeIntegral<uint32_t>());
            break;
        case 'x':
            append_basic(iter, type, provider.ConsumeIntegral<int64_t>());
            break;
        case 't':
            append_basic(iter, type, provider.ConsumeIntegral<uint64_t>());
            break;
        case 'd':
            append_basic(iter, type, static_cast<double>(provider.ConsumeIntegral<int32_t>()));
            break;
        case 's':
        {
            const std::string text = make_text(provider);
            append_basic(iter, type, text.c_str());
            break;
        }
        case 'o':
        {
            const std::string path = "/" + test::consume_word(provider, 1, 8);
            append_basic(iter, type, path.c_str());
            break;
        }
        case 'g':
            append_basic(iter, type, "a{sv}");
            break;
        case 'v':
        {
            const std::string inner = make_signature(provider, depth + 1);
            dbus_message_iter_open_container(&iter, type, inner.c_str(), &sub);
            append_value(provider, sub, inner, depth + 1);
            dbus_message_iter_close_container(&iter, &sub);
            break;
        }
        case 'a':
        {
            const std::string element = signature.substr(1);
            dbus_message_iter_open_container(&iter, type, element.c_str(), &sub);
            const int count = provider.ConsumeIntegralInRange<int>(0, 3);
            for (int index = 0; index < count; ++index)
                append_value(provider, sub, element, depth + 1);
            dbus_message_iter_close_container(&iter, &sub);
            break;
        }
        default:
        {
            const bool entry = type == '{';
            dbus_message_iter_open_container(&iter, entry ? 'e' : 'r', nullptr, &sub);
            size_t at = 1;
            while (signature[at] != '}' && signature[at] != ')')
            {
                const std::string member = signature.substr(at, type_length(signature, at));
                append_value(provider, sub, member, depth + 1);
                at += member.size();
            }
            dbus_message_iter_close_container(&iter, &sub);
            break;
        }
    }
}

template <typename T>
void check_getters(const Iter & iter, bool matches)
{
    test::fuzz_check(iter.get<T>().has_value() == matches, "a value is read only as its own type");
    const auto values = iter.get_array<T>();
    test::fuzz_check(!values.has_value() || iter.type() == 'a', "only an array is read as one");
    (void)iter.read<T>();
    (void)iter.read<T, std::string>();
}

template <typename Key>
void check_dict(const Iter & iter)
{
    (void)iter.get_byte_map<Key>();
    auto entries = iter.entries<Key>();
    if (!entries)
        return;
    test::fuzz_check(iter.type() == 'a', "only an array holds entries");
    for (auto & [key, value] : *entries)
        test::fuzz_check(value.type() != '\0', "an entry has a value");
}

void walk(Iter & iter)
{
    for (Iter & item : iter)
    {
        const char type = item.type();
        const std::string signature = item.signature();
        const bool text = type == 's' || type == 'o' || type == 'g';
        test::fuzz_check(!signature.empty(), "an element has a signature");
        check_getters<bool>(item, type == 'b');
        check_getters<uint8_t>(item, type == 'y');
        check_getters<int16_t>(item, type == 'n');
        check_getters<uint16_t>(item, type == 'q');
        check_getters<int32_t>(item, type == 'i');
        check_getters<uint32_t>(item, type == 'u');
        check_getters<int64_t>(item, type == 'x');
        check_getters<uint64_t>(item, type == 't');
        check_getters<double>(item, type == 'd');
        check_getters<std::string>(item, text);
        check_dict<std::string>(item);
        check_dict<uint8_t>(item);
        check_dict<uint16_t>(item);
        check_dict<int32_t>(item);
        check_dict<bool>(item);
        check_dict<uint64_t>(item);
        check_dict<double>(item);
        (void)item.get_unix_fd();
        auto sub = item.recurse();
        test::fuzz_check(sub.has_value() == (type == 'a' || type == 'r' || type == 'v' || type == 'e'),
                         "only a container is entered");
        if (sub)
            walk(*sub);
        test::fuzz_check(item.type() == type && item.signature() == signature, "reading does not move the iter");
    }
    test::fuzz_check(iter.type() == '\0' && !iter.next() && iter.signature().empty(), "the end stays the end");
}

void check_message(const Message & message)
{
    Iter iter(message);
    std::string signatures;
    Iter count(message);
    for (Iter & item : count)
        signatures += item.signature();
    test::fuzz_check(signatures == message.signature(), "the elements make the signature of the message");
    walk(iter);
    (void)message.path();
    (void)message.member();
    (void)message.to_error();
    (void)message.changed_property("a", "a");
}

::DBusMessage *build_message(FuzzedDataProvider & provider)
{
    const bool signal = provider.ConsumeBool();
    ::DBusMessage *message = signal
                                 ? dbus_message_new_signal("/a", "org.freedesktop.DBus.Properties", "PropertiesChanged")
                                 : dbus_message_new_method_call("a.b", "/a", "a.b", "a");
    test::fuzz_check(message != nullptr, "a message is created");
    ::DBusMessageIter iter;
    dbus_message_iter_init_append(message, &iter);
    if (signal && provider.ConsumeBool())
    {
        // the shape changed_property() reads
        append_basic(iter, 's', "a");
        append_value(provider, iter, "a{sv}");
        append_value(provider, iter, "as");
    }
    const int count = provider.ConsumeIntegralInRange<int>(0, 3);
    for (int index = 0; index < count; ++index)
        append_value(provider, iter, make_signature(provider, 0));
    dbus_message_set_serial(message, 1);
    return message;
}
} // namespace

extern "C" int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    FuzzedDataProvider provider(data, size);
    const int mode = provider.ConsumeIntegralInRange<int>(0, 2);
    std::vector<char> bytes;
    if (mode == 0)
        bytes = provider.ConsumeRemainingBytes<char>();
    else
    {
        ::DBusMessage *built = build_message(provider);
        if (mode == 1)
        {
            check_message(adopt_message(built));
            return 0;
        }
        char *marshaled = nullptr;
        int length = 0;
        test::fuzz_check(dbus_message_marshal(built, &marshaled, &length), "a message is marshaled");
        bytes.assign(marshaled, marshaled + length);
        dbus_free(marshaled);
        dbus_message_unref(built);
        // bytes changed on the wire
        while (provider.remaining_bytes() >= 3)
        {
            const size_t at = provider.ConsumeIntegral<uint16_t>() % bytes.size();
            bytes[at] = static_cast<char>(provider.ConsumeIntegral<uint8_t>());
        }
    }
    // libdbus aborts on the null pointer of an empty vector
    if (bytes.empty())
        return 0;
    ::DBusError error;
    dbus_error_init(&error);
    ::DBusMessage *message = dbus_message_demarshal(bytes.data(), static_cast<int>(bytes.size()), &error);
    if (message == nullptr)
        dbus_error_free(&error);
    else
        check_message(adopt_message(message));
    return 0;
}
