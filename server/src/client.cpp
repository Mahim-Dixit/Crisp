#include "crisp/client.hpp"

#include <algorithm>
#include <array>
#include <charconv>
#include <chrono>
#include <cmath>
#include <cctype>
#include <limits>
#include <map>
#include <random>
#include <sstream>
#include <stdexcept>
#include <string_view>

#ifdef _WIN32
  #ifndef WIN32_LEAN_AND_MEAN
    #define WIN32_LEAN_AND_MEAN
  #endif
  #include <winsock2.h>
  #include <ws2tcpip.h>
  using crisp_socket_t = SOCKET;
  static constexpr crisp_socket_t crisp_invalid_socket = INVALID_SOCKET;
  static void crisp_close_socket(crisp_socket_t s) { if (s != crisp_invalid_socket) closesocket(s); }
#else
  #include <arpa/inet.h>
  #include <netdb.h>
  #include <netinet/in.h>
  #include <sys/socket.h>
  #include <sys/time.h>
  #include <unistd.h>
  using crisp_socket_t = int;
  static constexpr crisp_socket_t crisp_invalid_socket = -1;
  static void crisp_close_socket(crisp_socket_t s) { if (s != crisp_invalid_socket) ::close(s); }
#endif

namespace crisp {
namespace {

std::uint64_t random_seed() {
    std::random_device rd;
    const auto hi = static_cast<std::uint64_t>(rd());
    const auto lo = static_cast<std::uint64_t>(rd());
    const auto seed = (hi << 32u) ^ lo ^
        static_cast<std::uint64_t>(std::chrono::steady_clock::now().time_since_epoch().count());
    return seed == 0 ? 1 : seed;
}

std::string lower_ascii(std::string value) {
    std::transform(value.begin(), value.end(), value.begin(), [](unsigned char c) {
        return static_cast<char>(std::tolower(c));
    });
    return value;
}

bool send_all(crisp_socket_t socket, const std::uint8_t* data, std::size_t size) {
    std::size_t offset = 0;
    while (offset < size) {
#ifdef _WIN32
        const int amount = static_cast<int>(std::min<std::size_t>(size - offset, 1u << 20u));
        const int sent = ::send(socket, reinterpret_cast<const char*>(data + offset), amount, 0);
#else
        const auto sent = ::send(socket, data + offset, size - offset, MSG_NOSIGNAL);
#endif
        if (sent <= 0) return false;
        offset += static_cast<std::size_t>(sent);
    }
    return true;
}

std::vector<std::uint8_t> http_exchange(const std::string& host, std::uint16_t port,
                                       const std::string& token, unsigned timeout_ms,
                                       std::span<const std::uint8_t> body) {
    if (host.empty() || host.find_first_of("\r\n \t") != std::string::npos ||
        token.find_first_of("\r\n") != std::string::npos)
        throw std::invalid_argument("invalid CRISP host or authorization token");

    addrinfo hints{};
    hints.ai_family = AF_INET;
    hints.ai_socktype = SOCK_STREAM;
    addrinfo* addresses = nullptr;
    const auto service = std::to_string(port);
    const int lookup = getaddrinfo(host.c_str(), service.c_str(), &hints, &addresses);
    if (lookup != 0 || addresses == nullptr) throw std::runtime_error("CRISP host lookup failed");

    crisp_socket_t socket = crisp_invalid_socket;
    for (auto* address = addresses; address != nullptr; address = address->ai_next) {
        socket = ::socket(address->ai_family, address->ai_socktype, address->ai_protocol);
        if (socket == crisp_invalid_socket) continue;
#ifdef _WIN32
        const DWORD timeout = timeout_ms;
        setsockopt(socket, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&timeout), sizeof(timeout));
        setsockopt(socket, SOL_SOCKET, SO_SNDTIMEO, reinterpret_cast<const char*>(&timeout), sizeof(timeout));
#else
        timeval timeout{};
        timeout.tv_sec = static_cast<time_t>(timeout_ms / 1000u);
        timeout.tv_usec = static_cast<suseconds_t>((timeout_ms % 1000u) * 1000u);
        setsockopt(socket, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout));
        setsockopt(socket, SOL_SOCKET, SO_SNDTIMEO, &timeout, sizeof(timeout));
#endif
        if (::connect(socket, address->ai_addr, static_cast<int>(address->ai_addrlen)) == 0) break;
        crisp_close_socket(socket);
        socket = crisp_invalid_socket;
    }
    freeaddrinfo(addresses);
    if (socket == crisp_invalid_socket) throw std::runtime_error("cannot connect to CRISP server");
    struct SocketGuard {
        crisp_socket_t value;
        ~SocketGuard() { crisp_close_socket(value); }
    } guard{socket};

