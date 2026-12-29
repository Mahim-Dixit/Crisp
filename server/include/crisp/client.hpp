#pragma once

#include "crisp/store.hpp"
#include "crisp/typed_store.hpp"
#include "crisp/custom.hpp"
#include "crisp/custom_registry.hpp"

#include <optional>

#include <atomic>
#include <cstdint>
#include <string>

namespace crisp {

struct CustomMethodResult {
    TypedMutationResult mutation;
    std::optional<TypedObjectView> object;
    std::optional<Value> result;
};
struct CustomSchemaDescriptor {
    std::vector<CustomMethodInfo> methods;
    std::vector<CustomConstructorInfo> constructors;
    std::optional<CustomTypeInfo> type;
    std::vector<std::string> migration_targets;
};

// C++ application SDK for editing the same server-owned CRISP object space as React.
// Each operation uses the CRISP binary protocol over ordinary HTTP request/response.
// It does not create a second local copy of the store and does not use WebSocket.
class CrispClient {
public:
    explicit CrispClient(std::string host = "127.0.0.1", std::uint16_t port = 9080,
                         std::string bearer_token = {}, unsigned timeout_ms = 5000);
    ~CrispClient();

    CrispClient(const CrispClient&) = delete;
    CrispClient& operator=(const CrispClient&) = delete;
    CrispClient(CrispClient&&) = delete;
    CrispClient& operator=(CrispClient&&) = delete;

    MutationResult create_numeric(double value, double minimum, double maximum,
                                  std::string label, std::uint64_t transaction_id = 0);
    MutationResult set_number(std::uint64_t handle, wire::Field field,
                              std::uint64_t expected_field_stamp, double value,
                              std::uint64_t transaction_id = 0);
    MutationResult set_number(const ObjectView& current, wire::Field field,
                              double value, std::uint64_t transaction_id = 0);
    ReadResult read(std::uint64_t handle);
    MutationResult destroy(std::uint64_t handle, std::uint64_t transaction_id = 0);
    ChangesResult read_changes(std::uint64_t after_sequence, std::uint32_t limit = 256);
    SnapshotResult read_snapshot(std::uint32_t cursor = 0, std::uint32_t limit = 250,
                                 std::uint64_t snapshot_sequence = UINT64_MAX);

    // General typed object API. The server owns the object; the SDK exchanges portable values.
    TypedMutationResult create_value(std::string label, Value value, std::uint64_t transaction_id = 0);

    // Pass an application struct/class through its Codec<T> specialization.
    template <class T>
    TypedMutationResult create_object(std::string label, const T& object, std::uint64_t transaction_id = 0) {
        return create_value(std::move(label), to_value(object), transaction_id);
    }
    template <class T>
    std::optional<T> decode_object(std::uint64_t handle, TypedObjectView* metadata = nullptr) {
        const auto result = read_value(handle);
        if (result.status != wire::Status::Ok) return std::nullopt;
        if (metadata) *metadata = result.object;
        return from_value<T>(result.object.value);
    }

    CustomMethodResult invoke_custom_method(std::uint64_t handle, std::uint64_t expected_revision,
                                             std::string method_name, const Value& arguments = Value::array({}),
                                             std::uint64_t transaction_id = 0);
    std::vector<CustomMethodInfo> list_custom_methods(std::string schema = {});
    CustomSchemaDescriptor describe_custom_schema(std::string schema);
    TypedMutationResult migrate_custom_object(std::uint64_t handle, std::uint64_t expected_revision,
                                              std::string target_schema, std::uint64_t transaction_id = 0);
    TypedMutationResult construct_custom_object(std::string label, std::string schema,
                                                std::string constructor_id, const Value& arguments,
                                                std::uint64_t transaction_id = 0);
    CustomMethodResult invoke_custom_method_v2(std::uint64_t handle, std::uint64_t expected_revision,
                                               std::string method_id, const Value& arguments,
                                               std::uint64_t transaction_id = 0);
    Value invoke_custom_static(std::string schema, std::string method_id, const Value& arguments);
    TypedReadResult read_value(std::uint64_t handle);
    TypedMutationResult mutate_value(std::uint64_t handle, std::uint64_t expected_revision,
                                     const ValuePath& path, PathMutation operation,
                                     const Value* replacement = nullptr, std::uint64_t transaction_id = 0);
    TypedMutationResult destroy_value(std::uint64_t handle, std::uint64_t expected_revision,
                                      std::uint64_t transaction_id = 0);
    TypedChangesResult read_typed_changes(std::uint64_t after_sequence, std::uint32_t limit = 256);
    TypedSnapshotResult read_typed_snapshot(std::uint32_t cursor = 0, std::uint32_t limit = 250,
                                            std::uint64_t snapshot_sequence = UINT64_MAX);
    bool compact_typed_store();

private:
    struct Reply {
        wire::Status status{wire::Status::Internal};
        std::vector<std::uint8_t> payload;
    };

