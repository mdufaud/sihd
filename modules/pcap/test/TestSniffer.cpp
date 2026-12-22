#include <gtest/gtest.h>

#include <sihd/pcap/PcapInterfaces.hpp>
#include <sihd/pcap/Sniffer.hpp>
#include <sihd/sys/os.hpp>
#include <sihd/util/Handler.hpp>
#include <sihd/util/Logger.hpp>
#include <sihd/util/build.hpp>

namespace test
{
SIHD_NEW_LOGGER("test");
using namespace sihd::pcap;
using namespace sihd::sys;
using namespace sihd::util;
class TestSniffer: public ::testing::Test
{
    protected:
        TestSniffer() { LoggerManager::stream(); }

        virtual ~TestSniffer() { LoggerManager::clear_loggers(); }

        virtual void SetUp() {}

        virtual void TearDown() {}
};

TEST_F(TestSniffer, test_sniffer_interfaces)
{
    PcapInterfaces pcapif;

    for (const PcapIFace & iface : pcapif.ifaces())
    {
        SIHD_LOG(debug, "Interface: {}", iface.dump());
        for (const auto & addr : iface.addresses())
        {
            if (!addr.addr.empty())
                SIHD_LOG(debug, "Addr: {}", addr.addr.str());
            if (!addr.broadaddr.empty())
                SIHD_LOG(debug, "    broadcast: {}", addr.broadaddr.str());
            if (!addr.dstaddr.empty())
                SIHD_LOG(debug, "    dst: {}", addr.dstaddr.str());
            if (!addr.netmask.empty())
                SIHD_LOG(debug, "    netmask: {}", addr.netmask.str());
        }
    }
}

TEST_F(TestSniffer, test_sniffer_inject_not_open)
{
    Sniffer sniffer("sniffer");
    const std::string frame = "frame";

    auto injected = sniffer.inject({frame.data(), frame.size()});

    ASSERT_FALSE(injected.has_value());
    EXPECT_EQ(injected.error().code, ErrorCode::not_initialized);
}

TEST_F(TestSniffer, test_sniffer_not_open)
{
    Sniffer sniffer("sniffer");

    sniffer.interrupt();

    auto activated = sniffer.activate();
    ASSERT_FALSE(activated.has_value());
    EXPECT_EQ(activated.error().code, ErrorCode::not_initialized);
    EXPECT_FALSE(sniffer.sniff());
    EXPECT_FALSE(sniffer.start());
}

TEST_F(TestSniffer, test_sniffer_setters_refuse_before_open)
{
    EXPECT_EXIT(
        {
            Sniffer sniffer("sniffer");
            const bool refused = !sniffer.set_promiscuous(true) && !sniffer.set_monitor(true)
                                 && !sniffer.set_immediate(true) && !sniffer.set_snaplen(128)
                                 && !sniffer.set_timeout(10) && !sniffer.set_buffer_size(4096)
                                 && !sniffer.set_datalink(1) && !sniffer.set_filter("ip")
                                 && !sniffer.stats().has_value();
            std::_Exit(refused ? EXIT_SUCCESS : EXIT_FAILURE);
        },
        testing::ExitedWithCode(EXIT_SUCCESS),
        "");
}

TEST_F(TestSniffer, test_sniffer_filter_refused_before_activation)
{
    if constexpr (build::is_windows)
        GTEST_SKIP() << "no capture support on windows";
    if (os::is_run_by_qemu())
        GTEST_SKIP() << "qemu-user has no SIOCETHTOOL: pcap_create fails on ENOTTY";

    EXPECT_EXIT(
        {
            Sniffer sniffer("sniffer");
            const bool refused = sniffer.open("lo").has_value() && !sniffer.set_filter("not a filter");
            std::_Exit(refused ? EXIT_SUCCESS : EXIT_FAILURE);
        },
        testing::ExitedWithCode(EXIT_SUCCESS),
        "");
}

TEST_F(TestSniffer, test_sniffer_loopback_cannot_monitor)
{
    if constexpr (build::is_windows)
        GTEST_SKIP() << "no capture support on windows";
    if (os::is_run_by_qemu())
        GTEST_SKIP() << "qemu-user has no SIOCETHTOOL: pcap_create fails on ENOTTY";

    Sniffer sniffer("sniffer");
    ASSERT_TRUE(sniffer.open("lo").has_value());

    EXPECT_FALSE(sniffer.can_monitor());
}

} // namespace test