    std::ostringstream header;
    header << "POST /crisp/v1 HTTP/1.1\r\n"
           << "Host: " << host << ':' << port << "\r\n"
           << "Content-Type: application/vnd.crisp.v1\r\n"
           << "Content-Length: " << body.size() << "\r\n"
           << "Connection: close\r\n";
    if (!token.empty()) header << "Authorization: Bearer " << token << "\r\n";
    header << "\r\n";
    const auto header_text = header.str();
    if (!send_all(socket, reinterpret_cast<const std::uint8_t*>(header_text.data()), header_text.size()) ||
        !send_all(socket, body.data(), body.size()))
        throw std::runtime_error("failed to send CRISP request");

    std::vector<std::uint8_t> received;
    received.reserve(4096);
    std::array<std::uint8_t, 8192> chunk{};
    for (;;) {
#ifdef _WIN32
        const int count = ::recv(socket, reinterpret_cast<char*>(chunk.data()), static_cast<int>(chunk.size()), 0);
#else
        const auto count = ::recv(socket, chunk.data(), chunk.size(), 0);
#endif
        if (count == 0) break;
        if (count < 0) throw std::runtime_error("CRISP response receive failed or timed out");
        if (received.size() + static_cast<std::size_t>(count) > (wire::kMaxPayload + wire::kHeaderSize + 16384u))
            throw std::runtime_error("CRISP HTTP response exceeds safety limit");
        received.insert(received.end(), chunk.begin(), chunk.begin() + count);
    }

    const std::string_view response(reinterpret_cast<const char*>(received.data()), received.size());
    const auto split = response.find("\r\n\r\n");
    if (split == std::string_view::npos) throw std::runtime_error("malformed CRISP HTTP response");
    const auto line_end = response.find("\r\n");
    if (line_end == std::string_view::npos) throw std::runtime_error("malformed CRISP HTTP status line");
    const auto status_line = response.substr(0, line_end);
    const auto first_space = status_line.find(' ');
    if (first_space == std::string_view::npos || first_space + 4 > status_line.size())
        throw std::runtime_error("malformed CRISP HTTP status code");
    int http_status = 0;
    const auto code_text = status_line.substr(first_space + 1, 3);
    const auto [code_ptr, code_error] = std::from_chars(code_text.data(), code_text.data() + code_text.size(), http_status);
    if (code_error != std::errc{} || code_ptr != code_text.data() + code_text.size())
        throw std::runtime_error("malformed CRISP HTTP status code");

    std::size_t content_length = std::numeric_limits<std::size_t>::max();
    std::size_t pos = line_end + 2;
    while (pos < split) {
        const auto end = response.find("\r\n", pos);
        if (end == std::string_view::npos || end > split) break;
        const auto colon = response.find(':', pos);
        if (colon == std::string_view::npos || colon >= end) throw std::runtime_error("malformed CRISP HTTP header");
        const auto name = lower_ascii(std::string(response.substr(pos, colon - pos)));
        auto value = response.substr(colon + 1, end - colon - 1);
        while (!value.empty() && (value.front() == ' ' || value.front() == '\t')) value.remove_prefix(1);
        if (name == "content-length") {
            const auto [ptr, ec] = std::from_chars(value.data(), value.data() + value.size(), content_length);
            if (ec != std::errc{} || ptr != value.data() + value.size())
                throw std::runtime_error("invalid CRISP HTTP content length");
        }
        if (name == "transfer-encoding") throw std::runtime_error("chunked CRISP responses are unsupported");
        pos = end + 2;
    }
    if (content_length == std::numeric_limits<std::size_t>::max())
        throw std::runtime_error("CRISP HTTP response has no content length");
    const auto body_offset = split + 4;
    if (received.size() != body_offset + content_length)
        throw std::runtime_error("CRISP HTTP response length mismatch");
    if (http_status != 200) {
        const std::string detail(reinterpret_cast<const char*>(received.data() + body_offset), content_length);
        throw std::runtime_error("CRISP HTTP " + std::to_string(http_status) + ": " + detail);
    }
    return std::vector<std::uint8_t>(received.begin() + static_cast<std::ptrdiff_t>(body_offset), received.end());
}

