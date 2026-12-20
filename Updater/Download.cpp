#include "Update.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <chrono>
#include <cstdlib>
#include <curl/curl.h>
#include <fstream>
#include <iostream>
#include <memory>
#include <stdexcept>
#include <thread>
#ifdef _WIN32
#include <windows.h>

#include <bcrypt.h>
#elif defined(__APPLE__)
#include <CommonCrypto/CommonDigest.h>
#else
#include <openssl/evp.h>
#endif

namespace update
{
// Stream the archive through the platform SHA-256 implementation.
std::string sha256(const Path& file)
{
    std::ifstream in(file, std::ios::binary);
    if (!in) {
        throw std::runtime_error("Cannot read package");
    }
    std::array<unsigned char, 32> digest { };
    std::array<unsigned char, 65536> buffer { };
#ifdef _WIN32
    BCRYPT_ALG_HANDLE algorithm = nullptr;
    BCRYPT_HASH_HANDLE handle = nullptr;
    if (BCryptOpenAlgorithmProvider(&algorithm, BCRYPT_SHA256_ALGORITHM, nullptr, 0) < 0) {
        throw std::runtime_error("SHA-256 unavailable");
    }
    auto close = [](void* h) {
        BCryptCloseAlgorithmProvider(h, 0);
    };
    std::unique_ptr<void, decltype(close)> provider(algorithm, close);
    if (BCryptCreateHash(algorithm, &handle, nullptr, 0, nullptr, 0, 0) < 0) {
        throw std::runtime_error("Cannot start SHA-256");
    }
    std::unique_ptr<void, decltype(&BCryptDestroyHash)> hash(handle, BCryptDestroyHash);
#elif defined(__APPLE__)
    CC_SHA256_CTX ctx;
    CC_SHA256_Init(&ctx);
#else
    std::unique_ptr<EVP_MD_CTX, decltype(&EVP_MD_CTX_free)> ctx(EVP_MD_CTX_new(), EVP_MD_CTX_free);
    if (!ctx || !EVP_DigestInit_ex(ctx.get(), EVP_sha256(), nullptr)) {
        throw std::runtime_error("SHA-256 unavailable");
    }
#endif
    while (in.read(reinterpret_cast<char*>(buffer.data()), buffer.size()) || in.gcount()) {
        const auto count = static_cast<unsigned>(in.gcount());
#ifdef _WIN32
        if (BCryptHashData(handle, buffer.data(), count, 0) < 0) {
            throw std::runtime_error("SHA-256 failed");
        }
#elif defined(__APPLE__)
        CC_SHA256_Update(&ctx, buffer.data(), count);
#else
        if (!EVP_DigestUpdate(ctx.get(), buffer.data(), count)) {
            throw std::runtime_error("SHA-256 failed");
        }
#endif
    }
    if (!in.eof()) {
        throw std::runtime_error("Package read failed");
    }
#ifdef _WIN32
    if (BCryptFinishHash(handle, digest.data(), digest.size(), 0) < 0) {
        throw std::runtime_error("SHA-256 failed");
    }
#elif defined(__APPLE__)
    CC_SHA256_Final(digest.data(), &ctx);
#else
    if (!EVP_DigestFinal_ex(ctx.get(), digest.data(), nullptr)) {
        throw std::runtime_error("SHA-256 failed");
    }
#endif
    std::string result;
    constexpr char hex[] = "0123456789abcdef";
    for (auto byte : digest) {
        result += hex[byte >> 4];
        result += hex[byte & 15];
    }
    return result;
}

namespace
{
struct Transfer
{
    const Cancel& cancel;
    long status = 0;
    std::string body;
    std::ofstream file;
    long long offset = 0;
    std::chrono::steady_clock::time_point start = std::chrono::steady_clock::now();
    long long last = -1;
};

// Buffer bounded API responses and stream large packages directly to disk.
size_t write_data(char* bytes, size_t size, size_t count, void* context)
{
    auto& t = *static_cast<Transfer*>(context);
    const auto length = size * count;
    if (t.file.is_open()) {
        t.file.write(bytes, length);
        return t.file ? length : 0;
    }
    if (t.body.size() + length > 16 * 1024 * 1024) {
        return 0;
    }
    t.body.append(bytes, length);
    return length;
}

// Poll cancellation during both connection setup and transfer.
int progress(void* context, curl_off_t total, curl_off_t now, curl_off_t, curl_off_t)
{
    auto& t = *static_cast<Transfer*>(context);
    if (t.cancel()) {
        return 1;
    }
    if (t.file.is_open() && total > 0) {
        auto percent = (now + t.offset) * 100 / (total + t.offset);
        if (percent != t.last) {
            t.last = percent;
            const auto seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - t.start).count();
            std::cout << "\rDownloading " << percent << "%  " << (now + t.offset) / 1024 << " / " << (total + t.offset) / 1024 << " KiB  "
                      << static_cast<long long>(now / 1024 / (seconds + 0.001)) << " KiB/s    " << std::flush;
        }
    }
    return 0;
}

// Keep secrets out of diagnostics and restrict every redirect to HTTPS.
CURLcode request(const std::string& url, Transfer& transfer)
{
    static const auto init = curl_global_init(CURL_GLOBAL_DEFAULT);
    std::unique_ptr<CURL, decltype(&curl_easy_cleanup)> client(curl_easy_init(), curl_easy_cleanup);
    if (init != CURLE_OK || !client || !url.starts_with("https://")) {
        throw std::runtime_error("Invalid HTTPS request");
    }
    auto* c = client.get();
#ifdef MAAPICLI_TEST_HTTPS
    // Only the isolated HTTPS test binary trusts its ephemeral loopback certificate.
    curl_easy_setopt(c, CURLOPT_CAINFO, std::getenv("MAAPICLI_TEST_CA"));
    curl_easy_setopt(c, CURLOPT_NOPROXY, "*");
    const auto* port = std::getenv("MAAPICLI_TEST_PORT");
    const auto local = port ? std::string("https://127.0.0.1:") + port + url.substr(url.find('/', 8)) : url;
    curl_easy_setopt(c, CURLOPT_URL, local.c_str());
#else
    curl_easy_setopt(c, CURLOPT_URL, url.c_str());
#endif
    if (curl_easy_setopt(c, CURLOPT_PROTOCOLS_STR, "https") != CURLE_OK
        || curl_easy_setopt(c, CURLOPT_REDIR_PROTOCOLS_STR, "https") != CURLE_OK) {
        throw std::runtime_error("HTTPS restrictions unavailable");
    }
    curl_easy_setopt(c, CURLOPT_FOLLOWLOCATION, 1L);
    curl_easy_setopt(c, CURLOPT_MAXREDIRS, 5L);
    curl_easy_setopt(c, CURLOPT_USERAGENT, "MaaPiCli");
    curl_easy_setopt(c, CURLOPT_NOSIGNAL, 1L);
    curl_easy_setopt(c, CURLOPT_FAILONERROR, transfer.file.is_open() ? 1L : 0L);
    curl_easy_setopt(c, CURLOPT_CONNECTTIMEOUT, 8L);
    curl_easy_setopt(c, CURLOPT_TIMEOUT, transfer.file.is_open() ? 3600L : 15L);
    curl_easy_setopt(c, CURLOPT_LOW_SPEED_LIMIT, 128L);
    curl_easy_setopt(c, CURLOPT_LOW_SPEED_TIME, 30L);
    curl_easy_setopt(c, CURLOPT_WRITEFUNCTION, write_data);
    curl_easy_setopt(c, CURLOPT_WRITEDATA, &transfer);
    curl_easy_setopt(c, CURLOPT_NOPROGRESS, 0L);
    curl_easy_setopt(c, CURLOPT_XFERINFOFUNCTION, progress);
    curl_easy_setopt(c, CURLOPT_XFERINFODATA, &transfer);
    if (transfer.offset) {
        curl_easy_setopt(c, CURLOPT_RESUME_FROM_LARGE, static_cast<curl_off_t>(transfer.offset));
    }
    auto result = curl_easy_perform(c);
    curl_easy_getinfo(c, CURLINFO_RESPONSE_CODE, &transfer.status);
    if (transfer.file.is_open() && result == CURLE_OK && transfer.status != (transfer.offset ? 206 : 200)) {
        return CURLE_HTTP_RETURNED_ERROR;
    }
    return result;
}
}

