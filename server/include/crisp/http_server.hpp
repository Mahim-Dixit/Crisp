#pragma once

#include "crisp/config.hpp"
#include "crisp/store.hpp"
#include "crisp/typed_store.hpp"
#include "crisp/custom_registry.hpp"

#include <atomic>
#include <memory>

namespace crisp {
class HttpServer {
public:
    HttpServer(Config config, ObjectVault& vault, TypedVault& typed_vault, CustomTypeRegistry& custom_types);
    ~HttpServer();
    HttpServer(const HttpServer&) = delete;
    HttpServer& operator=(const HttpServer&) = delete;
    int run();
    void stop() noexcept;
private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};
}