ObjectView read_object(wire::Reader& reader) {
    ObjectView object;
    object.handle = reader.u64();
    object.change_stamp = reader.u64();
    object.value = reader.f64();
    object.minimum = reader.f64();
    object.maximum = reader.f64();
    object.flags = reader.u32();
    for (auto& stamp : object.field_stamps) stamp = reader.u64();
    object.label = reader.string16(128);
    return object;
}

std::size_t field_index(wire::Field field) {
    const auto id = static_cast<std::uint16_t>(field);
    if (id < 1 || id > 3) throw std::invalid_argument("CRISP numeric field must be Value, Minimum, or Maximum");
    return static_cast<std::size_t>(id - 1);
}

} // namespace

CrispClient::CrispClient(std::string host, std::uint16_t port, std::string bearer_token, unsigned timeout_ms)
    : host_(std::move(host)), port_(port), bearer_token_(std::move(bearer_token)), timeout_ms_(timeout_ms),
      request_counter_(random_seed()), transaction_counter_(random_seed()) {
    if (port_ == 0 || timeout_ms_ == 0) throw std::invalid_argument("CRISP port and timeout must be non-zero");
#ifdef _WIN32
    WSADATA data{};
    if (WSAStartup(MAKEWORD(2, 2), &data) != 0) throw std::runtime_error("WSAStartup failed");
    winsock_initialized_ = true;
#endif
}

CrispClient::~CrispClient() {
#ifdef _WIN32
    if (winsock_initialized_) WSACleanup();
#endif
}

std::uint64_t CrispClient::next_request_id() noexcept { return request_counter_.fetch_add(1, std::memory_order_relaxed) + 1; }
std::uint64_t CrispClient::next_transaction_id() noexcept {
    auto id = transaction_counter_.fetch_add(1, std::memory_order_relaxed) + 1;
    return id == 0 ? transaction_counter_.fetch_add(1, std::memory_order_relaxed) + 1 : id;
}

CrispClient::Reply CrispClient::request(wire::Kind kind, const wire::Writer& payload) {
    const auto request_id = next_request_id();
    const auto encoded = wire::encode(wire::Frame{kind, 0, request_id, payload.data()});
    const auto http_body = http_exchange(host_, port_, bearer_token_, timeout_ms_, encoded);
    const auto frame = wire::decode(http_body, true);
    if (frame.kind != kind || frame.request_id != request_id)
        throw std::runtime_error("CRISP response does not match its request");
    wire::Reader reader(frame.payload);
    Reply reply;
    reply.status = static_cast<wire::Status>(reader.u16());
    const auto rest = reader.bytes(reader.remaining());
    reply.payload.assign(rest.begin(), rest.end());
    return reply;
}

MutationResult CrispClient::create_numeric(double value, double minimum, double maximum,
                                           std::string label, std::uint64_t transaction_id) {
    wire::Writer payload;
    payload.u64(transaction_id == 0 ? next_transaction_id() : transaction_id);
    payload.f64(value); payload.f64(minimum); payload.f64(maximum); payload.string16(label);
    const auto reply = request(wire::Kind::CreateNumeric, payload);
    wire::Reader reader(reply.payload);
    MutationResult result{reply.status};
    if (reader.remaining() >= 17) {
        result.handle = reader.u64(); result.sequence = reader.u64(); result.duplicate = reader.u8() != 0;
    }
    if (!reader.empty()) throw std::runtime_error("unexpected CRISP create response data");
    return result;
}

MutationResult CrispClient::set_number(std::uint64_t handle, wire::Field field,
                                       std::uint64_t expected_field_stamp, double value,
                                       std::uint64_t transaction_id) {
    (void)field_index(field);
    wire::Writer payload;
    payload.u64(handle); payload.u16(static_cast<std::uint16_t>(field));
    payload.u64(expected_field_stamp);
    payload.u64(transaction_id == 0 ? next_transaction_id() : transaction_id);
    payload.f64(value);
    const auto reply = request(wire::Kind::SetNumber, payload);
    wire::Reader reader(reply.payload);
    MutationResult result{reply.status};
    if (reader.remaining() >= 17) {
        result.handle = reader.u64(); result.sequence = reader.u64(); result.duplicate = reader.u8() != 0;
    }
    if (!reader.empty()) throw std::runtime_error("unexpected CRISP update response data");
    return result;
}

