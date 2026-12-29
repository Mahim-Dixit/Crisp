#pragma once

#include "crisp/protocol.hpp"

#include <array>
#include <cstdint>
#include <deque>
#include <filesystem>
#include <mutex>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

namespace crisp {

struct ObjectView {
    std::uint64_t handle{};
    std::uint64_t change_stamp{};
    double value{};
    double minimum{};
    double maximum{};
    std::uint32_t flags{};
    std::array<std::uint64_t, 3> field_stamps{};
    std::string label;
};

struct Change {
    std::uint64_t sequence{};
    std::uint64_t handle{};
    std::uint16_t field{};
    std::uint8_t operation{}; // 1=create, 2=update, 3=destroy
};

struct MutationResult {
    wire::Status status{wire::Status::Internal};
    std::uint64_t handle{};
    std::uint64_t sequence{};
    bool duplicate{};
};

struct ReadResult {
    wire::Status status{wire::Status::Internal};
    ObjectView object;
};

struct ChangesResult {
    wire::Status status{wire::Status::Ok};
    std::uint64_t latest_sequence{};
    std::uint64_t oldest_sequence{};
    std::vector<Change> changes;
};

struct SnapshotResult {
    wire::Status status{wire::Status::Ok};
    std::uint64_t snapshot_sequence{};
    std::uint32_t next_cursor{0xFFFFFFFFu};
    std::vector<ObjectView> objects;
};

class ObjectVault {
public:
    explicit ObjectVault(std::size_t capacity = 100000, std::size_t change_capacity = 65536,
                         std::size_t transaction_capacity = 100000,
                         std::filesystem::path journal_path = {});

    MutationResult create_numeric(double value, double minimum, double maximum,
                                  std::string label, std::uint64_t transaction_id);
    MutationResult set_number(std::uint64_t handle, wire::Field field,
                              std::uint64_t expected_field_stamp, std::uint64_t transaction_id,
                              double value);
    ReadResult read(std::uint64_t handle) const;
    MutationResult destroy(std::uint64_t handle, std::uint64_t transaction_id);
    ChangesResult read_changes(std::uint64_t after_sequence, std::uint32_t limit) const;
    SnapshotResult read_snapshot(std::uint32_t cursor, std::uint32_t limit,
                                 std::uint64_t snapshot_sequence) const;

    std::uint64_t latest_sequence() const;
    std::size_t capacity() const noexcept { return capacity_; }

private:
    struct Slot {
        std::uint32_t generation{1};
        bool alive{};
        std::uint64_t change_stamp{};
        double value{};
        double minimum{};
        double maximum{};
        std::uint32_t flags{};
        std::array<std::uint64_t, 3> field_stamps{};
        std::string label;
    };
    struct CachedTransaction {
        std::uint64_t fingerprint{};
        MutationResult result;
    };

    static constexpr std::uint32_t kGenerationMask = 0x00FFFFFFu;
    static constexpr std::size_t kMaxLabelBytes = 128;
    std::uint64_t make_handle(std::uint32_t slot, std::uint32_t generation) const noexcept;
    bool decode_handle(std::uint64_t handle, std::uint32_t& slot, std::uint32_t& generation) const noexcept;
    ObjectView view_of(std::uint32_t index, const Slot& slot) const;
    std::optional<MutationResult> find_transaction(std::uint64_t id, std::uint64_t fingerprint);
    void remember_transaction(std::uint64_t id, std::uint64_t fingerprint, const MutationResult& result);
    void append_change(std::uint64_t handle, std::uint16_t field, std::uint8_t operation);
    static std::uint64_t fingerprint(std::uint64_t a, std::uint64_t b,
                                     std::uint64_t c, std::uint64_t d) noexcept;
    bool append_journal(std::uint8_t operation, std::uint64_t tx_id, std::uint64_t fp,
                        std::uint64_t sequence, std::uint64_t handle,
                        wire::Field field = wire::Field::Value, double value = 0.0,
                        const Slot* create_slot = nullptr);
    void recover_journal();

    const std::size_t capacity_;
    const std::size_t change_capacity_;
    const std::size_t transaction_capacity_;
    mutable std::mutex mutex_;
    std::vector<Slot> slots_;
    std::vector<std::uint32_t> free_slots_;
    std::deque<Change> changes_;
    std::unordered_map<std::uint64_t, CachedTransaction> transactions_;
    std::deque<std::uint64_t> transaction_order_;
    std::uint64_t sequence_{};
    std::filesystem::path journal_path_;
};

} // namespace crisp
