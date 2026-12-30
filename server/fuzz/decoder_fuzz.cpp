#include "crisp/protocol.hpp"
#include "crisp/value.hpp"

#include <cstddef>
#include <cstdint>
#include <exception>
#include <new>
#include <span>
#include <utility>

namespace {
template <class Operation>
void reject_malformed_input(Operation&& operation) {
    try {
        std::forward<Operation>(operation)();
    } catch (const std::bad_alloc&) {
        // Do not hide resource exhaustion from the fuzzing engine.
        throw;
    } catch (const std::exception&) {
        // Parser exceptions are the expected result for malformed input.
    }
}
} // namespace

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data, std::size_t size) {
    const std::span<const std::uint8_t> input(data, size);

    // Exercise both request and response frame validation.
    for (int response_flag = 0; response_flag < 2; ++response_flag) {
        const bool expect_response = response_flag != 0;
        reject_malformed_input([&] {
            const auto frame = crisp::wire::decode(input, expect_response);
            reject_malformed_input([&] {
                crisp::wire::Reader payload(frame.payload);
                (void)crisp::read_value(payload);
            });
            reject_malformed_input([&] {
                crisp::wire::Reader path_reader(frame.payload);
                (void)crisp::read_path(path_reader);
            });
        });
    }

    // Also feed arbitrary bytes directly to recursive value and path decoders
    // so mutations are not limited to valid frame-shaped inputs.
    reject_malformed_input([&] {
        crisp::wire::Reader value_reader(input);
        (void)crisp::read_value(value_reader);
    });
    reject_malformed_input([&] {
        crisp::wire::Reader path_reader(input);
        (void)crisp::read_path(path_reader);
    });

    return 0;
}
