#include "crisp/http_server.hpp"
#include "crisp/protocol.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <charconv>
#include <chrono>
#include <condition_variable>
#include <cctype>
#include <cstring>
#include <deque>
#include <iostream>
#include <map>
#include <mutex>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

#ifdef _WIN32
  #ifndef WIN32_LEAN_AND_MEAN
    #define WIN32_LEAN_AND_MEAN
  #endif
  #include <winsock2.h>
  #include <ws2tcpip.h>
  using socket_t = SOCKET;
  static constexpr socket_t invalid_socket = INVALID_SOCKET;
  static int socket_error() { return WSAGetLastError(); }
  static void close_socket(socket_t s) { if (s != invalid_socket) closesocket(s); }
  static bool would_block(int e) { return e == WSAEINTR; }
#else
  #include <arpa/inet.h>
  #include <netinet/in.h>
  #include <sys/socket.h>
  #include <unistd.h>
  #include <cerrno>
  using socket_t = int;
  static constexpr socket_t invalid_socket = -1;
  static int socket_error() { return errno; }
  static void close_socket(socket_t s) { if (s != invalid_socket) ::close(s); }
  static bool would_block(int e) { return e == EINTR; }
#endif

namespace crisp {
namespace {
std::atomic<bool> g_stop{false};

std::string lower(std::string s) {
    std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return s;
}
std::string trim(std::string s) {
    const auto first = s.find_first_not_of(" \t");
    if (first == std::string::npos) return {};
    const auto last = s.find_last_not_of(" \t");
    return s.substr(first, last - first + 1);
}

struct HttpRequest {
    std::string method;
    std::string path;
    std::map<std::string, std::string> headers;
    std::vector<std::uint8_t> body;
};
struct HttpResponse {
    int status{200};
    std::string content_type{"text/plain; charset=utf-8"};
    std::vector<std::uint8_t> body;
    std::vector<std::pair<std::string, std::string>> headers;
};

bool send_all(socket_t socket, const std::uint8_t* data, std::size_t size) {
    std::size_t sent = 0;
    while (sent < size) {
#ifdef _WIN32
        const int n = ::send(socket, reinterpret_cast<const char*>(data + sent),
                             static_cast<int>(std::min<std::size_t>(size - sent, 1u << 30u)), 0);
#else
        const auto n = ::send(socket, data + sent, size - sent, MSG_NOSIGNAL);
#endif
        if (n <= 0) return false;
        sent += static_cast<std::size_t>(n);
    }
    return true;
}

bool receive_request(socket_t socket, HttpRequest& request, std::size_t max_bytes, std::string& error) {
    std::vector<std::uint8_t> buffer;
    buffer.reserve(8192);
    std::array<std::uint8_t, 4096> chunk{};
    std::size_t header_end = std::string::npos;
    while (header_end == std::string::npos) {
#ifdef _WIN32
        const int n = ::recv(socket, reinterpret_cast<char*>(chunk.data()), static_cast<int>(chunk.size()), 0);
#else
        const auto n = ::recv(socket, chunk.data(), chunk.size(), 0);
#endif
        if (n <= 0) { error = "incomplete request headers"; return false; }
        buffer.insert(buffer.end(), chunk.begin(), chunk.begin() + n);
        if (buffer.size() > 16384) { error = "request headers too large"; return false; }
        const std::string_view view(reinterpret_cast<const char*>(buffer.data()), buffer.size());
        const auto pos = view.find("\r\n\r\n");
        if (pos != std::string_view::npos) header_end = pos + 4;
    }

    const std::string header_text(reinterpret_cast<const char*>(buffer.data()), header_end);
    const auto first_end = header_text.find("\r\n");
    if (first_end == std::string::npos) { error = "invalid request line"; return false; }
    const auto request_line = header_text.substr(0, first_end);
    std::istringstream line(request_line);
    std::string version;
    if (!(line >> request.method >> request.path >> version) || version != "HTTP/1.1") {
        error = "only HTTP/1.1 request lines are accepted"; return false;
    }
    if (request.path.find("..") != std::string::npos || request.path.find('#') != std::string::npos) {
        error = "invalid request path"; return false;
    }

    std::size_t content_length = 0;
    bool saw_content_length = false;
    std::size_t pos = first_end + 2;
    while (pos + 2 <= header_text.size()) {
        const auto end = header_text.find("\r\n", pos);
        if (end == std::string::npos || end == pos) break;
        const auto colon = header_text.find(':', pos);
        if (colon == std::string::npos || colon >= end) { error = "malformed header"; return false; }
        const auto name = lower(trim(header_text.substr(pos, colon - pos)));
        const auto value = trim(header_text.substr(colon + 1, end - colon - 1));
        if (name.empty() || name.find_first_of(" \t") != std::string::npos) { error = "invalid header name"; return false; }
        if (name == "content-length") {
            if (saw_content_length) { error = "duplicate content-length"; return false; }
            saw_content_length = true;
            const auto [ptr, ec] = std::from_chars(value.data(), value.data() + value.size(), content_length);
            if (ec != std::errc{} || ptr != value.data() + value.size()) { error = "invalid content-length"; return false; }
        } else if (name == "transfer-encoding") {
            error = "transfer-encoding is not supported"; return false;
        } else {
            if (request.headers.contains(name)) { error = "duplicate header"; return false; }
            request.headers.emplace(name, value);
        }
        pos = end + 2;
    }
    if (content_length > max_bytes) { error = "request body too large"; return false; }
    if (request.method == "POST" && !saw_content_length) { error = "content-length required"; return false; }
    const auto already = buffer.size() - header_end;
    if (already > content_length) { error = "unexpected trailing request bytes"; return false; }
    request.body.assign(buffer.begin() + static_cast<std::ptrdiff_t>(header_end), buffer.end());
    while (request.body.size() < content_length) {
        const auto remaining = content_length - request.body.size();
#ifdef _WIN32
        const int n = ::recv(socket, reinterpret_cast<char*>(chunk.data()),
                             static_cast<int>(std::min(remaining, chunk.size())), 0);
#else
        const auto n = ::recv(socket, chunk.data(), std::min(remaining, chunk.size()), 0);
#endif
        if (n <= 0) { error = "incomplete request body"; return false; }
        request.body.insert(request.body.end(), chunk.begin(), chunk.begin() + n);
    }
    return true;
}

std::string status_text(int code) {
    switch (code) {
        case 200: return "OK"; case 204: return "No Content"; case 400: return "Bad Request";
        case 401: return "Unauthorized"; case 403: return "Forbidden"; case 404: return "Not Found";
        case 405: return "Method Not Allowed"; case 413: return "Payload Too Large";
        case 415: return "Unsupported Media Type"; case 429: return "Too Many Requests";
        case 500: return "Internal Server Error"; case 503: return "Service Unavailable";
        default: return "Error";
    }
}
void send_response(socket_t socket, const HttpResponse& response,
                   const std::string& allow_origin) {
    std::ostringstream head;
    head << "HTTP/1.1 " << response.status << ' ' << status_text(response.status) << "\r\n";
    head << "Content-Type: " << response.content_type << "\r\n";
    head << "Content-Length: " << response.body.size() << "\r\n";
    head << "Connection: close\r\n";
    head << "Cache-Control: no-store\r\n";
    head << "X-Content-Type-Options: nosniff\r\n";
    head << "Referrer-Policy: no-referrer\r\n";
    if (!allow_origin.empty()) {
        head << "Access-Control-Allow-Origin: " << allow_origin << "\r\n";
        head << "Vary: Origin\r\n";
    }
    for (const auto& [k, v] : response.headers) head << k << ": " << v << "\r\n";
    head << "\r\n";
    const auto text = head.str();
    (void)send_all(socket, reinterpret_cast<const std::uint8_t*>(text.data()), text.size());
    if (!response.body.empty()) (void)send_all(socket, response.body.data(), response.body.size());
}

bool constant_time_equal(const std::string& a, const std::string& b) {
    if (a.size() != b.size()) return false;
    unsigned char diff = 0;
    for (std::size_t i = 0; i < a.size(); ++i) diff |= static_cast<unsigned char>(a[i] ^ b[i]);
    return diff == 0;
}

void write_object(wire::Writer& w, const ObjectView& o) {
    w.u64(o.handle); w.u64(o.change_stamp); w.f64(o.value); w.f64(o.minimum); w.f64(o.maximum);
    w.u32(o.flags);
    for (const auto stamp : o.field_stamps) w.u64(stamp);
    w.string16(o.label);
}

void write_typed_object(wire::Writer& w, const TypedObjectView& object) {
    w.u64(object.handle); w.u64(object.revision); w.string16(object.label); write_value(w, object.value);
}
void write_typed_mutation(wire::Writer& w, const TypedMutationResult& result) {
    w.u64(result.handle); w.u64(result.sequence); w.u8(result.duplicate ? 1 : 0);
}

HttpResponse process_crisp(const HttpRequest& request, ObjectVault& vault, TypedVault& typed_vault,
                           CustomTypeRegistry& custom_types, const std::string& tenant, bool read_only) {
    HttpResponse response;
    response.content_type = "application/vnd.crisp.v1";
    try {
        const auto frame = wire::decode(request.body, false);
        const bool numeric_kind = static_cast<std::uint8_t>(frame.kind) <= 6;
        const bool mutation = frame.kind == wire::Kind::CreateNumeric || frame.kind == wire::Kind::SetNumber ||
                              frame.kind == wire::Kind::DestroyObject || frame.kind == wire::Kind::CreateTyped ||
                              frame.kind == wire::Kind::MutateTyped || frame.kind == wire::Kind::DestroyTyped ||
                              frame.kind == wire::Kind::CompactTyped || frame.kind == wire::Kind::InvokeCustomMethod ||
                              frame.kind == wire::Kind::ConstructCustom ||
                              frame.kind == wire::Kind::MigrateCustom;
        wire::Reader r(frame.payload);
        wire::Writer payload;
        wire::Status status = wire::Status::Ok;
        if (read_only && mutation) status = wire::Status::Unauthorized;
        else if (numeric_kind && tenant != "default") status = wire::Status::Unauthorized;
        else if (frame.kind == wire::Kind::CompactTyped && tenant != "default") status = wire::Status::Unauthorized;
        else switch (frame.kind) {
            case wire::Kind::CreateNumeric: {
                const auto tx = r.u64(); const auto value = r.f64(); const auto minimum = r.f64();
                const auto maximum = r.f64(); const auto label = r.string16(128);
                if (!r.empty()) throw wire::DecodeError("unexpected create payload bytes");
                const auto result = vault.create_numeric(value, minimum, maximum, label, tx);
                status = result.status; payload.u64(result.handle); payload.u64(result.sequence); payload.u8(result.duplicate ? 1 : 0); break;
            }
            case wire::Kind::SetNumber: {
                const auto handle = r.u64(); const auto field = static_cast<wire::Field>(r.u16());
                const auto expected = r.u64(); const auto tx = r.u64(); const auto value = r.f64();
                if (!r.empty()) throw wire::DecodeError("unexpected set payload bytes");
                const auto result = vault.set_number(handle, field, expected, tx, value);
                status = result.status; payload.u64(result.handle); payload.u64(result.sequence); payload.u8(result.duplicate ? 1 : 0); break;
            }
            case wire::Kind::ReadObject: {
                const auto handle = r.u64(); if (!r.empty()) throw wire::DecodeError("unexpected read payload bytes");
                const auto result = vault.read(handle); status = result.status; if (status == wire::Status::Ok) write_object(payload, result.object); break;
            }
            case wire::Kind::DestroyObject: {
                const auto handle = r.u64(); const auto tx = r.u64();
                if (!r.empty()) throw wire::DecodeError("unexpected destroy payload bytes");
                const auto result = vault.destroy(handle, tx); status = result.status;
                payload.u64(result.handle); payload.u64(result.sequence); payload.u8(result.duplicate ? 1 : 0); break;
            }
            case wire::Kind::ReadChanges: {
                const auto after = r.u64(); const auto limit = r.u32();
                if (!r.empty()) throw wire::DecodeError("unexpected changes payload bytes");
                const auto result = vault.read_changes(after, limit); status = result.status;
                payload.u64(result.latest_sequence); payload.u64(result.oldest_sequence);
                payload.u32(static_cast<std::uint32_t>(result.changes.size()));
                for (const auto& c : result.changes) { payload.u64(c.sequence); payload.u64(c.handle); payload.u16(c.field); payload.u8(c.operation); payload.u8(0); }
                break;
            }
            case wire::Kind::ReadSnapshot: {
                const auto cursor = r.u32(); const auto limit = r.u32(); const auto snapshot_seq = r.u64();
                if (!r.empty()) throw wire::DecodeError("unexpected snapshot payload bytes");
                const auto result = vault.read_snapshot(cursor, limit, snapshot_seq); status = result.status;
                payload.u64(result.snapshot_sequence); payload.u32(result.next_cursor); payload.u32(static_cast<std::uint32_t>(result.objects.size()));
                for (const auto& o : result.objects) write_object(payload, o); break;
            }
            case wire::Kind::CreateTyped: {
                const auto tx = r.u64(); const auto label = r.string16(128); const auto value = read_value(r);
                if (!r.empty()) throw wire::DecodeError("unexpected typed create payload bytes");
                std::string validation_error;
                if (value.type == ValueType::Custom && !custom_types.validate_object(value, validation_error)) {
                    status = wire::Status::Invalid;
                    break;
                }
                const auto result = typed_vault.create(tenant, label, value, tx); status = result.status; write_typed_mutation(payload, result); break;
            }
            case wire::Kind::ReadTyped: {
                const auto handle = r.u64(); if (!r.empty()) throw wire::DecodeError("unexpected typed read payload bytes");
                const auto result = typed_vault.read(tenant, handle); status = result.status;
                if (status == wire::Status::Ok) write_typed_object(payload, result.object); break;
            }
            case wire::Kind::MutateTyped: {
                const auto handle = r.u64(); const auto expected = r.u64(); const auto tx = r.u64();
                const auto raw_operation = r.u8(); if (raw_operation < 1 || raw_operation > 3) throw wire::DecodeError("invalid typed mutation operation");
                const auto path = read_path(r); std::optional<Value> replacement;
                if (raw_operation == static_cast<std::uint8_t>(PathMutation::Set) || raw_operation == static_cast<std::uint8_t>(PathMutation::Append))
                    replacement = read_value(r);
                if (!r.empty()) throw wire::DecodeError("unexpected typed mutation payload bytes");
                const auto current = typed_vault.read(tenant, handle);
                if (current.status == wire::Status::Ok && current.object.value.type == ValueType::Custom &&
                    custom_types.has_type(current.object.value.schema)) {
                    Value candidate = current.object.value;
                    std::string mutation_error;
                    const bool changed = mutate_value(candidate, path, static_cast<PathMutation>(raw_operation),
                                                      replacement ? &*replacement : nullptr, mutation_error);
                    std::string validation_error;
                    if (!changed || !custom_types.validate_user_mutation(current.object.value, candidate, validation_error)) {
                        status = wire::Status::Invalid;
                        write_typed_mutation(payload, TypedMutationResult{status, handle, current.object.revision, false, std::nullopt, std::nullopt});
                        break;
                    }
                }
                const auto result = typed_vault.mutate(tenant, handle, expected, tx, path,
                    static_cast<PathMutation>(raw_operation), replacement ? &*replacement : nullptr);
                status = result.status; write_typed_mutation(payload, result); break;
            }
            case wire::Kind::DestroyTyped: {
                const auto handle = r.u64(); const auto expected = r.u64(); const auto tx = r.u64();
                if (!r.empty()) throw wire::DecodeError("unexpected typed destroy payload bytes");
                const auto result = typed_vault.destroy(tenant, handle, expected, tx); status = result.status; write_typed_mutation(payload, result); break;
            }
            case wire::Kind::ReadTypedChanges: {
                const auto after = r.u64(); const auto limit = r.u32();
                if (!r.empty()) throw wire::DecodeError("unexpected typed changes payload bytes");
                const auto result = typed_vault.read_changes(tenant, after, limit); status = result.status;
                payload.u64(result.latest_sequence); payload.u64(result.oldest_sequence);
                payload.u32(static_cast<std::uint32_t>(result.changes.size()));
                for (const auto& change : result.changes) { payload.u64(change.sequence); payload.u64(change.handle); payload.u8(change.operation); }
                break;
            }
            case wire::Kind::ReadTypedSnapshot: {
                const auto cursor = r.u32(); const auto limit = r.u32(); const auto snapshot_seq = r.u64();
                if (!r.empty()) throw wire::DecodeError("unexpected typed snapshot payload bytes");
                const auto result = typed_vault.read_snapshot(tenant, cursor, limit, snapshot_seq); status = result.status;
                std::vector<std::vector<std::uint8_t>> encoded_objects;
                encoded_objects.reserve(result.objects.size());
                auto next_cursor = result.next_cursor;
                std::size_t encoded_size = 16;
                for (const auto& object : result.objects) {
                    wire::Writer item; write_typed_object(item, object);
                    if (encoded_size + item.data().size() > wire::kMaxPayload - 2) {
                        if (encoded_objects.empty()) status = wire::Status::Capacity;
                        else next_cursor = static_cast<std::uint32_t>(object.handle & 0xFFFFFFFFull);
                        break;
                    }
                    encoded_size += item.data().size();
                    encoded_objects.push_back(item.data());
                }
                payload.u64(result.snapshot_sequence); payload.u32(next_cursor);
                payload.u32(static_cast<std::uint32_t>(encoded_objects.size()));
                for (const auto& item : encoded_objects) payload.bytes(item);
                break;
            }
            case wire::Kind::CompactTyped: {
                if (!r.empty()) throw wire::DecodeError("unexpected compaction payload bytes");
                const bool compacted = typed_vault.compact();
                payload.u8(compacted ? 1 : 0);
                status = compacted ? wire::Status::Ok : wire::Status::Internal;
                break;
            }
            case wire::Kind::ListCustomMethods: {
                const auto schema = r.string16(160);
                if (!r.empty()) throw wire::DecodeError("unexpected custom method catalogue payload bytes");
                const auto methods = custom_types.methods(schema);
                if (methods.size() > 4096) { status = wire::Status::Capacity; break; }
                payload.u32(static_cast<std::uint32_t>(methods.size()));
                for (const auto& method : methods) {
                    payload.string16(method.schema); payload.string16(method.name); payload.string16(method.description);
                }
                break;
            }
            case wire::Kind::DescribeCustomSchema: {
                const auto schema = r.string16(160);
                if (!r.empty()) throw wire::DecodeError("unexpected custom schema description payload bytes");
                const auto methods = custom_types.methods(schema);
                const auto constructors = custom_types.constructors(schema);
                if (methods.size() > 4096 || constructors.size() > 256) { status = wire::Status::Capacity; break; }
                payload.u32(static_cast<std::uint32_t>(methods.size()));
                for (const auto& method : methods) {
                    payload.string16(method.schema); payload.string16(method.id); payload.string16(method.name);
                    payload.string16(method.description); payload.u8(method.mutates ? 1 : 0);
                    payload.u8(method.is_static ? 1 : 0);
                    payload.u8(static_cast<std::uint8_t>(method.argument_types.size()));
                    for (const auto& type : method.argument_types) payload.string16(type);
                    payload.string16(method.result_type);
                }
                payload.u32(static_cast<std::uint32_t>(constructors.size()));
                for (const auto& constructor : constructors) {
                    payload.string16(constructor.schema); payload.string16(constructor.id);
                    payload.string16(constructor.description);
                    payload.u8(static_cast<std::uint8_t>(constructor.argument_types.size()));
                    for (const auto& type : constructor.argument_types) payload.string16(type);
                }
                const auto registered_types = custom_types.types();
                const auto type = std::find_if(registered_types.begin(), registered_types.end(),
                    [&](const CustomTypeInfo& item) { return item.schema == schema; });
                payload.u8(type != registered_types.end() ? 1 : 0);
                if (type != registered_types.end()) {
                    payload.string16(type->schema); payload.u32(type->version);
                    payload.string16(type->description); payload.string16(type->base_schema);
                    if (type->fields.size() > 256) { status = wire::Status::Capacity; break; }
                    payload.u16(static_cast<std::uint16_t>(type->fields.size()));
                    for (const auto& field : type->fields) {
                        payload.string16(field.name); payload.string16(field.type);
                        payload.u8(field.writable ? 1 : 0);
                    }
                }
                const auto migration_targets = custom_types.migration_targets(schema);
                if (migration_targets.size() > 256) { status = wire::Status::Capacity; break; }
                payload.u16(static_cast<std::uint16_t>(migration_targets.size()));
                for (const auto& target : migration_targets) payload.string16(target);
                break;
            }
            case wire::Kind::MigrateCustom: {
                const auto handle = r.u64(); const auto expected = r.u64(); const auto tx = r.u64();
                const auto target_schema = r.string16(160);
                if (!r.empty()) throw wire::DecodeError("unexpected custom migration payload bytes");
                const auto current = typed_vault.read(tenant, handle);
                if (current.status != wire::Status::Ok) { status = current.status; break; }
                if (current.object.value.type != ValueType::Custom) { status = wire::Status::Unsupported; break; }
                Value migrated;
                try {
                    migrated = current.object.value.schema == target_schema
                        ? current.object.value
                        : custom_types.migrate(current.object.value.schema, target_schema, current.object.value);
                } catch (const std::exception&) {
                    status = wire::Status::Invalid;
                    break;
                }
                const auto result = typed_vault.mutate(tenant, handle, expected, tx, {}, PathMutation::Set, &migrated);
                status = result.status; write_typed_mutation(payload, result);
                break;
            }
            case wire::Kind::ConstructCustom: {
                const auto tx = r.u64(); const auto label = r.string16(128);
                const auto schema = r.string16(160); const auto constructor_id = r.string16(160);
                const auto arguments = read_value(r);
                if (!r.empty()) throw wire::DecodeError("unexpected custom constructor payload bytes");
                const auto value = custom_types.construct(schema, constructor_id, arguments);
                const auto result = typed_vault.create(tenant, label, value, tx);
                status = result.status; write_typed_mutation(payload, result);
                break;
            }
            case wire::Kind::InvokeCustomStatic: {
                const auto schema = r.string16(160); const auto method_id = r.string16(160);
                const auto arguments = read_value(r);
                if (!r.empty()) throw wire::DecodeError("unexpected static invocation payload bytes");
                const auto descriptor = custom_types.method_info(schema, method_id);
                const auto handler = custom_types.static_method(schema, method_id);
                if (!descriptor || !descriptor->is_static || !handler) { status = wire::Status::Unsupported; break; }
                const auto result = handler(arguments);
                validate_value(result);
                write_value(payload, result);
                break;
            }
            case wire::Kind::InvokeCustomMethodV2: {
                const auto handle = r.u64(); const auto expected = r.u64(); const auto tx = r.u64();
                const auto method_id = r.string16(160); const auto arguments = read_value(r);
                if (!r.empty()) throw wire::DecodeError("unexpected custom method v2 payload bytes");
                const auto current = typed_vault.read(tenant, handle);
                if (current.status != wire::Status::Ok) { status = current.status; break; }
                if (current.object.value.type != ValueType::Custom) { status = wire::Status::Unsupported; break; }
                const auto descriptor = custom_types.method_info(current.object.value.schema, method_id);
                const auto handler = custom_types.method(current.object.value.schema, method_id);
                if (!descriptor || descriptor->is_static || !handler) { status = wire::Status::Unsupported; break; }
                if (read_only && descriptor->mutates) { status = wire::Status::Unauthorized; break; }
                const auto validated_handler = [&custom_types, handler](const Value& state, const Value& args) {
                    auto execution = handler(state, args);
                    if (execution.mutates) {
                        std::string validation_error;
                        if (!custom_types.validate_user_mutation(state, execution.state, validation_error))
                            throw wire::DecodeError(validation_error);
                    }
                    validate_value(execution.result);
                    return execution;
                };
                const auto result = typed_vault.invoke_method(tenant, handle, expected, tx, method_id, arguments, validated_handler);
                status = result.status; write_typed_mutation(payload, result);
                if (status == wire::Status::Ok) {
                    if (!result.object || !result.method_result) status = wire::Status::Internal;
                    else { write_typed_object(payload, *result.object); write_value(payload, *result.method_result); }
                }
                break;
            }
            case wire::Kind::InvokeCustomMethod: {
                const auto handle = r.u64(); const auto expected = r.u64(); const auto tx = r.u64();
                const auto method_name = r.string16(128); const auto arguments = read_value(r);
                if (!r.empty()) throw wire::DecodeError("unexpected custom method invocation payload bytes");
                const auto current = typed_vault.read(tenant, handle);
                if (current.status != wire::Status::Ok) { status = current.status; break; }
                if (current.object.value.type != ValueType::Custom) { status = wire::Status::Unsupported; break; }
                const auto handler = custom_types.method(current.object.value.schema, method_name);
                if (!handler) { status = wire::Status::Unsupported; break; }
                const auto validated_handler = [&custom_types, handler](const Value& state, const Value& args) {
                    auto execution = handler(state, args);
                    if (execution.mutates) {
                        std::string validation_error;
                        if (!custom_types.validate_user_mutation(state, execution.state, validation_error))
                            throw wire::DecodeError(validation_error);
                    }
                    return execution;
                };
                const auto result = typed_vault.invoke_method(tenant, handle, expected, tx, method_name, arguments, validated_handler);
                status = result.status; write_typed_mutation(payload, result);
                if (status == wire::Status::Ok) {
                    if (result.object) write_typed_object(payload, *result.object);
                    else status = wire::Status::Internal;
                }
                break;
            }
            default: status = wire::Status::Unsupported; break;
        }
        wire::Writer out; out.u16(static_cast<std::uint16_t>(status)); out.bytes(payload.data());
        response.body = wire::encode(wire::Frame{frame.kind, 0, frame.request_id, std::move(out).take()}, true);
        return response;
    } catch (const wire::DecodeError&) {
        response.status = 400; const std::string msg = "invalid CRISP binary request";
        response.body.assign(msg.begin(), msg.end()); response.content_type = "text/plain; charset=utf-8"; return response;
    } catch (const std::exception&) {
        response.status = 500; const std::string msg = "internal CRISP error";
        response.body.assign(msg.begin(), msg.end()); response.content_type = "text/plain; charset=utf-8"; return response;
    }
}

} // namespace

struct HttpServer::Impl {
    explicit Impl(Config c, ObjectVault& v, TypedVault& tv, CustomTypeRegistry& ct) : config(std::move(c)), vault(v), typed_vault(tv), custom_types(ct) {}
    Config config;
    ObjectVault& vault;
    TypedVault& typed_vault;
    CustomTypeRegistry& custom_types;
    std::atomic<bool> stopping{false};
    std::atomic<std::uint64_t> accepted{0}, requests{0}, rejected{0};
    std::mutex queue_mutex;
    std::condition_variable queue_cv;
    std::deque<socket_t> queue;
    std::vector<std::thread> workers;
    socket_t listener{invalid_socket};