MutationResult CrispClient::set_number(const ObjectView& current, wire::Field field,
                                       double value, std::uint64_t transaction_id) {
    return set_number(current.handle, field, current.field_stamps[field_index(field)], value, transaction_id);
}

ReadResult CrispClient::read(std::uint64_t handle) {
    wire::Writer payload; payload.u64(handle);
    const auto reply = request(wire::Kind::ReadObject, payload);
    ReadResult result; result.status = reply.status;
    if (reply.status == wire::Status::Ok) {
        wire::Reader reader(reply.payload);
        result.object = read_object(reader);
        if (!reader.empty()) throw std::runtime_error("unexpected CRISP object response data");
    }
    return result;
}

MutationResult CrispClient::destroy(std::uint64_t handle, std::uint64_t transaction_id) {
    wire::Writer payload;
    payload.u64(handle); payload.u64(transaction_id == 0 ? next_transaction_id() : transaction_id);
    const auto reply = request(wire::Kind::DestroyObject, payload);
    wire::Reader reader(reply.payload);
    MutationResult result{reply.status};
    if (reader.remaining() >= 17) {
        result.handle = reader.u64(); result.sequence = reader.u64(); result.duplicate = reader.u8() != 0;
    }
    if (!reader.empty()) throw std::runtime_error("unexpected CRISP destroy response data");
    return result;
}

ChangesResult CrispClient::read_changes(std::uint64_t after_sequence, std::uint32_t limit) {
    wire::Writer payload; payload.u64(after_sequence); payload.u32(limit);
    const auto reply = request(wire::Kind::ReadChanges, payload);
    wire::Reader reader(reply.payload);
    ChangesResult result; result.status = reply.status;
    if (reader.remaining() < 20) throw std::runtime_error("truncated CRISP changes response");
    result.latest_sequence = reader.u64(); result.oldest_sequence = reader.u64();
    const auto count = reader.u32();
    if (count > limit || count > reader.remaining() / 20u)
        throw std::runtime_error("invalid CRISP changes record count");
    result.changes.reserve(count);
    for (std::uint32_t i = 0; i < count; ++i) {
        Change change;
        change.sequence = reader.u64(); change.handle = reader.u64();
        change.field = reader.u16(); change.operation = reader.u8();
        (void)reader.u8();
        result.changes.push_back(change);
    }
    if (!reader.empty()) throw std::runtime_error("unexpected CRISP changes response data");
    return result;
}

SnapshotResult CrispClient::read_snapshot(std::uint32_t cursor, std::uint32_t limit,
                                          std::uint64_t snapshot_sequence) {
    wire::Writer payload; payload.u32(cursor); payload.u32(limit); payload.u64(snapshot_sequence);
    const auto reply = request(wire::Kind::ReadSnapshot, payload);
    wire::Reader reader(reply.payload);
    SnapshotResult result; result.status = reply.status;
    if (reader.remaining() < 16) throw std::runtime_error("truncated CRISP snapshot response");
    result.snapshot_sequence = reader.u64(); result.next_cursor = reader.u32();
    const auto count = reader.u32();
    if (count > limit) throw std::runtime_error("CRISP snapshot exceeds requested page limit");
    result.objects.reserve(count);
    for (std::uint32_t i = 0; i < count; ++i) result.objects.push_back(read_object(reader));
    if (!reader.empty()) throw std::runtime_error("unexpected CRISP snapshot response data");
    return result;
}

namespace {
TypedObjectView read_typed_object(wire::Reader& reader) {
    TypedObjectView object;
    object.handle = reader.u64(); object.revision = reader.u64(); object.label = reader.string16(128);
    object.value = read_value(reader);
    return object;
}
TypedMutationResult read_typed_mutation(wire::Status status, wire::Reader& reader) {
    TypedMutationResult result; result.status = status;
    if (reader.remaining() >= 17) {
        result.handle = reader.u64(); result.sequence = reader.u64(); result.duplicate = reader.u8() != 0;
    }
    if (!reader.empty()) throw std::runtime_error("unexpected typed mutation response bytes");
    return result;
}
}

TypedMutationResult CrispClient::create_value(std::string label, Value value, std::uint64_t transaction_id) {
    wire::Writer payload; payload.u64(transaction_id == 0 ? next_transaction_id() : transaction_id);
    payload.string16(label); write_value(payload, value);
    const auto reply = request(wire::Kind::CreateTyped, payload);
    wire::Reader reader(reply.payload); return read_typed_mutation(reply.status, reader);
}

