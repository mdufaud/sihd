#include <algorithm>
#include <stdexcept>
#include <vector>

#include <gtest/gtest.h>

#include <sihd/util/Logger.hpp>
#include <sihd/util/Version.hpp>

namespace test
{
SIHD_LOGGER;
using namespace sihd::util;
class TestVersion: public ::testing::Test
{
    protected:
        TestVersion() { LoggerManager::stream(); }

        virtual ~TestVersion() { LoggerManager::clear_loggers(); }

        virtual void SetUp() {}

        virtual void TearDown() {}

        void expect_refused(std::string_view text, ErrorCode code, const std::string & message)
        {
            SCOPED_TRACE(text);
            Version version(1, 2, 3);

            const Result<void> parsed = version.from_str(text);

            ASSERT_FALSE(parsed.has_value());
            EXPECT_EQ(version.str(), "1.2.3");
            EXPECT_EQ(parsed.error().code, code);
            EXPECT_EQ(parsed.error().message, message);
        }

        void expect_invalid(std::string_view text)
        {
            this->expect_refused(text,
                                 ErrorCode::invalid_argument,
                                 fmt::format("cannot parse '{}' as a semantic version: expected "
                                             "major.minor.patch[-prerelease][+build]",
                                             text));
        }

        void expect_overflow(std::string_view text)
        {
            this->expect_refused(text,
                                 ErrorCode::overflow,
                                 fmt::format("version '{}' is over the limits: 64 bits per number, 128 characters of "
                                             "identifiers",
                                             text));
        }

