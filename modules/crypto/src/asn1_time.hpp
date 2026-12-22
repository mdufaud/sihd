#ifndef __SIHD_CRYPTO_ASN1_TIME_HPP__
#define __SIHD_CRYPTO_ASN1_TIME_HPP__

#include <sihd/util/Timestamp.hpp>

#include <openssl/asn1.h>

namespace sihd::crypto
{

// clock skew tolerated around the thisUpdate/nextUpdate of OCSP responses and CRLs
inline constexpr long validity_leeway_seconds = 300;
// thisUpdate age accepted when the answer names no nextUpdate
inline constexpr long max_age_without_next_update_seconds = 7 * 24 * 3600;

// 0 when the time is absent or unreadable
sihd::util::Timestamp asn1_time_to_timestamp(const ASN1_TIME *time);

} // namespace sihd::crypto

#endif
