#include "crisp/config.hpp"

#include <algorithm>
#include <cstdlib>
#include <limits>
#include <stdexcept>
#include <string_view>

namespace crisp {
namespace {
std::string env_string(const char* name, const std::string& fallback) {
    const char* value = std::getenv(name);
    return value && *value ? std::string(value) : fallback;
}
std::size_t env_size(const char* name, std::size_t fallback, std::size_t minimum, std::size_t maximum) {
    const char* value = std::getenv(name);
    if (!value || !*value) return fallback;
    try {
        const auto parsed = std::stoull(value);
        if (parsed < minimum || parsed > maximum) throw std::runtime_error(std::string("invalid environment value: ") + name);
        return static_cast<std::size_t>(parsed);
    } catch (const std::exception&) {
        throw std::runtime_error(std::string("invalid environment value: ") + name);
    }
}
std::vector<std::string> split_csv(const std::string& s) {
    std::vector<std::string> out;
    std::size_t start = 0;
    while (start <= s.size()) {
        const auto end = s.find(',', start);
        auto item = s.substr(start, end == std::string::npos ? std::string::npos : end - start);
        const auto first = item.find_first_not_of(" \t");
        const auto last = item.find_last_not_of(" \t");
        if (first != std::string::npos) out.push_back(item.substr(first, last - first + 1));
        if (end == std::string::npos) break;
        start = end + 1;
    }
    return out;
}
std::vector<TenantCredential> parse_credentials(const std::string& raw, bool read_only) {
    std::vector<TenantCredential> out;
    std::size_t start = 0;
    while (start < raw.size()) {
        const auto end = raw.find(';', start);
        const auto item = raw.substr(start, end == std::string::npos ? std::string::npos : end - start);
        const auto equal = item.find('=');
        if (equal == std::string::npos || equal == 0 || equal + 1 >= item.size())
            throw std::runtime_error("tenant credentials must use tenant=token;tenant2=token format");
        auto tenant = item.substr(0, equal);
        auto token = item.substr(equal + 1);
        for (const unsigned char c : tenant) {
            const bool ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                            (c >= '0' && c <= '9') || c == '_' || c == '-' || c == '.';
            if (!ok) throw std::runtime_error("invalid tenant name in credential configuration");
        }
        if (tenant.size() > 64 || token.size() < 16 || token.size() > 512)
            throw std::runtime_error("tenant name or token length is outside supported limits");
        for (const auto& existing : out) if (existing.token == token)
            throw std::runtime_error("duplicate bearer token in credential configuration");
        out.push_back(TenantCredential{std::move(tenant), std::move(token), read_only});
        if (end == std::string::npos) break;
        start = end + 1;
    }
    return out;
}
}

Config load_config() {
    Config c;
    c.host = env_string("CRISP_HOST", c.host);
    c.port = static_cast<unsigned short>(env_size("CRISP_PORT", c.port, 1, 65535));
    c.workers = env_size("CRISP_WORKERS", c.workers, 1, 128);
    c.queue_capacity = env_size("CRISP_QUEUE_CAPACITY", c.queue_capacity, 1, 100000);
    c.object_capacity = env_size("CRISP_OBJECT_CAPACITY", c.object_capacity, 1, 10000000);
    c.change_capacity = env_size("CRISP_CHANGE_CAPACITY", c.change_capacity, 1, 10000000);
    c.transaction_capacity = env_size("CRISP_TRANSACTION_CAPACITY", c.transaction_capacity, 1, 10000000);
    c.max_request_bytes = env_size("CRISP_MAX_REQUEST_BYTES", c.max_request_bytes, 1024, 8 * 1024 * 1024);
    c.typed_store_bytes = env_size("CRISP_TYPED_STORE_BYTES", c.typed_store_bytes, 1024 * 1024, 64ull * 1024ull * 1024ull * 1024ull);
    c.tenant_store_bytes = env_size("CRISP_TENANT_STORE_BYTES", c.tenant_store_bytes, 1024 * 1024, 64ull * 1024ull * 1024ull * 1024ull);
    c.api_token = env_string("CRISP_API_TOKEN", "");
    if (!c.api_token.empty() && (c.api_token.size() < 16 || c.api_token.size() > 512))
        throw std::runtime_error("CRISP_API_TOKEN must contain 16-512 characters");
    c.tenant_credentials = parse_credentials(env_string("CRISP_TENANT_TOKENS", ""), false);
    auto read_only = parse_credentials(env_string("CRISP_READONLY_TENANT_TOKENS", ""), true);
    for (auto& credential : read_only) {
        for (const auto& existing : c.tenant_credentials) if (existing.token == credential.token)
            throw std::runtime_error("duplicate bearer token in tenant credential configuration");
        c.tenant_credentials.push_back(std::move(credential));
    }
    c.data_dir = env_string("CRISP_DATA_DIR", c.data_dir);
    c.allowed_origins = split_csv(env_string("CRISP_ALLOWED_ORIGINS",
        "http://localhost:5173,http://127.0.0.1:5173"));
    const bool authentication_configured = !c.api_token.empty() || !c.tenant_credentials.empty();
    if (!c.api_token.empty()) for (const auto& credential : c.tenant_credentials)
        if (credential.token == c.api_token) throw std::runtime_error("CRISP_API_TOKEN duplicates another configured bearer token");
    if (!authentication_configured && c.host != "127.0.0.1")
        throw std::runtime_error("authentication is mandatory when CRISP_HOST is not 127.0.0.1");
    return c;
}
} // namespace crisp