        template <typename Build>
        std::string error_of(Build build)
        {
            try
            {
                build();
            }
            catch (const std::runtime_error & error)
            {
                return error.what();
            }
            return "";
        }
};

TEST_F(TestVersion, test_version_compare_at_compile_time)
{
    static_assert(Version(1, 2, 3) < Version(3, 0));
    static_assert(Version(1, 2, 3) < Version(1, 2, 4));
    static_assert(Version(1, 9, 9) < Version(1, 10));
    static_assert(Version(2) > Version(1, 99, 99));
    static_assert(Version(3) == Version(3, 0, 0));
    static_assert(Version(3, 0, 1) != Version(3));
    static_assert(Version(3) <= Version(3, 0));
    static_assert(Version(3, 1) >= Version(3, 0, 9));
    static_assert(Version() == Version(0, 0, 0));

    static_assert(Version("4.0.0-unreleased") < Version(4));
    static_assert(Version("4.0.0-unreleased") > Version(3, 99, 99));
}

TEST_F(TestVersion, test_version_build_is_ignored_by_compare)
{
    static_assert(Version("4.0.0+abc") == Version("4.0.0+def"));
    static_assert(Version("4.0.0+abc") == Version(4));
    static_assert(Version("4.0.0-rc.1+abc") == Version("4.0.0-rc.1"));
    static_assert(Version("4.0.0-rc.1+abc") < Version("4.0.0+abc"));
}

TEST_F(TestVersion, test_version_precedence)
{
    // the chains of semver.org, item 11, then the cases they leave out
    const std::vector<std::string> ordered {
        "1.0.0-1",
        "1.0.0-2",
        "1.0.0-10",
        "1.0.0-99999999999999999999998",
        "1.0.0-99999999999999999999999",
        "1.0.0-RC",
        "1.0.0-alpha",
        "1.0.0-alpha.1",
        "1.0.0-alpha.beta",
        "1.0.0-beta",
        "1.0.0-beta.2",
        "1.0.0-beta.11",
        "1.0.0-rc.1",
        "1.0.0-rc10",
        "1.0.0-rc2",
        "1.0.0-unreleased",
        "1.0.0",
        "2.0.0",
        "2.1.0",
        "2.1.1",
    };

    for (size_t left = 0; left < ordered.size(); ++left)
    {
        for (size_t right = 0; right < ordered.size(); ++right)
        {
            SCOPED_TRACE(ordered[left] + " and " + ordered[right]);
            EXPECT_EQ(Version(ordered[left]) <=> Version(ordered[right]), left <=> right);
        }
    }
}

TEST_F(TestVersion, test_version_sort)
{
    std::vector<Version> versions {Version(3), Version(1, 10), Version("3.0.0-rc.1"), Version(1, 9)};

    std::sort(versions.begin(), versions.end());

    EXPECT_EQ(versions, (std::vector<Version> {Version(1, 9), Version(1, 10), Version("3.0.0-rc.1"), Version(3)}));
}

TEST_F(TestVersion, test_version_fields)
{
    constexpr Version version("4.1.2-rc.1+build.5");

    EXPECT_EQ(version.major, 4u);
    EXPECT_EQ(version.minor, 1u);
    EXPECT_EQ(version.patch, 2u);
    EXPECT_EQ(version.prerelease(), "rc.1");
    EXPECT_EQ(version.build(), "build.5");
    EXPECT_EQ(Version(3, 0).str(), "3.0.0");
    EXPECT_EQ(Version(3, 0).prerelease(), "");
    EXPECT_EQ(Version(3, 0).build(), "");
}

TEST_F(TestVersion, test_version_from_str)
{
    // valid list of the regex linked by semver.org
    for (const char *text : {
             "0.0.4",
             "1.2.3",
             "10.20.30",
             "1.1.2-prerelease+meta",
             "1.1.2+meta",
             "1.1.2+meta-valid",
             "1.0.0-alpha",
             "1.0.0-alpha.beta.1",
             "1.0.0-alpha0.valid",
             "1.0.0-alpha.0valid",
             "1.0.0-alpha-a.b-c-somethinglong+build.1-aef.1-its-okay",
             "1.0.0-rc.1+build.1",
             "10.2.3-DEV-SNAPSHOT",
             "1.2.3-SNAPSHOT-123",
             "2.0.0+build.1848",
             "2.0.1-alpha.1227",
             "1.0.0-alpha+beta",
             "1.2.3----RC-SNAPSHOT.12.9.1--.12+788",
             "1.2.3----R-S.12.9.1--.12+meta",
             "1.2.3----RC-SNAPSHOT.12.9.1--.12",
             "1.0.0+0.build.1-rc.10000aaa-kk-0.1",
             "1.0.0-0A.is.legal",
             "1.0.0-0",
             "1.0.0-alpha+001",
             "4.0.0-unreleased",
             "18446744073709551615.0.1",
         })
    {
        SCOPED_TRACE(text);
        Version version;

        ASSERT_TRUE(version.from_str(text).has_value());
        EXPECT_EQ(version.str(), text);
    }
}

TEST_F(TestVersion, test_version_from_str_replaces_the_suffix)
{
    Version version("1.0.0-alpha+build");

    ASSERT_TRUE(version.from_str("2.0.0").has_value());

    EXPECT_EQ(version.str(), "2.0.0");
}

TEST_F(TestVersion, test_version_from_str_invalid)
{
    // invalid list of the regex linked by semver.org
    for (const char *text : {
             "1",           "1.2",           "1.2.3-0123",     "1.2.3-0123.0123",
             "1.1.2+.123",  "+invalid",      "-invalid",       "-invalid+invalid",
             "-invalid.01", "alpha",         "alpha.beta",     "alpha.beta.1",
             "alpha+beta",  "alpha_beta",    "alpha.",         "1.0.0-alpha_beta",
             "-alpha.",     "1.0.0-alpha..", "1.0.0-alpha..1", "1.0.0-alpha.......1",
             "01.1.1",      "1.01.1",        "1.1.01",         "",
             "..",          "1.2.",          "1.2.3.4",        "1.2.3-",
             "1.2.3+",      "1.2.3-+build",  "1.2.3+a+b",      "1.2.3-.a",
             "v1.2.3",      " 1.2.3",        "1.2.3 ",         "1.-2.3",
             "1.2.+3",
         })
        this->expect_invalid(text);
}

TEST_F(TestVersion, test_version_from_str_overflow)
{
    const std::string longest = "1.0.0-a+" + std::string(127, 'b');

    EXPECT_EQ(Version(longest).str(), longest);

    this->expect_overflow(longest + "b");
    this->expect_overflow("1.18446744073709551616.0");
    this->expect_overflow("99999999999999999999999.999999999999999999.99999999999999999");
}

TEST_F(TestVersion, test_version_text_constructor)
{
    EXPECT_EQ(Version("1.2.3"), Version(1, 2, 3));
    EXPECT_THROW(Version("1.2"), std::runtime_error);
}

TEST_F(TestVersion, test_version_identifiers_constructor)
{
    static_assert(Version(4, 0, 0, "unreleased") < Version(4));
    static_assert(Version(4, 0, 0, "", "abc") == Version(4));

    EXPECT_EQ(Version(4, 0, 0, "rc.1").str(), "4.0.0-rc.1");
    EXPECT_EQ(Version(4, 0, 0, "rc.1", "build.05").str(), "4.0.0-rc.1+build.05");
    EXPECT_EQ(Version(4, 0, 0, "", "abc").str(), "4.0.0+abc");
    EXPECT_EQ(Version(4, 0, 0, "", "").str(), "4.0.0");

    EXPECT_THROW(Version(4, 0, 0, "-rc..1"), std::runtime_error);
    EXPECT_THROW(Version(4, 0, 0, "01"), std::runtime_error);
    EXPECT_THROW(Version(4, 0, 0, "rc+1"), std::runtime_error);
    EXPECT_THROW(Version(4, 0, 0, "rc", "a_b"), std::runtime_error);

    const std::string too_long(128, 'b');
    EXPECT_EQ(this->error_of([] { Version(4, 0, 0, "rc", "a_b"); }),
              "pre-release 'rc' and build 'a_b' are no semantic version identifiers");
    EXPECT_EQ(this->error_of([&too_long] { Version(4, 0, 0, "a", too_long); }),
              fmt::format("pre-release 'a' and build '{}' are over 128 characters", too_long));
}

TEST_F(TestVersion, test_version_sihd)
{
    static_assert(sihd_version.major == SIHD_VERSION_MAJOR);
    static_assert(sihd_version.minor == SIHD_VERSION_MINOR);
    static_assert(sihd_version.patch == SIHD_VERSION_PATCH);
    static_assert(sihd_version > Version());

    EXPECT_EQ(sihd_version.str(), SIHD_VERSION_STRING);
}

} // namespace test