// Fetch metadata without exposing the URL in errors.
HttpResponse get_https(const std::string& url, const Cancel& cancel)
{
    Transfer t { cancel };
    auto result = request(url, t);
    if (result != CURLE_OK) {
        if (result == CURLE_ABORTED_BY_CALLBACK) {
            throw UpdateError(Failure::Cancelled, "Request cancelled");
        }
        throw UpdateError(Failure::Network, curl_easy_strerror(result), t.status);
    }
    return { t.status, std::move(t.body) };
}

// Resume only a partial file belonging to this immutable digest.
Path download(const Asset& asset, const Path& cache, const Cancel& cancel)
{
    std::string digest = asset.hash;
    std::ranges::transform(digest, digest.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    if (digest.size() != 64 || digest.find_first_not_of("0123456789abcdef") != std::string::npos) {
        throw std::runtime_error("No trustworthy SHA-256. Download manually.");
    }
    fs::create_directories(cache);
    const auto file = cache / digest;
    const auto part = cache / (digest + ".part");
    auto valid = [&](const Path& f) {
        return (asset.size <= 0 || fs::file_size(f) == static_cast<uintmax_t>(asset.size)) && sha256(f) == digest;
    };
    if (fs::exists(file)) {
        if (valid(file)) {
            return file;
        }
        fs::remove(file);
    }
    for (int attempt = 0; attempt < 3; ++attempt) {
        if (cancel()) {
            throw std::runtime_error("Download cancelled");
        }
        Transfer t { cancel };
        if (fs::exists(part)) {
            if (!fs::is_regular_file(fs::symlink_status(part)) || fs::hard_link_count(part) != 1) {
                throw std::runtime_error("Invalid download cache");
            }
            if (asset.size > 0 && fs::file_size(part) >= static_cast<uintmax_t>(asset.size)) {
                fs::remove(part);
            }
            else {
                t.offset = static_cast<long long>(fs::file_size(part));
            }
        }
        t.file.open(part, std::ios::binary | std::ios::app);
        if (!t.file) {
            throw std::runtime_error("Cannot create download");
        }
        auto result = request(asset.url, t);
        t.file.close();
        std::cout << '\n';
        if (!t.file) {
            throw std::runtime_error("Cannot write download");
        }
        if (result == CURLE_OK) {
            if (!valid(part)) {
                fs::remove(part);
                throw std::runtime_error("Package size or SHA-256 mismatch");
            }
            fs::rename(part, file);
            return file;
        }
        if (t.offset && (result == CURLE_RANGE_ERROR || result == CURLE_HTTP_RETURNED_ERROR)) {
            fs::remove(part);
        }
        if (cancel() || result == CURLE_ABORTED_BY_CALLBACK) {
            throw UpdateError(Failure::Cancelled, "Download cancelled");
        }
        if (attempt == 2) {
            throw UpdateError(
                result == CURLE_HTTP_RETURNED_ERROR ? Failure::Service : Failure::Network,
                curl_easy_strerror(result),
                t.status);
        }
        std::this_thread::sleep_for(std::chrono::seconds(1));
    }
    throw std::runtime_error("Download failed");
}
}