    std::string allowed_origin(const HttpRequest& request) const {
        const auto it = request.headers.find("origin");
        if (it == request.headers.end()) return {};
        if (std::find(config.allowed_origins.begin(), config.allowed_origins.end(), it->second) != config.allowed_origins.end())
            return it->second;
        return "!denied!";
    }

    struct Identity { std::string tenant{"default"}; bool read_only{}; };
    std::optional<Identity> authenticate(const HttpRequest& request) const {
        const bool configured = !config.api_token.empty() || !config.tenant_credentials.empty();
        if (!configured) return Identity{}; // Local development mode only.
        const auto it = request.headers.find("authorization");
        if (it == request.headers.end() || it->second.rfind("Bearer ", 0) != 0) return std::nullopt;
        const auto token = it->second.substr(7);
        if (!config.api_token.empty() && constant_time_equal(token, config.api_token)) return Identity{"default", false};
        for (const auto& credential : config.tenant_credentials)
            if (constant_time_equal(token, credential.token)) return Identity{credential.tenant, credential.read_only};
        return std::nullopt;
    }

    HttpResponse handle(const HttpRequest& req) {
        HttpResponse out;
        const auto origin = allowed_origin(req);
        if (origin == "!denied!") { out.status = 403; out.body = {'f','o','r','b','i','d','d','e','n'}; return out; }
        if (req.method == "OPTIONS") {
            out.status = 204;
            out.headers.emplace_back("Access-Control-Allow-Methods", "GET, POST, OPTIONS");
            out.headers.emplace_back("Access-Control-Allow-Headers", "Content-Type, Authorization");
            out.headers.emplace_back("Access-Control-Max-Age", "600");
            return out;
        }
        const auto identity = authenticate(req);
        if (!identity) { out.status = 401; out.body = {'u','n','a','u','t','h','o','r','i','z','e','d'}; return out; }
        if (req.method == "GET" && req.path == "/health") {
            const std::string body = "{\"status\":\"ok\",\"service\":\"crisp\",\"protocol\":1}";
            out.content_type = "application/json; charset=utf-8";
            out.body.assign(body.begin(), body.end());
            return out;
        }
        if (req.method == "GET" && req.path == "/metrics") {
            if (identity->tenant != "default" || identity->read_only) { out.status = 403; out.body = {'f','o','r','b','i','d','d','e','n'}; return out; }
            std::ostringstream body;
            body << "crisp_http_accepted_total " << accepted.load() << "\n"
                 << "crisp_http_requests_total " << requests.load() << "\n"
                 << "crisp_http_rejected_total " << rejected.load() << "\n"
                 << "crisp_store_objects_capacity " << vault.capacity() << "\n"
                 << "crisp_store_change_sequence " << vault.latest_sequence() << "\n";
            const auto s = body.str(); out.content_type = "text/plain; version=0.0.4";
            out.body.assign(s.begin(), s.end()); return out;
        }
        if (req.method != "POST") { out.status = 405; out.body = {'m','e','t','h','o','d'}; return out; }
        if (req.path != "/crisp/v1") { out.status = 404; out.body = {'n','o','t',' ','f','o','u','n','d'}; return out; }
        const auto ct = req.headers.find("content-type");
        if (ct == req.headers.end() || ct->second != "application/vnd.crisp.v1") {
            out.status = 415; out.body = {'c','o','n','t','e','n','t','-','t','y','p','e'}; return out;
        }
        ++requests;
        out = process_crisp(req, vault, typed_vault, custom_types, identity->tenant, identity->read_only);
        return out;
    }

