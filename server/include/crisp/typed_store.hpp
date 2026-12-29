#pragma once

#include "crisp/value.hpp"

#include <cstdint>
#include <deque>
#include <filesystem>
#include <functional>
#include <mutex>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

namespace crisp {

struct TypedObjectView {
    std::uint64_t handle{};
    std::uint64_t revision{};
    std::string label;
    Value value;
};
struct TypedMutationResult {
    wire::Status status{wire::Status::Internal};
    std::uint64_t handle{};
    std::uint64_t sequence{};
    bool duplicate{};
    // Populated by custom method commits so the response carries the exact
    // projection committed under the same store lock.
    std::optional<TypedObjectView> object;
    std::optional<Value> method_result;
};
struct TypedReadResult {
    wire::Status status{wire::Status::Internal};
    TypedObjectView object;
};
struct TypedChange {
    std::uint64_t sequence{};
    std::uint64_t handle{};
    std::uint8_t operation{}; // 1=create, 2=update, 3=destroy
};
struct TypedChangesResult {
    wire::Status status{wire::Status::Ok};
    std::uint64_t latest_sequence{};
    std::uint64_t oldest_sequence{};
    // Safe cursor for the next page. If the page is full, this is the last
    // returned event; otherwise it advances to the current global sequence.
    std::uint64_t next_sequence{};
    std::vector<TypedChange> changes;
};
struct TypedSnapshotResult {
    wire::Status status{wire::Status::Ok};
    std::uint64_t snapshot_sequence{};
    std::uint32_t next_cursor{0xFFFFFFFFu};
    std::vector<TypedObjectView> objects;
};

class TypedVault {
public:
    explicit TypedVault(std::size_t capacity = 100000, std::size_t change_capacity = 65536,
                        std::size_t transaction_capacity = 100000,
                        std::filesystem::path journal_path = {},
                        std::size_t max_total_bytes = 512ull * 1024ull * 1024ull,
                        std::size_t max_tenant_bytes = 128ull * 1024ull * 1024ull);

    TypedMutationResult create(const std::string& tenant, std::string label,
                               Value value, std::uint64_t transaction_id);
    TypedReadResult read(const std::string& tenant, std::uint64_t handle) const;
    TypedMutationResult mutate(const std::string& tenant, std::uint64_t handle,
                               std::uint64_t expected_revision, std::uint64_t transaction_id,
                               const ValuePath& path, PathMutation operation,
                               const Value* replacement);
    TypedMutationResult invoke_method(const std::string& tenant, std::uint64_t handle,
                                      std::uint64_t expected_revision, std::uint64_t transaction_id,
                                      const std::string& method_name, const Value& arguments,
                                      const std::function<CustomInvocation(const Value&, const Value&)>& method);
    TypedMutationResult destroy(const std::string& tenant, std::uint64_t handle,
                                std::uint64_t expected_revision, std::uint64_t transaction_id);
    TypedChangesResult read_changes(const std::string& tenant, std::uint64_t after_sequence,
                                    std::uint32_t limit) const;
    TypedSnapshotResult read_snapshot(const std::string& tenant, std::uint32_t cursor,
                                      std::uint32_t limit, std::uint64_t snapshot_sequence) const;
    std::uint64_t latest_sequence() const;
    std::size_t capacity() const noexcept { return capacity_; }
    bool compact();

    static bool valid_tenant_name(const std::string& tenant) noexcept;

private:
    struct Slot {
        std::uint32_t generation{1};
        bool alive{};
        std::uint64_t revision{};
        std::string tenant;
        std::string label;
        Value value;
        std::size_t accounted_bytes{};
    };
    struct CachedTransaction {
        std::string tenant;
        std::uint64_t id{};
        std::uint64_t fingerprint{};
        TypedMutationResult result;
    };
    struct ChangeRecord {
        TypedChange change;
        std::string tenant;
    };

    static constexpr std::uint32_t kGenerationMask = 0x00FFFFFFu;
    static constexpr std::size_t kMaxLabelBytes = 128;
    std::uint64_t make_handle(std::uint32_t slot, std::uint32_t generation) const noexcept;
    bool decode_handle(std::uint64_t handle, std::uint32_t& slot, std::uint32_t& generation) const noexcept;
    TypedObjectView view_of(std::uint32_t index, const Slot& slot) const;
    static std::string transaction_key(const std::string& tenant, std::uint64_t id);
    std::uint64_t fingerprint(const wire::Writer& request) const noexcept;
    std::optional<TypedMutationResult> find_transaction(const std::string& tenant,
                                                         std::uint64_t id,
                                                         std::uint64_t fingerprint);
    void remember_transaction(const std::string& tenant, std::uint64_t id,
                              std::uint64_t fingerprint, const TypedMutationResult& result);
    std::string stage_transaction(const std::string& tenant, std::uint64_t id,
                                  std::uint64_t fingerprint, const TypedMutationResult& result);
    void rollback_staged_transaction(const std::string& key) noexcept;
    void trim_transactions() noexcept;
    void append_change(const std::string& tenant, std::uint64_t handle, std::uint8_t operation);
    bool append_journal(std::uint8_t operation, const std::string& tenant,
                        std::uint64_t transaction_id, std::uint64_t fingerprint,
                        std::uint64_t sequence, std::uint64_t handle,
                        const std::string& label, const Value* value,
                        const Value* method_result = nullptr);
    void load_checkpoint();
    void recover_journal();
    bool write_checkpoint_locked();

    const std::size_t capacity_;
    const std::size_t change_capacity_;
    const std::size_t transaction_capacity_;
    const std::size_t max_total_bytes_;
    const std::size_t max_tenant_bytes_;
    mutable std::mutex mutex_;
    std::vector<Slot> slots_;
    std::vector<std::uint32_t> free_slots_;
    std::deque<ChangeRecord> changes_;
    std::unordered_map<std::string, CachedTransaction> transactions_;
    std::deque<std::string> transaction_order_;
    std::uint64_t sequence_{};
    std::size_t used_bytes_{};
    std::unordered_map<std::string, std::size_t> tenant_usage_;
    std::filesystem::path journal_path_;
    std::filesystem::path checkpoint_path_;
    bool journal_failed_{};
};

} // namespace crisp