TypedReadResult CrispClient::read_value(std::uint64_t handle) {
    wire::Writer payload; payload.u64(handle);
    const auto reply = request(wire::Kind::ReadTyped, payload);
    TypedReadResult result; result.status = reply.status;
    if (reply.status == wire::Status::Ok) {
        wire::Reader reader(reply.payload); result.object = read_typed_object(reader);
        if (!reader.empty()) throw std::runtime_error("unexpected typed object response bytes");
    }
    return result;
}

TypedMutationResult CrispClient::mutate_value(std::uint64_t handle, std::uint64_t expected_revision,
                                               const ValuePath& path, PathMutation operation,
                                               const Value* replacement, std::uint64_t transaction_id) {
    if ((operation == PathMutation::Set || operation == PathMutation::Append) && !replacement)
        throw std::invalid_argument("typed set/append requires replacement data");
    wire::Writer payload; payload.u64(handle); payload.u64(expected_revision);
    payload.u64(transaction_id == 0 ? next_transaction_id() : transaction_id);
    payload.u8(static_cast<std::uint8_t>(operation)); write_path(payload, path);
    if (replacement) write_value(payload, *replacement);
    const auto reply = request(wire::Kind::MutateTyped, payload);
    wire::Reader reader(reply.payload); return read_typed_mutation(reply.status, reader);
}

TypedMutationResult CrispClient::destroy_value(std::uint64_t handle, std::uint64_t expected_revision,
                                                std::uint64_t transaction_id) {
    wire::Writer payload; payload.u64(handle); payload.u64(expected_revision);
    payload.u64(transaction_id == 0 ? next_transaction_id() : transaction_id);
    const auto reply = request(wire::Kind::DestroyTyped, payload);
    wire::Reader reader(reply.payload); return read_typed_mutation(reply.status, reader);
}

TypedChangesResult CrispClient::read_typed_changes(std::uint64_t after_sequence, std::uint32_t limit) {
    wire::Writer payload; payload.u64(after_sequence); payload.u32(limit);
    const auto reply = request(wire::Kind::ReadTypedChanges, payload);
    wire::Reader reader(reply.payload); TypedChangesResult result; result.status = reply.status;
    if (reader.remaining() < 20) throw std::runtime_error("truncated typed changes response");
    result.latest_sequence = reader.u64(); result.oldest_sequence = reader.u64();
    const auto count = reader.u32(); if (count > limit || count > reader.remaining() / 17u)
        throw std::runtime_error("invalid typed change count");
    result.changes.reserve(count);
    for (std::uint32_t i = 0; i < count; ++i) {
        TypedChange change; change.sequence = reader.u64(); change.handle = reader.u64(); change.operation = reader.u8();
        result.changes.push_back(change);
    }
    if (!reader.empty()) throw std::runtime_error("unexpected typed changes response data");
    result.next_sequence = count == limit && count != 0 ? result.changes.back().sequence : result.latest_sequence;
    return result;
}

TypedSnapshotResult CrispClient::read_typed_snapshot(std::uint32_t cursor, std::uint32_t limit,
                                                      std::uint64_t snapshot_sequence) {
    wire::Writer payload; payload.u32(cursor); payload.u32(limit); payload.u64(snapshot_sequence);
    const auto reply = request(wire::Kind::ReadTypedSnapshot, payload);
    wire::Reader reader(reply.payload); TypedSnapshotResult result; result.status = reply.status;
    if (reader.remaining() < 16) throw std::runtime_error("truncated typed snapshot response");
    result.snapshot_sequence = reader.u64(); result.next_cursor = reader.u32();
    const auto count = reader.u32(); if (count > limit) throw std::runtime_error("typed snapshot exceeds page limit");
    result.objects.reserve(count);
    for (std::uint32_t i = 0; i < count; ++i) result.objects.push_back(read_typed_object(reader));
    if (!reader.empty()) throw std::runtime_error("unexpected typed snapshot response data");
    return result;
}

