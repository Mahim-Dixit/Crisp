#include "crisp/protocol.hpp"
#include "crisp/value.hpp"

#include <cstddef>
#include <cstdint>
#include <exception>
#include <new>
#include <span>

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data, std::size_t size) {
    const std::span<const std::uint8_t> input(data, size);

    // Exercise both request and response frame validation. Invalid inputs are
    // expected and must be rejected through the documented DecodeError path.
    for (int response_flag = 0; response_flag < 2; ++response_flag) {
        const bool expect_response = response_flag != 0;
        try {
            const auto frame = crisp::wire::decode(input, expect_response);
            crisp::wire::Reader payload(frame.payload);
            try {
                (void)crisp::read_value(payload);
            } catch (const std::bad_alloc&) {
            throw;
        } catch (const std::exception&) {
            }
            try {
                crisp::wire::Reader path_reader(frame.payload);
                (void)crisp::read_path(path_reader);
            } catch (const std::exception&) {
            }
        } catch (const std::exception&) {
        }
    }

    // Also feed arbitrary bytes directly to the recursive value and path
    // decoders so mutations are not limited to valid frame-shaped inputs.
    try {
        crisp::wire::Reader value_reader(input);
        (void)crisp::read_value(value_reader);
    } catch (const std::exception&) {
    }
    try {
        crisp::wire::Reader path_reader(input);
        (void)crisp::read_path(path_reader);
    } catch (const std::exception&) {
    }

    return 0;
}
