#include "crisp/client.hpp"

#include <charconv>
#include <cstdint>
#include <cstdlib>
#include <exception>
#include <iomanip>
#include <iostream>
#include <string>
#include <string_view>

namespace {

std::uint64_t parse_u64(std::string_view text, const char* name) {
    std::uint64_t value{};
    const auto [ptr, ec] = std::from_chars(text.data(), text.data() + text.size(), value);
    if (ec != std::errc{} || ptr != text.data() + text.size())
        throw std::invalid_argument(std::string("invalid ") + name);
    return value;
}

double parse_double(std::string_view text, const char* name) {
    std::string copy(text);
    std::size_t consumed = 0;
    const auto value = std::stod(copy, &consumed);
    if (consumed != copy.size()) throw std::invalid_argument(std::string("invalid ") + name);
    return value;
}

crisp::wire::Field parse_field(std::string_view name) {
    if (name == "value") return crisp::wire::Field::Value;
    if (name == "minimum" || name == "min") return crisp::wire::Field::Minimum;
    if (name == "maximum" || name == "max") return crisp::wire::Field::Maximum;
    throw std::invalid_argument("field must be value, minimum, or maximum");
}

void print_object(const crisp::ObjectView& object) {
    std::cout << std::setprecision(17)
              << "HANDLE " << object.handle << '\n'
              << "LABEL " << object.label << '\n'
              << "VALUE " << object.value << "  STAMP " << object.field_stamps[0] << '\n'
              << "MINIMUM " << object.minimum << "  STAMP " << object.field_stamps[1] << '\n'
              << "MAXIMUM " << object.maximum << "  STAMP " << object.field_stamps[2] << '\n'
              << "OBJECT_STAMP " << object.change_stamp << '\n';
}

void usage() {
    std::cerr <<
        "CRISP C++ editor\n"
        "  crisp_cpp_editor <host> <port> create <label> <value> <min> <max>\n"
        "  crisp_cpp_editor <host> <port> read <handle>\n"
        "  crisp_cpp_editor <host> <port> set <handle> <value|minimum|maximum> <number>\n"
        "  crisp_cpp_editor <host> <port> destroy <handle>\n"
        "  crisp_cpp_editor <host> <port> changes <after-sequence>\n";
}

} // namespace

int main(int argc, char** argv) {
    if (argc < 4) { usage(); return EXIT_FAILURE; }
    try {
        const auto port_value = parse_u64(argv[2], "port");
        if (port_value == 0 || port_value > 65535) throw std::invalid_argument("port must be in [1, 65535]");
        crisp::CrispClient client(argv[1], static_cast<std::uint16_t>(port_value));
        const std::string command(argv[3]);

        if (command == "create") {
            if (argc != 8) { usage(); return EXIT_FAILURE; }
            const auto result = client.create_numeric(parse_double(argv[5], "value"),
                                                      parse_double(argv[6], "minimum"),
                                                      parse_double(argv[7], "maximum"), argv[4]);
            if (result.status != crisp::wire::Status::Ok) {
                std::cerr << "CRISP create failed with status " << static_cast<unsigned>(result.status) << '\n';
                return EXIT_FAILURE;
            }
            std::cout << "CREATED HANDLE " << result.handle << " SEQUENCE " << result.sequence << '\n';
            const auto read = client.read(result.handle);
            if (read.status != crisp::wire::Status::Ok) return EXIT_FAILURE;
            print_object(read.object);
            return EXIT_SUCCESS;
        }

        if (command == "read") {
            if (argc != 5) { usage(); return EXIT_FAILURE; }
            const auto result = client.read(parse_u64(argv[4], "handle"));
            if (result.status != crisp::wire::Status::Ok) {
                std::cerr << "CRISP read failed with status " << static_cast<unsigned>(result.status) << '\n';
                return EXIT_FAILURE;
            }
            print_object(result.object);
            return EXIT_SUCCESS;
        }

        if (command == "set") {
            if (argc != 7) { usage(); return EXIT_FAILURE; }
            const auto handle = parse_u64(argv[4], "handle");
            const auto field = parse_field(argv[5]);
            const auto number = parse_double(argv[6], "number");
            const auto current = client.read(handle);
            if (current.status != crisp::wire::Status::Ok) {
                std::cerr << "CRISP read failed with status " << static_cast<unsigned>(current.status) << '\n';
                return EXIT_FAILURE;
            }
            const auto result = client.set_number(current.object, field, number);
            if (result.status != crisp::wire::Status::Ok) {
                std::cerr << "CRISP update failed with status " << static_cast<unsigned>(result.status)
                          << " (a concurrent edit may have won; read again before retrying)\n";
                return EXIT_FAILURE;
            }
            std::cout << "UPDATED SEQUENCE " << result.sequence << '\n';
            const auto refreshed = client.read(handle);
            if (refreshed.status != crisp::wire::Status::Ok) return EXIT_FAILURE;
            print_object(refreshed.object);
            return EXIT_SUCCESS;
        }

        if (command == "destroy") {
            if (argc != 5) { usage(); return EXIT_FAILURE; }
            const auto result = client.destroy(parse_u64(argv[4], "handle"));
            if (result.status != crisp::wire::Status::Ok) {
                std::cerr << "CRISP destroy failed with status " << static_cast<unsigned>(result.status) << '\n';
                return EXIT_FAILURE;
            }
            std::cout << "DESTROYED HANDLE " << result.handle << " SEQUENCE " << result.sequence << '\n';
            return EXIT_SUCCESS;
        }

        if (command == "changes") {
            if (argc != 5) { usage(); return EXIT_FAILURE; }
            const auto result = client.read_changes(parse_u64(argv[4], "sequence"), 256);
            if (result.status != crisp::wire::Status::Ok) {
                std::cerr << "CRISP changes failed with status " << static_cast<unsigned>(result.status) << '\n';
                return EXIT_FAILURE;
            }
            std::cout << "LATEST " << result.latest_sequence << " OLDEST " << result.oldest_sequence << '\n';
            for (const auto& change : result.changes) {
                std::cout << "CHANGE " << change.sequence << " HANDLE " << change.handle
                          << " FIELD " << change.field << " OPERATION " << static_cast<unsigned>(change.operation) << '\n';
            }
            return EXIT_SUCCESS;
        }

        usage();
        return EXIT_FAILURE;
    } catch (const std::exception& error) {
        std::cerr << "CRISP C++ SDK error: " << error.what() << '\n';
        return EXIT_FAILURE;
    }
}
