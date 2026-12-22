#ifndef __SIHD_SYS_LINUX_MIME_FETCH_HPP__
#define __SIHD_SYS_LINUX_MIME_FETCH_HPP__

#include <cstddef>
#include <string>
#include <utility>
#include <vector>

namespace sihd::sys::internal
{

// bytes of one clipboard read, all mimes together: the selection owner is not trusted
inline constexpr size_t max_clipboard_bytes = 64 * 1024 * 1024;

using MimeLabel = std::pair<std::string, std::string>;

// offered-labeled when nothing is wanted, else the wanted mimes the offer advertises
std::vector<MimeLabel> mimes_to_fetch(const std::vector<std::string> & offered,
                                      const std::vector<std::string_view> & wanted_mimes);

} // namespace sihd::sys::internal

#endif
