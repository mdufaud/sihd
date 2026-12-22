#include <array>

#include <gtest/gtest.h>

#include <sihd/util/DynMessage.hpp>
#include <sihd/util/Logger.hpp>
#include <sihd/util/Message.hpp>
#include <sihd/util/MessageField.hpp>
#include <sihd/util/array_utils.hpp>

namespace test
{
SIHD_LOGGER;
using namespace sihd::util;
class TestMessage: public ::testing::Test
{
    protected:
        TestMessage() { LoggerManager::stream(); }

        virtual ~TestMessage() { LoggerManager::clear_loggers(); }

        virtual void SetUp() {}

        virtual void TearDown() {}
};

namespace
{

struct DynPacket
{
        bool active;
        int size;
} __attribute__((packed));

struct WaterfallMsg1
{
        int magic;
        char str[200];
} __attribute__((packed));

struct WaterfallMsg2
{
        bool b;
        double d[2];
        short s;
        WaterfallMsg1 msg;
        WaterfallMsg1 othermsg;
} __attribute__((packed));

} // namespace

TEST_F(TestMessage, test_message_errors) {}

TEST_F(TestMessage, test_message_clone_before_finish)
{
    Message message("message");
    EXPECT_TRUE(message.add_field<int32_t>("values", 3));
    std::unique_ptr<IMessageField> clone(message.clone());
    ASSERT_NE(clone, nullptr);
    EXPECT_EQ(clone->field_byte_size(), 12u);
    EXPECT_TRUE(clone->finish());
}

TEST_F(TestMessage, test_message_removed_field_size)
{
    Message message("message");
    EXPECT_TRUE(message.add_field<int32_t>("first"));
    EXPECT_TRUE(message.add_field<int32_t>("second"));
    EXPECT_TRUE(message.remove_child("first"));
    EXPECT_EQ(message.field_byte_size(), 4u);
    EXPECT_TRUE(message.finish());
    EXPECT_EQ(message.array()->byte_size(), 4u);
}

TEST_F(TestMessage, test_dynmessage)
{
    DynMessage msg1("msg1");

    EXPECT_TRUE(msg1.add_field<bool>("active"));
    EXPECT_TRUE(msg1.add_field<int>("size"));
    EXPECT_TRUE(msg1.add_field<char>("str", 5));

    EXPECT_TRUE(msg1.add_rule("active", [](DynMessage & msg, const IMessageField & ifield) {
        const MessageField & field = dynamic_cast<const MessageField &>(ifield);
        return msg.hide_field("str", !field.read_value<bool>(0));
    }));

    EXPECT_TRUE(msg1.add_rule("size", [](DynMessage & msg, const IMessageField & ifield) {
        const MessageField & field = dynamic_cast<const MessageField &>(ifield);
        return msg.find<MessageField>("str")->field_resize(field.read_value<int>(0));
    }));

    EXPECT_TRUE(msg1.finish());

    SIHD_COUT("{}\n", msg1.tree_desc_str());

    DynPacket test;
    test.active = false;
    test.size = 0;

    MessageField *activefield = msg1.find<MessageField>("active");
    MessageField *sizefield = msg1.find<MessageField>("size");
    MessageField *strfield = msg1.find<MessageField>("str");

    ASSERT_NE(activefield, nullptr);
    ASSERT_NE(sizefield, nullptr);
    ASSERT_NE(strfield, nullptr);

    ASSERT_EQ(msg1.field_byte_size(), 0u);

    EXPECT_TRUE(msg1.field_read_from(&test, sizeof(test)));
    EXPECT_EQ(activefield->read_value<bool>(0), false);

    ASSERT_EQ(msg1.field_byte_size(), sizeof(bool) + sizeof(int));

    char hw[] = "hello world";
    char buffer[sizeof(DynPacket) + sizeof(hw)];
    DynPacket *test2 = (DynPacket *)&buffer[0];
    test2->active = true;
    test2->size = sizeof(hw);
    strcpy(buffer + sizeof(DynPacket), hw);

    EXPECT_TRUE(msg1.field_read_from(&buffer, sizeof(buffer)));

    ASSERT_EQ(msg1.field_byte_size(), sizeof(buffer));

    SIHD_COUT("{}\n", msg1.tree_desc_str());

    EXPECT_EQ(activefield->read_value<bool>(0), true);
    EXPECT_EQ(sizefield->read_value<int>(0), (int)sizeof(hw));
    EXPECT_TRUE(strfield->array()->is_bytes_equal(hw, sizeof(hw)));
}

TEST_F(TestMessage, test_message_waterfall)
{
    Message msg1("msg1");

    EXPECT_TRUE(msg1.add_field<int>("magic"));
    EXPECT_TRUE(msg1.add_field<char>("str", 200));
    EXPECT_TRUE(msg1.finish());

    SIHD_COUT("{}\n", msg1.tree_desc_str());

    EXPECT_EQ(msg1.field_byte_size(), sizeof(int) + 200 * sizeof(char));
    EXPECT_EQ(msg1.field_byte_size(), sizeof(WaterfallMsg1));

    Message msg2("msg2");

    EXPECT_TRUE(msg2.add_field<bool>("b"));
    EXPECT_TRUE(msg2.add_field<double>("d", 2));
    EXPECT_TRUE(msg2.add_field<short>("s"));
    EXPECT_TRUE(msg2.add_field("msg", msg1.clone()));
    EXPECT_TRUE(msg2.add_field("othermsg", msg1.clone()));
    EXPECT_TRUE(msg2.finish());

    SIHD_COUT("{}\n", msg2.tree_desc_str());

    EXPECT_EQ(msg2.field_byte_size(), msg1.field_byte_size() * 2 + sizeof(bool) + sizeof(double) * 2 + sizeof(short));

    EXPECT_EQ(msg2.field_byte_size(), sizeof(WaterfallMsg2));

    WaterfallMsg2 test;
    test.b = true;
    test.d[0] = 1.0;
    test.d[1] = 2.0;
    test.s = 20;
    test.msg.magic = 0xcafe;
    memset(test.msg.str, 0, sizeof(test.msg.str));
    strcpy(test.msg.str, "hello world");
    test.othermsg.magic = 0xefac;
    memset(test.othermsg.str, 0, sizeof(test.othermsg.str));
    strcpy(test.othermsg.str, "toto");

    EXPECT_TRUE(msg2.field_read_from(&test, sizeof(test)));

    MessageField *bfield = msg2.find<MessageField>("b");
    MessageField *dfield = msg2.find<MessageField>("d");
    MessageField *sfield = msg2.find<MessageField>("s");
    Message *msgfield = msg2.find<Message>("msg");
    Message *othermsgfield = msg2.find<Message>("othermsg");

    ASSERT_NE(bfield, nullptr);
    ASSERT_NE(dfield, nullptr);
    ASSERT_NE(sfield, nullptr);
    ASSERT_NE(msgfield, nullptr);
    ASSERT_NE(othermsgfield, nullptr);

    EXPECT_EQ(bfield->read_value<bool>(0), true);
    EXPECT_EQ(dfield->read_value<double>(0), 1.0);
    EXPECT_EQ(dfield->read_value<double>(1), 2.0);
    EXPECT_EQ(sfield->read_value<short>(0), 20);

    MessageField *magicfield = msgfield->find<MessageField>("magic");
    MessageField *strfield = msgfield->find<MessageField>("str");
    ASSERT_NE(magicfield, nullptr);
    ASSERT_NE(strfield, nullptr);

    EXPECT_EQ(magicfield->read_value<int>(0), 0xcafe);
    EXPECT_TRUE(strfield->array()->is_bytes_equal("hello world", sizeof("hello world")));

    magicfield = othermsgfield->find<MessageField>("magic");
    strfield = othermsgfield->find<MessageField>("str");
    ASSERT_NE(magicfield, nullptr);
    ASSERT_NE(strfield, nullptr);

    EXPECT_EQ(magicfield->read_value<int>(0), 0xefac);
    EXPECT_TRUE(strfield->array()->is_bytes_equal("toto", sizeof("toto")));
}

TEST_F(TestMessage, test_message_simple)
{
    Message msg("message");

    EXPECT_TRUE(msg.add_field<bool>("bool"));
    EXPECT_TRUE(msg.add_field<uint32_t>("uint", 2));
    EXPECT_TRUE(msg.add_field<float>("float", 5));
    EXPECT_TRUE(msg.finish());

    SIHD_COUT("{}\n", msg.tree_str());

    EXPECT_EQ(msg.field_byte_size(), sizeof(bool) + sizeof(uint32_t) * 2 + sizeof(float) * 5);

    ArrByte buf;
    ArrBool barr;
    ArrUInt iarr;
    ArrFloat farr;

    buf.resize(1 + 2 * sizeof(int) + 5 * sizeof(float));
    EXPECT_TRUE(array_utils::distribute_array(buf, {{&barr, 1}, {&iarr, 2}, {&farr, 5}}));
    barr[0] = true;
    for (size_t i = 0; i < iarr.size(); ++i)
        array_utils::write(iarr, i, (uint32_t)(10 * i));
    for (size_t i = 0; i < farr.size(); ++i)
        array_utils::write(farr, i, (float)(3.0 + (0.1 * i)));

    EXPECT_EQ(buf.size(), msg.field_byte_size());

    ASSERT_TRUE(msg.field_read_from(buf.buf(), buf.size()));

    MessageField *bfield = msg.find<MessageField>("bool");
    MessageField *ifield = msg.find<MessageField>("uint");
    MessageField *ffield = msg.find<MessageField>("float");
    ASSERT_NE(bfield, nullptr);
    ASSERT_NE(ifield, nullptr);
    ASSERT_NE(ffield, nullptr);
    EXPECT_EQ(bfield->array()->buf(), msg.array()->buf());
    EXPECT_EQ(ifield->array()->buf(), msg.array()->buf() + 1);
    EXPECT_EQ(ffield->array()->buf(), msg.array()->buf() + 1 + (2 * sizeof(int)));

    EXPECT_EQ(bfield->read_value<bool>(0), true);
    for (size_t i = 0; i < iarr.size(); ++i)
        EXPECT_EQ(ifield->read_value<uint32_t>(i), 10u * i);
    for (size_t i = 0; i < farr.size(); ++i)
        EXPECT_FLOAT_EQ(ffield->read_value<float>(i), 3.0 + (0.1 * i));
}

TEST_F(TestMessage, test_message_bytes)
{
    Message msg("message");
    ASSERT_TRUE(msg.add_field<uint8_t>("mac", 6));
    ASSERT_TRUE(msg.add_field<uint16_t>("port"));
    ASSERT_TRUE(msg.finish());
    const std::vector<uint8_t> mac {0x02, 0x11, 0x22, 0x33, 0x44, 0x55};

    EXPECT_TRUE(msg.set_bytes("mac", mac));
    EXPECT_TRUE(msg.set_bytes("mac", std::vector<uint8_t> {0x0a, 0x0b}));

    const ArrUByteView bytes = msg.get_bytes("mac");
    EXPECT_EQ(std::vector<uint8_t>(bytes.begin(), bytes.end()),
              std::vector<uint8_t>({0x0a, 0x0b, 0x22, 0x33, 0x44, 0x55}));
    EXPECT_FALSE(msg.set_bytes("mac", std::vector<uint8_t>(7, 0)));
    EXPECT_FALSE(msg.set_bytes("nothing", mac));
    EXPECT_THROW(msg.get_bytes("nothing"), std::invalid_argument);
}

TEST_F(TestMessage, test_message_refuses_fields_once_finished)
{
    Message msg("message");
    ASSERT_TRUE(msg.add_field<uint32_t>("first"));
    ASSERT_TRUE(msg.finish());

    EXPECT_FALSE(msg.add_field<uint32_t>("second"));

    EXPECT_EQ(msg.field_byte_size(), 4u);
    EXPECT_EQ(msg.to_bytes().size(), 4u);
}

TEST_F(TestMessage, test_message_bytes_of_an_unfinished_field_are_empty)
{
    Message msg("message");
    ASSERT_TRUE(msg.add_field<uint32_t>("pair", 2));

    const ArrUByteView bytes = msg.get_bytes("pair");

    EXPECT_EQ(bytes.size(), 0u);
}

TEST_F(TestMessage, test_message_for_each_record)
{
    Message msg("record");
    ASSERT_TRUE(msg.add_field<uint16_t>("id"));
    ASSERT_TRUE(msg.add_field<int8_t>("level"));
    ASSERT_TRUE(msg.finish());
    std::vector<uint8_t> records;
    for (const auto & [id, level] : {std::pair<uint16_t, int8_t> {1, -40}, {2, -70}})
    {
        msg.set<uint16_t>("id", id);
        msg.set<int8_t>("level", level);
        const std::vector<uint8_t> record = msg.to_bytes();
        records.insert(records.end(), record.begin(), record.end());
    }

    std::vector<std::pair<uint16_t, int8_t>> read;
    const bool walked = msg.for_each_record(records, [&read](const Message & record) {
        read.emplace_back(record.get<uint16_t>("id"), record.get<int8_t>("level"));
    });

    EXPECT_TRUE(walked);
    EXPECT_EQ(read, (std::vector<std::pair<uint16_t, int8_t>> {{1, -40}, {2, -70}}));
    EXPECT_TRUE(msg.for_each_record({}, [](const Message &) { ADD_FAILURE(); }));
    records.pop_back();
    EXPECT_FALSE(msg.for_each_record(records, [](const Message &) { ADD_FAILURE(); }));
}

TEST_F(TestMessage, test_dynmessage_rule_refuses_the_message)
{
    constexpr int max_size = 32;
    DynMessage msg("msg-refused");

    ASSERT_TRUE(msg.add_field<bool>("active"));
    ASSERT_TRUE(msg.add_field<int>("size"));
    ASSERT_TRUE(msg.add_field<char>("str", 5));
    ASSERT_TRUE(msg.add_rule("size", [](DynMessage & msg, const IMessageField & ifield) {
        const int size = dynamic_cast<const MessageField &>(ifield).read_value<int>(0);
        return size <= max_size && msg.find<MessageField>("str")->field_resize(size);
    }));
    ASSERT_TRUE(msg.finish());

    // large enough for both sizes: only the rule can stop the read
    std::array<uint8_t, 128> buffer {};
    auto *packet = reinterpret_cast<DynPacket *>(buffer.data());

    packet->size = max_size;
    EXPECT_TRUE(msg.field_read_from(buffer.data(), buffer.size()));

    packet->size = max_size + 1;
    EXPECT_FALSE(msg.field_read_from(buffer.data(), buffer.size()));
}
} // namespace test
