#include <gtest/gtest.h>

#include <sihd/util/build.hpp>
#include <sihd/util/locale.hpp>

namespace test
{

using namespace sihd::util;

class TestLocale: public ::testing::Test
{
    protected:
        TestLocale() {}

        virtual ~TestLocale() {}

        virtual void SetUp() {}

        virtual void TearDown() {}
};

TEST_F(TestLocale, test_locale_normalize_name)
{
    EXPECT_EQ(locale::normalize_locale_name("C"), "C");
    EXPECT_EQ(locale::normalize_locale_name("POSIX"), "POSIX");
    EXPECT_EQ(locale::normalize_locale_name(""), "");
    if constexpr (build::is_windows)
    {
        EXPECT_EQ(locale::normalize_locale_name("en_US.UTF-8"), "en-US");
        EXPECT_EQ(locale::normalize_locale_name("fr_FR.ISO-8859-1"), "fr-FR");
        EXPECT_EQ(locale::normalize_locale_name("de_DE"), "de-DE");
    }
    else
    {
        EXPECT_EQ(locale::normalize_locale_name("en_US.UTF-8"), "en_US.UTF-8");
        EXPECT_EQ(locale::normalize_locale_name("fr_FR.ISO-8859-1"), "fr_FR.ISO-8859-1");
        EXPECT_EQ(locale::normalize_locale_name("de_DE"), "de_DE");
    }
}

TEST_F(TestLocale, test_locale_create_classic)
{
    auto loc_c = locale::create_locale("C");
    EXPECT_NO_THROW(locale::create_locale("C"));

    auto loc_posix = locale::create_locale("POSIX");
    EXPECT_NO_THROW(locale::create_locale("POSIX"));

    auto loc_classic = locale::create_locale("");
    EXPECT_NO_THROW(locale::create_locale(""));
}

TEST_F(TestLocale, test_locale_create_throws_on_invalid)
{
    if constexpr (build::is_emscripten || build::is_musl)
    {
        GTEST_SKIP() << "emscripten/musl libc++ ships no locale data: std::locale(invalid) "
                        "silently yields the C locale instead of throwing";
    }
    EXPECT_THROW(locale::create_locale("this_does_not_exist_XYZ.UTF-99"), std::runtime_error);
}

TEST_F(TestLocale, test_locale_create_with_name)
{
    std::locale loc;
    try
    {
        loc = locale::create_locale("en_US.UTF-8");
    }
    catch (const std::runtime_error &)
    {
        GTEST_SKIP() << "locale en_US.UTF-8 is not available on this system";
    }

    EXPECT_EQ(loc.name(), locale::normalize_locale_name("en_US.UTF-8"));
}

} // namespace test
