#include <algorithm>
#include <array>
#include <iterator>

#include <fmt/format.h>

#include <sihd/crypto/Certificate.hpp>
#include <sihd/crypto/OcspRequest.hpp>
#include <sihd/crypto/RevocationChecker.hpp>
#include <sihd/util/str.hpp>
#include <sihd/util/time.hpp>

#include <openssl/evp.h>
#include <openssl/x509.h>

using namespace sihd::util;
using enum sihd::util::ErrorCode;

namespace sihd::crypto
{

namespace
{

// the certificate digest, empty when it fails: an issuer name hash and a serial collide across issuers
std::string certificate_digest(const Certificate & cert)
{
    std::array<unsigned char, EVP_MAX_MD_SIZE> digest {};
    unsigned int len = 0;
    if (X509_digest(static_cast<X509 *>(cert.native()), EVP_sha256(), digest.data(), &len) != 1)
        return {};
    return std::string(reinterpret_cast<const char *>(digest.data()), len);
}

// RFC 5280 and 6960 locate CRLs and responders over http: any other scheme is never handed to a fetcher
std::vector<std::string> http_urls(const std::vector<std::string> & urls)
{
    std::vector<std::string> result;
    std::copy_if(urls.begin(), urls.end(), std::back_inserter(result), [](const std::string & url) {
        return url.starts_with("http://");
    });
    return result;
}

template <typename Cache>
void erase_expired(Cache & cache, Timestamp now)
{
    std::erase_if(cache, [now](const auto & entry) { return entry.second.expiry <= now; });
}

} // namespace

// every source that failed, in order: a forged or stale answer outweighs an unreachable source
class RevocationChecker::Failures
{
    public:
        void add(std::string_view source, const std::string & url, const Error & error)
        {
            _code = error.code;
            _rejected = _rejected || error.code == invalid_argument;
            _lines.emplace_back(fmt::format("{} {}: {}", source, url, error.message));
        }

        bool empty() const { return _lines.empty(); }

        Error error() const { return Error(_rejected ? invalid_argument : _code, "{}", str::join(_lines, "; ")); }