CustomMethodResult CrispClient::invoke_custom_method(std::uint64_t handle, std::uint64_t expected_revision,
                                                     std::string method_name, const Value& arguments,
                                                     std::uint64_t transaction_id) {
    wire::Writer payload;
    payload.u64(handle); payload.u64(expected_revision);
    payload.u64(transaction_id == 0 ? next_transaction_id() : transaction_id);
    payload.string16(method_name); write_value(payload, arguments);
    const auto reply = request(wire::Kind::InvokeCustomMethod, payload);
    wire::Reader reader(reply.payload);
    CustomMethodResult result;
    result.mutation.status = reply.status;
    if (reader.remaining() >= 17) {
        result.mutation.handle = reader.u64();
        result.mutation.sequence = reader.u64();
        result.mutation.duplicate = reader.u8() != 0;
    }
    if (reply.status == wire::Status::Ok) {
        if (reader.empty()) throw std::runtime_error("successful custom method response omitted its committed projection");
        result.object = read_typed_object(reader);
    }
    if (!reader.empty()) throw std::runtime_error("unexpected custom method response data");
    return result;
}

std::vector<CustomMethodInfo> CrispClient::list_custom_methods(std::string schema) {
    wire::Writer payload; payload.string16(schema);
    const auto reply = request(wire::Kind::ListCustomMethods, payload);
    wire::Reader reader(reply.payload);
    if (reply.status != wire::Status::Ok) throw std::runtime_error("CRISP custom method catalogue request failed");
    const auto count = reader.u32();
    if (count > 4096) throw std::runtime_error("CRISP custom method catalogue exceeds limit");
    std::vector<CustomMethodInfo> methods; methods.reserve(count);
    for (std::uint32_t i = 0; i < count; ++i) {
        CustomMethodInfo method;
        method.schema = reader.string16(160);
        method.id = method.name = reader.string16(160);
        method.description = reader.string16(512);
        method.mutates = true;
        methods.push_back(std::move(method));
    }
    if (!reader.empty()) throw std::runtime_error("unexpected custom method catalogue data");
    return methods;
}


CustomSchemaDescriptor CrispClient::describe_custom_schema(std::string schema) {
    wire::Writer payload; payload.string16(schema);
    const auto reply = request(wire::Kind::DescribeCustomSchema, payload);
    if (reply.status != wire::Status::Ok) throw std::runtime_error("CRISP custom schema description failed");
    wire::Reader reader(reply.payload);
    CustomSchemaDescriptor descriptor;
    const auto method_count = reader.u32();
    if (method_count > 4096) throw std::runtime_error("CRISP schema method catalogue exceeds limit");
    descriptor.methods.reserve(method_count);
    for (std::uint32_t i = 0; i < method_count; ++i) {
        CustomMethodInfo method;
        method.schema = reader.string16(160); method.id = reader.string16(160);
        method.name = reader.string16(160); method.description = reader.string16(512);
        const auto mutates = reader.u8(); const auto is_static = reader.u8();
        if (mutates > 1 || is_static > 1) throw std::runtime_error("invalid CRISP method flags");
        method.mutates = mutates != 0; method.is_static = is_static != 0;
        const auto argument_count = reader.u8(); if (argument_count > 32) throw std::runtime_error("CRISP method arity exceeds limit");
        for (std::uint8_t a = 0; a < argument_count; ++a) method.argument_types.push_back(reader.string16(160));
        method.result_type = reader.string16(160);
        descriptor.methods.push_back(std::move(method));
    }
    const auto constructor_count = reader.u32();
    if (constructor_count > 256) throw std::runtime_error("CRISP constructor catalogue exceeds limit");
    descriptor.constructors.reserve(constructor_count);
    for (std::uint32_t i = 0; i < constructor_count; ++i) {
        CustomConstructorInfo ctor;
        ctor.schema = reader.string16(160); ctor.id = reader.string16(160); ctor.description = reader.string16(512);
        const auto argument_count = reader.u8(); if (argument_count > 32) throw std::runtime_error("CRISP constructor arity exceeds limit");
        for (std::uint8_t a = 0; a < argument_count; ++a) ctor.argument_types.push_back(reader.string16(160));
        descriptor.constructors.push_back(std::move(ctor));
    }
    const auto has_type = reader.u8();
    if (has_type > 1) throw std::runtime_error("invalid CRISP schema descriptor presence flag");
    if (has_type != 0) {
        CustomTypeInfo type;
        type.schema = reader.string16(160); type.version = reader.u32();
        type.description = reader.string16(512); type.base_schema = reader.string16(160);
        const auto field_count = reader.u16();
        if (field_count > 256) throw std::runtime_error("CRISP schema field count exceeds limit");
        type.fields.reserve(field_count);
        for (std::uint16_t i = 0; i < field_count; ++i) {
            CustomFieldInfo field;
            field.name = reader.string16(160); field.type = reader.string16(160);
            const auto writable = reader.u8();
            if (writable > 1) throw std::runtime_error("invalid CRISP field mutability flag");
            field.writable = writable != 0;
            type.fields.push_back(std::move(field));
        }
        descriptor.type = std::move(type);
    }
    const auto migration_count = reader.u16();
    if (migration_count > 256) throw std::runtime_error("CRISP migration target count exceeds limit");
    for (std::uint16_t i = 0; i < migration_count; ++i) descriptor.migration_targets.push_back(reader.string16(160));
    if (!reader.empty()) throw std::runtime_error("unexpected custom schema description data");
    return descriptor;
}

