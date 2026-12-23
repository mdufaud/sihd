#include <array>
#include <cstddef>
#include <cstdint>
#include <fuzz_helper.hpp>
#include <vector>

#include <sihd/sys/Bitmap.hpp>
#include <sihd/util/ArrayView.hpp>
#include <sihd/util/endian.hpp>

#include <fuzzer/FuzzedDataProvider.h>

using namespace sihd::sys;
using namespace sihd::util;

namespace
{
void put_le(std::vector<uint8_t> & out, uint32_t value, size_t size)
{
    out.resize(out.size() + size);
    endian::write_le(value, out.data() + out.size() - size, size);
}

// a well formed header whose sizes and offsets may lie
std::vector<uint8_t> make_bmp(FuzzedDataProvider & provider)
{
    constexpr std::array<uint16_t, 8> depths = {1, 4, 8, 16, 24, 32, 0, 2};
    std::vector<uint8_t> out = {'B', 'M'};
    put_le(out, provider.ConsumeIntegral<uint32_t>(), 4);
    put_le(out, 0, 4);
    put_le(out, provider.ConsumeIntegralInRange<uint32_t>(0, 2048), 4);
    put_le(out, provider.ConsumeBool() ? 40 : provider.ConsumeIntegralInRange<uint32_t>(0, 256), 4);
    put_le(out, static_cast<uint32_t>(provider.ConsumeIntegralInRange<int32_t>(-2, 64)), 4);
    put_le(out, static_cast<uint32_t>(provider.ConsumeIntegralInRange<int32_t>(-64, 64)), 4);
    put_le(out, 1, 2);
    put_le(out, provider.PickValueInArray(depths), 2);
    put_le(out, provider.ConsumeBool() ? 0 : provider.ConsumeIntegralInRange<uint32_t>(0, 4), 4);
    put_le(out, 0, 4);
    put_le(out, 0, 4);
    put_le(out, 0, 4);
    put_le(out, provider.ConsumeBool() ? 0 : provider.ConsumeIntegralInRange<uint32_t>(0, 300), 4);
    put_le(out, 0, 4);
    const std::vector<uint8_t> rest = provider.ConsumeRemainingBytes<uint8_t>();
    out.insert(out.end(), rest.begin(), rest.end());
    return out;
}

void check_bitmap(const std::vector<uint8_t> & bytes)
{
    Bitmap bitmap;
    if (!bitmap.read_bmp_data(ArrByteView(bytes)))
    {
        test::fuzz_check(bitmap.empty() && bitmap.width() == 0 && bitmap.height() == 0,
                         "a refused bitmap is left empty");
        return;
    }
    // one bit per pixel is the smallest storage
    test::fuzz_check(bitmap.width() > 0 && bitmap.height() > 0 && bitmap.width() * bitmap.height() <= bytes.size() * 8,
                     "the dimensions are bounded by the input");
    test::fuzz_check(bitmap.data().size() == bitmap.width() * bitmap.height() * bitmap.byte_per_pixel(),
                     "the buffer holds every pixel");
    (void)bitmap.get(0, 0);
    (void)bitmap.get(bitmap.width() - 1, bitmap.height() - 1);
    test::fuzz_check(!bitmap.is_accessible(bitmap.width(), 0) && !bitmap.is_accessible(0, bitmap.height()),
                     "a pixel past the edges is not accessible");

    const Bitmap::PixelBuffer saved = bitmap.to_bmp_data();
    Bitmap read_back;
    test::fuzz_check(read_back.read_bmp_data(ArrByteView(saved)), "a saved bitmap is read back");
    test::fuzz_check(read_back.width() == bitmap.width() && read_back.height() == bitmap.height()
                         && read_back.data() == bitmap.data(),
                     "saving then reading keeps the pixels");
}
} // namespace

extern "C" int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    FuzzedDataProvider provider(data, size);
    if (provider.ConsumeBool())
        check_bitmap(make_bmp(provider));
    else
        check_bitmap(provider.ConsumeRemainingBytes<uint8_t>());
    return 0;
}
