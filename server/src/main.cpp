#include "crisp/config.hpp"
#include "crisp/http_server.hpp"
#include "crisp/store.hpp"
#include "crisp/custom_registry.hpp"
#include "custom_types.hpp"

#include <exception>
#include <iostream>
#include <filesystem>

int main() {
    try {
        auto config = crisp::load_config();
        std::filesystem::create_directories(config.data_dir);
        crisp::ObjectVault vault(config.object_capacity, config.change_capacity, config.transaction_capacity,
                                 std::filesystem::path(config.data_dir) / "crisp.wal");
        crisp::TypedVault typed_vault(config.object_capacity, config.change_capacity,
                                      config.transaction_capacity,
                                      std::filesystem::path(config.data_dir) / "typed.wal",
                                      config.typed_store_bytes, config.tenant_store_bytes);
        crisp::CustomTypeRegistry custom_types;
        crisp_example::register_application_custom_types(custom_types);
        crisp::HttpServer server(std::move(config), vault, typed_vault, custom_types);
        return server.run();
    } catch (const std::exception& error) {
        std::cerr << "CRISP startup failed: " << error.what() << '\n';
        return 1;
    }
}
