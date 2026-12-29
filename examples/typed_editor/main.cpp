#include "crisp/client.hpp"

#include <cstdlib>
#include <iostream>
#include <string>

namespace {
void print_value(const crisp::Value& value, unsigned depth = 0) {
    const std::string pad(depth * 2, ' ');
    using crisp::ValueType;
    switch (value.type) {
        case ValueType::Null: std::cout << "null"; break;
        case ValueType::Boolean: std::cout << (value.boolean ? "true" : "false"); break;
        case ValueType::Int64: std::cout << value.signed_integer; break;
        case ValueType::UInt64: std::cout << value.unsigned_integer; break;
        case ValueType::Float64: std::cout << value.floating; break;
        case ValueType::String: std::cout << '"' << value.text << '"'; break;
        case ValueType::Bytes: std::cout << "<bytes:" << value.bytes.size() << '>'; break;
        case ValueType::Array:
        case ValueType::Matrix:
        case ValueType::Tensor:
            std::cout << value_type_name(value.type) << '[' << value.elements.size() << "] ";
            if (value.type == ValueType::Matrix || value.type == ValueType::Tensor) {
                std::cout << "shape=";
                for (const auto dim : value.shape) std::cout << dim << 'x';
                std::cout << '\n';
            }
            for (std::size_t i = 0; i < value.elements.size(); ++i) {
                std::cout << pad << "  [" << i << "] "; print_value(value.elements[i], depth + 1); std::cout << '\n';
            }
            break;
        case ValueType::Record:
        case ValueType::Graph:
        case ValueType::Custom:
            std::cout << value_type_name(value.type);
            if (!value.schema.empty()) std::cout << '<' << value.schema << '>';
            std::cout << " {\n";
            for (const auto& [key, child] : value.fields) {
                std::cout << pad << "  " << key << ": "; print_value(child, depth + 1); std::cout << '\n';
            }
            std::cout << pad << '}';
            break;
    }
}
crisp::Value parse_scalar(const std::string& text) {
    if (text == "null") return crisp::Value::null();
    if (text == "true") return crisp::Value::boolean_value(true);
    if (text == "false") return crisp::Value::boolean_value(false);
    try {
        std::size_t used = 0; const auto number = std::stod(text, &used);
        if (used == text.size()) return crisp::Value::float64(number);
    } catch (...) {}
    return crisp::Value::string(text);
}
std::uint64_t parse_handle(const char* text) { return std::stoull(text, nullptr, 0); }
}

int main(int argc, char** argv) {
    try {
        const std::string host = argc > 1 ? argv[1] : "127.0.0.1";
        const auto port = static_cast<std::uint16_t>(argc > 2 ? std::stoul(argv[2]) : 9080);
        const char* token_env = std::getenv("CRISP_API_TOKEN");
        const std::string token = token_env ? token_env : "";
        crisp::CrispClient client(host, port, token);
        if (argc < 4) {
            std::cerr << "Usage: crisp_typed_editor HOST PORT demo | changes AFTER LIMIT | read HANDLE | set HANDLE key VALUE | append HANDLE key VALUE | erase HANDLE key | delete HANDLE\n";
            return EXIT_FAILURE;
        }
        const std::string command = argv[3];
        if (command == "changes") {
            if (argc < 6) { std::cerr << "changes requires AFTER and LIMIT\n"; return EXIT_FAILURE; }
            const auto after = std::stoull(argv[4], nullptr, 0);
            const auto limit = static_cast<std::uint32_t>(std::stoul(argv[5]));
            const auto result = client.read_typed_changes(after, limit);
            if (result.status != crisp::wire::Status::Ok) {
                std::cerr << "Change retrieval failed: " << static_cast<unsigned>(result.status) << '\n';
                return EXIT_FAILURE;
            }
            std::cout << "latest_sequence=" << result.latest_sequence
                      << " next_sequence=" << result.next_sequence
                      << " oldest_sequence=" << result.oldest_sequence
                      << " count=" << result.changes.size() << '\n';
            for (const auto& change : result.changes)
                std::cout << change.sequence << " handle=0x" << std::hex << change.handle
                          << std::dec << " operation=" << static_cast<unsigned>(change.operation) << '\n';
            return EXIT_SUCCESS;
        }
        if (command == "demo") {
            auto initial = crisp::Value::custom("crisp.example.Asset", {
                {"name", crisp::Value::string("sample asset")},
                {"enabled", crisp::Value::boolean_value(true)},
                {"samples", crisp::Value::array({crisp::Value::float64(1.0), crisp::Value::float64(2.0)})},
                {"matrix", crisp::Value::matrix(2, 2, {1.0, 0.0, 0.0, 1.0})},
                {"metadata", crisp::Value::record({{"owner", crisp::Value::string("cpp-sdk")}})}
            });
            const auto result = client.create_value("Typed SDK demo", std::move(initial));
            if (result.status != crisp::wire::Status::Ok) { std::cerr << "Create failed: " << static_cast<unsigned>(result.status) << '\n'; return EXIT_FAILURE; }
            std::cout << "Created typed object handle=0x" << std::hex << result.handle << std::dec << " sequence=" << result.sequence << '\n';
            return EXIT_SUCCESS;
        }
        if (argc < 5) { std::cerr << "Command requires HANDLE\n"; return EXIT_FAILURE; }
        const auto handle = parse_handle(argv[4]);
        const auto read = client.read_value(handle);
        if (read.status != crisp::wire::Status::Ok) { std::cerr << "Read failed: " << static_cast<unsigned>(read.status) << '\n'; return EXIT_FAILURE; }
        if (command == "read") {
            std::cout << read.object.label << " revision=" << read.object.revision << '\n';
            print_value(read.object.value); std::cout << '\n'; return EXIT_SUCCESS;
        }
        crisp::TypedMutationResult result;
        if (command == "delete") {
            result = client.destroy_value(handle, read.object.revision);
        } else {
            if (argc < 7) { std::cerr << "Mutation requires field and value\n"; return EXIT_FAILURE; }
            const std::string field = argv[5]; const auto value = parse_scalar(argv[6]);
            const crisp::ValuePath path{crisp::PathSegment::key_segment(field)};
            if (command == "set") result = client.mutate_value(handle, read.object.revision, path, crisp::PathMutation::Set, &value);
            else if (command == "append") result = client.mutate_value(handle, read.object.revision, path, crisp::PathMutation::Append, &value);
            else if (command == "erase") result = client.mutate_value(handle, read.object.revision, path, crisp::PathMutation::Erase);
            else { std::cerr << "Unknown command\n"; return EXIT_FAILURE; }
        }
        if (result.status != crisp::wire::Status::Ok) { std::cerr << "Mutation failed: " << static_cast<unsigned>(result.status) << '\n'; return EXIT_FAILURE; }
        std::cout << "Committed sequence=" << result.sequence << '\n';
        return EXIT_SUCCESS;
    } catch (const std::exception& error) {
        std::cerr << "CRISP typed editor: " << error.what() << '\n';
        return EXIT_FAILURE;
    }
}
