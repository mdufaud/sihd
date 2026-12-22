#include <windows.h>

#include <algorithm>
#include <string>

#include <gtest/gtest.h>

#include <sihd/sys/clipboard.hpp>
#include <sihd/sys/os.hpp>
#include <sihd/util/Defer.hpp>
#include <sihd/util/Logger.hpp>
#include <sihd/util/mime.hpp>

namespace test
{
using namespace sihd::util;
using namespace sihd::sys;

class TestClipboardWindows: public ::testing::Test
{
    protected:
        TestClipboardWindows() { LoggerManager::stream(); }

        virtual ~TestClipboardWindows() { LoggerManager::clear_loggers(); }

        virtual void SetUp()
        {
            if (!clipboard::supported())
                GTEST_SKIP() << "no clipboard backend compiled in";
        }
};

TEST_F(TestClipboardWindows, test_text_without_terminator_stops_at_allocation_end)
{
    if (os::is_run_by_wine())
        GTEST_SKIP() << "wine terminates the clipboard text itself";
    constexpr size_t filled_characters = 4096;
    constexpr size_t kept_characters = 8;
    HGLOBAL memory = GlobalAlloc(GMEM_MOVEABLE, filled_characters * sizeof(wchar_t));
    ASSERT_NE(memory, nullptr);
    wchar_t *text = static_cast<wchar_t *>(GlobalLock(memory));
    std::fill_n(text, filled_characters, L'a');
    GlobalUnlock(memory);
    // shrinking in place leaves non zero characters right after the block
    memory = GlobalReAlloc(memory, kept_characters * sizeof(wchar_t), GMEM_MOVEABLE);
    ASSERT_NE(memory, nullptr);
    // without an owner window EmptyClipboard makes SetClipboardData fail
    HWND owner = CreateWindowExA(0, "STATIC", nullptr, 0, 0, 0, 0, 0, HWND_MESSAGE, nullptr, nullptr, nullptr);
    ASSERT_NE(owner, nullptr);
    Defer destroy_owner([owner] { DestroyWindow(owner); });
    ASSERT_TRUE(OpenClipboard(owner));
    ASSERT_TRUE(EmptyClipboard());
    ASSERT_NE(SetClipboardData(CF_UNICODETEXT, memory), nullptr);
    ASSERT_TRUE(CloseClipboard());

    const auto contents = clipboard::get_raw({mime::utf8_text});

    ASSERT_EQ(contents.size(), 1u);
    EXPECT_EQ(clipboard::to_text(contents[0]).value_or(""), "aaaaaaaa");
}

} // namespace test