TypedMutationResult CrispClient::migrate_custom_object(std::uint64_t handle, std::uint64_t expected_revision,
                                                          std::string target_schema, std::uint64_t transaction_id) {
    wire::Writer payload;
    payload.u64(handle); payload.u64(expected_revision);
    payload.u64(transaction_id == 0 ? next_transaction_id() : transaction_id);
    payload.string16(target_schema);
    const auto reply = request(wire::Kind::MigrateCustom, payload);
    wire::Reader reader(reply.payload);
    TypedMutationResult result; result.status = reply.status;
    if (reader.remaining() >= 17) {
        result.handle = reader.u64(); result.sequence = reader.u64(); result.duplicate = reader.u8() != 0;
    }
    if (!reader.empty()) throw std::runtime_error("unexpected CRISP custom migration response data");
    return result;
}

TypedMutationResult CrispClient::construct_custom_object(std::string label, std::string schema,
                                                         std::string constructor_id, const Value& arguments,
                                                         std::uint64_t transaction_id) {
    wire::Writer payload;
    payload.u64(transaction_id == 0 ? next_transaction_id() : transaction_id);
    payload.string16(label); payload.string16(schema); payload.string16(constructor_id); write_value(payload, arguments);
    const auto reply = request(wire::Kind::ConstructCustom, payload);
    wire::Reader reader(reply.payload);
    TypedMutationResult result; result.status = reply.status;
    if (reader.remaining() >= 17) {
        result.handle = reader.u64(); result.sequence = reader.u64(); result.duplicate = reader.u8() != 0;
    }
    if (!reader.empty()) throw std::runtime_error("unexpected custom constructor response data");
    return result;
}

CustomMethodResult CrispClient::invoke_custom_method_v2(std::uint64_t handle, std::uint64_t expected_revision,
                                                        std::string method_id, const Value& arguments,
                                                        std::uint64_t transaction_id) {
    wire::Writer payload;
    payload.u64(handle); payload.u64(expected_revision);
    payload.u64(transaction_id == 0 ? next_transaction_id() : transaction_id);
    payload.string16(method_id); write_value(payload, arguments);
    const auto reply = request(wire::Kind::InvokeCustomMethodV2, payload);
    wire::Reader reader(reply.payload);
    CustomMethodResult result; result.mutation.status = reply.status;
    if (reader.remaining() >= 17) {
        result.mutation.handle = reader.u64(); result.mutation.sequence = reader.u64();
        result.mutation.duplicate = reader.u8() != 0;
    }
    if (reply.status == wire::Status::Ok) {
        result.object = read_typed_object(reader);
        result.result = crisp::read_value(reader);
    }
    if (!reader.empty()) throw std::runtime_error("unexpected custom method v2 response data");
    return result;
}

Value CrispClient::invoke_custom_static(std::string schema, std::string method_id, const Value& arguments) {
    wire::Writer payload; payload.string16(schema); payload.string16(method_id); write_value(payload, arguments);
    const auto reply = request(wire::Kind::InvokeCustomStatic, payload);
    wire::Reader reader(reply.payload);
    auto result = crisp::read_value(reader);
    if (!reader.empty()) throw std::runtime_error("unexpected custom static method response data");
    return result;
}


bool CrispClient::compact_typed_store() {
    wire::Writer payload;
    const auto reply = request(wire::Kind::CompactTyped, payload);
    wire::Reader reader(reply.payload);
    const bool success = reader.u8() != 0;
    if (!reader.empty()) throw std::runtime_error("unexpected compact response data");
    return success;
}

} // namespace crisp