    void worker_loop() {
        for (;;) {
            socket_t s = invalid_socket;
            {
                std::unique_lock lock(queue_mutex);
                queue_cv.wait(lock, [&] { return stopping.load() || !queue.empty(); });
                if (queue.empty() && stopping.load()) return;
                s = queue.front(); queue.pop_front();
            }
            HttpRequest req;
            std::string error;
            HttpResponse resp;
            std::string origin;
            if (receive_request(s, req, config.max_request_bytes, error)) {
                resp = handle(req);
                const auto it = req.headers.find("origin");
                if (it != req.headers.end() && allowed_origin(req) == it->second) origin = it->second;
            } else {
                ++rejected;
                resp.status = error.find("too large") != std::string::npos ? 413 : 400;
                resp.body.assign(error.begin(), error.end());
            }
            send_response(s, resp, origin);
            close_socket(s);
        }
    }

    int run() {
#ifdef _WIN32
        WSADATA wsa{};
        if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0) { std::cerr << "WSAStartup failed\n"; return 1; }
#endif
        listener = ::socket(AF_INET, SOCK_STREAM, 0);
        if (listener == invalid_socket) { std::cerr << "socket creation failed: " << socket_error() << '\n'; return 1; }
        int reuse = 1;
#ifdef _WIN32
        setsockopt(listener, SOL_SOCKET, SO_REUSEADDR, reinterpret_cast<const char*>(&reuse), sizeof(reuse));
#else
        setsockopt(listener, SOL_SOCKET, SO_REUSEADDR, &reuse, sizeof(reuse));
#endif
        sockaddr_in address{};
        address.sin_family = AF_INET;
        address.sin_port = htons(config.port);
        if (inet_pton(AF_INET, config.host.c_str(), &address.sin_addr) != 1) {
            std::cerr << "CRISP_HOST must be an IPv4 address\n"; close_socket(listener); return 1;
        }
        if (::bind(listener, reinterpret_cast<sockaddr*>(&address), sizeof(address)) != 0 || ::listen(listener, 128) != 0) {
            std::cerr << "bind/listen failed: " << socket_error() << '\n'; close_socket(listener); return 1;
        }
        stopping = false;
        g_stop = false;
        workers.reserve(config.workers);
        for (std::size_t i = 0; i < config.workers; ++i) workers.emplace_back([this] { worker_loop(); });
        std::cout << "CRISP listening on " << config.host << ':' << config.port
                  << " with " << config.workers << " workers; WebSocket disabled\n";
        if (config.api_token.empty() && config.tenant_credentials.empty()) std::cout << "WARNING: no bearer credentials configured; authentication is disabled (local development only).\n";

