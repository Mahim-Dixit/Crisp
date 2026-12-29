#pragma once

#include <cstddef>
#include <string>
#include <vector>

namespace crisp {
struct TenantCredential {
    std::string tenant;
    std::string token;
    bool read_only{};
};
struct Config {
    std::string host{"127.0.0.1"};
    unsigned short port{9080};
    std::size_t workers{4};
    std::size_t queue_capacity{256};
    std::size_t object_capacity{100000};
    std::size_t change_capacity{65536};
    std::size_t transaction_capacity{100000};
    std::size_t max_request_bytes{1024 * 1024 + 24};
    std::size_t typed_store_bytes{512ull * 1024ull * 1024ull};
    std::size_t tenant_store_bytes{128ull * 1024ull * 1024ull};
    std::string api_token;
    std::vector<TenantCredential> tenant_credentials;
    std::string data_dir{"./data"};
    std::vector<std::string> allowed_origins{"http://localhost:5173", "http://127.0.0.1:5173"};
};
Config load_config();
}