    Reply request(wire::Kind kind, const wire::Writer& payload);
    std::uint64_t next_request_id() noexcept;
    std::uint64_t next_transaction_id() noexcept;

    std::string host_;
    std::uint16_t port_{};
    std::string bearer_token_;
    unsigned timeout_ms_{};
    std::atomic<std::uint64_t> request_counter_{};
    std::atomic<std::uint64_t> transaction_counter_{};
#ifdef _WIN32
    bool winsock_initialized_{};
#endif
 };

// A typed remote proxy: it holds a local decoded snapshot while every commit is
// performed by the authoritative CRISP server. `invoke()` consumes the exact committed projection returned with the method receipt.
template <class T>
class RemoteObject {
public:
    static std::optional<RemoteObject<T>> open(CrispClient& client, std::uint64_t handle) {
        auto read = client.read_value(handle);
        if (read.status != wire::Status::Ok) return std::nullopt;
        auto value = from_value<T>(read.object.value);
        return RemoteObject<T>(client, std::move(read.object), std::move(value));
    }

    std::uint64_t handle() const noexcept { return metadata_.handle; }
    std::uint64_t revision() const noexcept { return metadata_.revision; }
    const std::string& label() const noexcept { return metadata_.label; }
    const T& get() const noexcept { return value_; }

    TypedMutationResult invoke(std::string method_name, const Value& arguments = Value::array({}),
                               std::uint64_t transaction_id = 0) {
        auto result = client_->invoke_custom_method(metadata_.handle, metadata_.revision,
            std::move(method_name), arguments, transaction_id);
        if (result.mutation.status == wire::Status::Ok && result.object) {
            auto decoded = from_value<T>(result.object->value);
            metadata_ = std::move(*result.object);
            value_ = std::move(decoded);
        }
        return result.mutation;
    }

    // Invoke a stable method id and decode its independent return value as R.
    // The local snapshot is refreshed from the exact projection returned with the commit.
    template <class R, class... Args>
    std::optional<R> call(std::string method_id, const Args&... arguments) {
        auto result = client_->invoke_custom_method_v2(metadata_.handle, metadata_.revision,
            std::move(method_id), Value::array({to_value(arguments)...}));
        if (result.mutation.status != wire::Status::Ok) return std::nullopt;
        if (result.object) {
            auto decoded = from_value<T>(result.object->value);
            metadata_ = std::move(*result.object);
            value_ = std::move(decoded);
        }
        if (!result.result) return std::nullopt;
        return from_value<R>(*result.result);
    }

    template <class... Args>
    TypedMutationResult invoke_v2(std::string method_id, const Args&... arguments) {
        auto result = client_->invoke_custom_method_v2(metadata_.handle, metadata_.revision,
            std::move(method_id), Value::array({to_value(arguments)...}));
        if (result.mutation.status == wire::Status::Ok && result.object) {
            auto decoded = from_value<T>(result.object->value);
            metadata_ = std::move(*result.object);
            value_ = std::move(decoded);
        }
        return result.mutation;
    }

    bool refresh() {
        auto read = client_->read_value(metadata_.handle);
        if (read.status != wire::Status::Ok) return false;
        auto decoded = from_value<T>(read.object.value);
        metadata_ = std::move(read.object);
        value_ = std::move(decoded);
        return true;
    }

    TypedMutationResult set(const ValuePath& path, const Value& replacement,
                            std::uint64_t transaction_id = 0) {
        const auto result = client_->mutate_value(metadata_.handle, metadata_.revision,
            path, PathMutation::Set, &replacement, transaction_id);
        if (result.status == wire::Status::Ok) (void)refresh();
        return result;
    }

private:
    RemoteObject(CrispClient& client, TypedObjectView metadata, T value)
        : client_(&client), metadata_(std::move(metadata)), value_(std::move(value)) {}
    CrispClient* client_{};
    TypedObjectView metadata_;
    T value_;
};

} // namespace crisp