    private:
        std::vector<std::string> _lines;
        ErrorCode _code = none;
        bool _rejected = false;
};

RevocationChecker::RevocationChecker(): _mode(Mode::ocsp_then_crl), _max_cache_age(time::hours(1)) {}

void RevocationChecker::set_mode(Mode mode)
{
    std::lock_guard lock(_mutex);
    _mode = mode;
}

void RevocationChecker::set_ocsp_fetcher(OcspFetcher fetcher)
{
    std::lock_guard lock(_mutex);
    _ocsp_fetcher = std::move(fetcher);
}

void RevocationChecker::set_crl_fetcher(CrlFetcher fetcher)
{
    std::lock_guard lock(_mutex);
    _crl_fetcher = std::move(fetcher);
}

void RevocationChecker::set_max_cache_age(Duration age)
{
    std::lock_guard lock(_mutex);
    _max_cache_age = age;
}

Result<RevocationInfo> RevocationChecker::check(const std::vector<Certificate> & chain)
{
    if (chain.size() < 2 || !chain[0] || !chain[1])
        return std::unexpected(Error(invalid_argument, "revocation check needs the certificate and its issuer"));
    const Certificate & cert = chain[0];
    const std::string key = certificate_digest(cert);

    OcspFetcher ocsp_fetcher;
    CrlFetcher crl_fetcher;
    std::optional<RevocationInfo> ocsp_answer;
    {
        std::lock_guard lock(_mutex);
        if (_mode == Mode::ocsp || _mode == Mode::ocsp_then_crl)
            ocsp_fetcher = _ocsp_fetcher;
        if (_mode == Mode::crl || _mode == Mode::ocsp_then_crl)
            crl_fetcher = _crl_fetcher;
        auto it = key.empty() ? _ocsp_cache.end() : _ocsp_cache.find(key);
        if (ocsp_fetcher && it != _ocsp_cache.end() && it->second.expiry > Timestamp::now())
            ocsp_answer = it->second.info;
    }

    Failures failures;
    if (ocsp_fetcher && !ocsp_answer.has_value())
        ocsp_answer = this->_ask_ocsp(ocsp_fetcher, key, chain, failures);
    if (ocsp_answer.has_value() && (ocsp_answer->status != RevocationStatus::unknown || !crl_fetcher))
        return *ocsp_answer;

    std::optional<RevocationInfo> crl_answer;
    if (crl_fetcher)
        crl_answer = this->_ask_crl(crl_fetcher, chain, failures);
    if (crl_answer.has_value())
        return *crl_answer;

    if (ocsp_answer.has_value())
        return *ocsp_answer;
    if (failures.empty())
        return RevocationInfo {};
    return std::unexpected(failures.error());
}

std::optional<RevocationInfo> RevocationChecker::_ask_ocsp(const OcspFetcher & fetcher,
                                                           const std::string & key,
                                                           const std::vector<Certificate> & chain,
                                                           Failures & failures)
{
    for (const std::string & url : http_urls(chain[0].ocsp_urls()))
    {
        auto info = this->_check_ocsp(fetcher, url, chain);
        if (!info.has_value())
        {
            failures.add("ocsp", url, info.error());
            continue;
        }
        std::lock_guard lock(_mutex);
        erase_expired(_ocsp_cache, Timestamp::now());
        if (!key.empty())
            _ocsp_cache[key] = CachedOcsp {.info = *info, .expiry = this->_expiry(info->next_update)};
        return *info;
    }
    return std::nullopt;
}

std::optional<RevocationInfo>
    RevocationChecker::_ask_crl(const CrlFetcher & fetcher, const std::vector<Certificate> & chain, Failures & failures)
{
    for (const std::string & url : http_urls(chain[0].crl_urls()))
    {
        auto info = this->_check_crl(fetcher, url, chain);
        if (info.has_value())
            return *info;
        failures.add("crl", url, info.error());
    }
    return std::nullopt;
}

Result<RevocationInfo> RevocationChecker::_check_ocsp(const OcspFetcher & fetcher,
                                                      const std::string & url,
                                                      const std::vector<Certificate> & chain)
{
    OcspRequest request;
    auto built = request.build(chain[0], chain[1]);
    SIHD_UNEXPECTED_RETURN(built);
    auto der = request.to_der();
    SIHD_UNEXPECTED_RETURN(der);
    auto answer = fetcher(url, *der);
    SIHD_UNEXPECTED_RETURN(answer);
    return request.verify_response(answer->data(), answer->size(), chain);
}

Result<RevocationInfo> RevocationChecker::_check_crl(const CrlFetcher & fetcher,
                                                     const std::string & url,
                                                     const std::vector<Certificate> & chain)
{
    // a CRL is verified against one issuer: its cached copy answers for that one only
    const std::string digest = certificate_digest(chain[1]);
    const std::string key = digest + url;
    {
        std::lock_guard lock(_mutex);
        auto it = digest.empty() ? _crl_cache.end() : _crl_cache.find(key);
        if (it != _crl_cache.end() && it->second.expiry > Timestamp::now())
            return it->second.crl.status(chain[0]);
    }
    auto answer = fetcher(url);
    SIHD_UNEXPECTED_RETURN(answer);
    Crl crl;
    auto loaded = crl.load_der(answer->data(), answer->size());
    SIHD_UNEXPECTED_RETURN(loaded);
    auto verified = crl.verify(chain[1]);
    SIHD_UNEXPECTED_RETURN(verified);
    {
        std::lock_guard lock(_mutex);
        erase_expired(_crl_cache, Timestamp::now());
        if (!digest.empty())
            _crl_cache[key] = CachedCrl {.crl = crl, .expiry = this->_expiry(crl.next_update())};
    }
    return crl.status(chain[0]);
}

Timestamp RevocationChecker::_expiry(Timestamp next_update) const
{
    const Timestamp capped(Timestamp::now().nanoseconds() + _max_cache_age.nanoseconds());
    if (next_update.nanoseconds() == 0 || next_update > capped)
        return capped;
    return next_update;
}

} // namespace sihd::crypto