        while (!stopping.load()) {
            sockaddr_in peer{};
#ifdef _WIN32
            int peer_len = sizeof(peer);
#else
            socklen_t peer_len = sizeof(peer);
#endif
            const socket_t client = ::accept(listener, reinterpret_cast<sockaddr*>(&peer), &peer_len);
            if (client == invalid_socket) {
                const int err = socket_error();
                if (stopping.load() || would_block(err)) continue;
                std::cerr << "accept failed: " << err << '\n';
                continue;
            }
            ++accepted;
            // Bound idle clients so a slow peer cannot occupy a worker indefinitely.
#ifdef _WIN32
            const DWORD timeout_ms = 5000;
            setsockopt(client, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&timeout_ms), sizeof(timeout_ms));
            setsockopt(client, SOL_SOCKET, SO_SNDTIMEO, reinterpret_cast<const char*>(&timeout_ms), sizeof(timeout_ms));
#else
            timeval timeout{}; timeout.tv_sec = 5; timeout.tv_usec = 0;
            setsockopt(client, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout));
            setsockopt(client, SOL_SOCKET, SO_SNDTIMEO, &timeout, sizeof(timeout));
#endif
            {
                std::lock_guard lock(queue_mutex);
                if (queue.size() >= config.queue_capacity) {
                    ++rejected;
                    const std::string body = "server busy";
                    HttpResponse busy; busy.status = 503; busy.body.assign(body.begin(), body.end());
                    send_response(client, busy, {}); close_socket(client); continue;
                }
                queue.push_back(client);
            }
            queue_cv.notify_one();
        }
        {
            std::lock_guard lock(queue_mutex);
            stopping = true;
        }
        queue_cv.notify_all();
        for (auto& worker : workers) if (worker.joinable()) worker.join();
        close_socket(listener);
#ifdef _WIN32
        WSACleanup();
#endif
        return 0;
    }
};

HttpServer::HttpServer(Config config, ObjectVault& vault, TypedVault& typed_vault, CustomTypeRegistry& custom_types)
    : impl_(std::make_unique<Impl>(std::move(config), vault, typed_vault, custom_types)) {}
HttpServer::~HttpServer() { stop(); }
int HttpServer::run() { return impl_->run(); }
void HttpServer::stop() noexcept {
    if (!impl_) return;
    impl_->stopping = true;
    if (impl_->listener != invalid_socket) {
#ifdef _WIN32
        shutdown(impl_->listener, SD_BOTH);
#else
        shutdown(impl_->listener, SHUT_RDWR);
#endif
        close_socket(impl_->listener);
        impl_->listener = invalid_socket;
    }
    impl_->queue_cv.notify_all();
}
} // namespace crisp
