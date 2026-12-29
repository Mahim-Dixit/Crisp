#include "crisp/store.hpp"

#include <bit>
#include <cmath>
#include <limits>
#include <fstream>
#include <filesystem>
#include <array>
#include <system_error>
#ifdef _WIN32
  #define WIN32_LEAN_AND_MEAN
  #include <windows.h>
#else
  #include <cerrno>
  #include <fcntl.h>
  #include <sys/stat.h>
  #include <unistd.h>
#endif

namespace crisp {

ObjectVault::ObjectVault(std::size_t capacity, std::size_t change_capacity, std::size_t transaction_capacity,
                         std::filesystem::path journal_path)
    : capacity_(capacity), change_capacity_(change_capacity), transaction_capacity_(transaction_capacity),
      journal_path_(std::move(journal_path)) {
    if (capacity_ == 0 || capacity_ > std::numeric_limits<std::uint32_t>::max())
        throw std::invalid_argument("object capacity must be in [1, UINT32_MAX]");
    if (change_capacity_ == 0 || transaction_capacity_ == 0)
        throw std::invalid_argument("history capacities must be non-zero");
    slots_.reserve(capacity_);
    if (!journal_path_.empty()) recover_journal();
}

std::uint64_t ObjectVault::make_handle(std::uint32_t slot, std::uint32_t generation) const noexcept {
    // CRISP handle: [type:8][generation:24][slot:32]. Type 1 = numeric object.
    return (1ull << 56u) | (static_cast<std::uint64_t>(generation & kGenerationMask) << 32u) | slot;
}

bool ObjectVault::decode_handle(std::uint64_t handle, std::uint32_t& slot, std::uint32_t& generation) const noexcept {
    if ((handle >> 56u) != 1ull) return false;
    slot = static_cast<std::uint32_t>(handle & 0xFFFFFFFFull);
    generation = static_cast<std::uint32_t>((handle >> 32u) & kGenerationMask);
    return generation != 0;
}

ObjectView ObjectVault::view_of(std::uint32_t index, const Slot& s) const {
    return ObjectView{make_handle(index, s.generation), s.change_stamp, s.value, s.minimum,
                      s.maximum, s.flags, s.field_stamps, s.label};
}

std::uint64_t ObjectVault::fingerprint(std::uint64_t a, std::uint64_t b,
                                       std::uint64_t c, std::uint64_t d) noexcept {
    // Non-cryptographic request identity fingerprint; never used as an authenticator.
    std::uint64_t h = 14695981039346656037ull;
    const std::uint64_t vals[] = {a, b, c, d};
    for (auto v : vals) {
        for (unsigned i = 0; i < 8; ++i) {
            h ^= static_cast<std::uint8_t>((v >> (i * 8u)) & 0xFFu);
            h *= 1099511628211ull;
        }
    }
    return h;
}

std::optional<MutationResult> ObjectVault::find_transaction(std::uint64_t id, std::uint64_t fp) {
    if (id == 0) return std::nullopt;
    const auto it = transactions_.find(id);
    if (it == transactions_.end()) return std::nullopt;
    auto result = it->second.result;
    if (it->second.fingerprint != fp) {
        result.status = wire::Status::TransactionReuse;
        result.duplicate = true;
        return result;
    }
    result.duplicate = true;
    return result;
}

void ObjectVault::remember_transaction(std::uint64_t id, std::uint64_t fp, const MutationResult& result) {
    if (id == 0 || transaction_capacity_ == 0) return;
    if (transactions_.contains(id)) return;
    transactions_.emplace(id, CachedTransaction{fp, result});
    transaction_order_.push_back(id);
    while (transaction_order_.size() > transaction_capacity_) {
        transactions_.erase(transaction_order_.front());
        transaction_order_.pop_front();
    }
}

void ObjectVault::append_change(std::uint64_t handle, std::uint16_t field, std::uint8_t operation) {
    changes_.push_back(Change{++sequence_, handle, field, operation});
    while (changes_.size() > change_capacity_) changes_.pop_front();
}

namespace {
void put_u32(std::uint8_t* p, std::uint32_t v) {
    for (unsigned i = 0; i < 4; ++i) p[i] = static_cast<std::uint8_t>((v >> (i * 8u)) & 0xffu);
}
std::uint32_t get_u32(const std::uint8_t* p) {
    return static_cast<std::uint32_t>(p[0]) | (static_cast<std::uint32_t>(p[1]) << 8u) |
           (static_cast<std::uint32_t>(p[2]) << 16u) | (static_cast<std::uint32_t>(p[3]) << 24u);
}
}

bool ObjectVault::append_journal(std::uint8_t operation, std::uint64_t tx_id, std::uint64_t fp,
                                 std::uint64_t sequence, std::uint64_t handle,
                                 wire::Field field, double value, const Slot* create_slot) {
    if (journal_path_.empty()) return true;
    try {
        wire::Writer payload;
        payload.u64(tx_id); payload.u64(fp); payload.u64(sequence); payload.u64(handle);
        if (operation == 1) {
            if (!create_slot) return false;
            payload.f64(create_slot->value); payload.f64(create_slot->minimum); payload.f64(create_slot->maximum);
            payload.u32(create_slot->flags);
            for (const auto stamp : create_slot->field_stamps) payload.u64(stamp);
            payload.string16(create_slot->label);
        } else if (operation == 2) {
            payload.u16(static_cast<std::uint16_t>(field)); payload.f64(value);
        }
        const auto& p = payload.data();
        std::vector<std::uint8_t> record(16 + p.size());
        record[0] = 'C'; record[1] = 'R'; record[2] = 'W'; record[3] = 'L';
        record[4] = 1; record[5] = operation; record[6] = 0; record[7] = 0;
        put_u32(record.data() + 8, static_cast<std::uint32_t>(p.size()));
        put_u32(record.data() + 12, wire::crc32(p));
        std::copy(p.begin(), p.end(), record.begin() + 16);
        const auto parent = journal_path_.parent_path();
        if (!parent.empty()) std::filesystem::create_directories(parent);
#ifdef _WIN32
        HANDLE file = CreateFileW(journal_path_.wstring().c_str(), FILE_APPEND_DATA,
                                   FILE_SHARE_READ, nullptr, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (file == INVALID_HANDLE_VALUE) return false;
        std::size_t offset = 0;
        bool ok = true;
        while (offset < record.size()) {
            DWORD written = 0;
            const DWORD amount = static_cast<DWORD>(std::min<std::size_t>(record.size() - offset, 1u << 20u));
            if (!WriteFile(file, record.data() + offset, amount, &written, nullptr) || written == 0) { ok = false; break; }
            offset += written;
        }
        if (ok && !FlushFileBuffers(file)) ok = false;
        CloseHandle(file);
        return ok;
#else
        const int fd = ::open(journal_path_.c_str(), O_WRONLY | O_CREAT | O_APPEND | O_CLOEXEC, 0600);
        if (fd < 0) return false;
        std::size_t offset = 0;
        bool ok = true;
        while (offset < record.size()) {
            const auto written = ::write(fd, record.data() + offset, record.size() - offset);
            if (written < 0 && errno == EINTR) continue;
            if (written <= 0) { ok = false; break; }
            offset += static_cast<std::size_t>(written);
        }
        if (ok && ::fsync(fd) != 0) ok = false;
        ::close(fd);
        return ok;
#endif
    } catch (const std::exception&) {
        return false;
    }
}

void ObjectVault::recover_journal() {
    if (!std::filesystem::exists(journal_path_)) return;
    std::ifstream input(journal_path_, std::ios::binary);
    if (!input) throw std::runtime_error("cannot open CRISP journal");
    std::uintmax_t valid_bytes = 0;
    for (;;) {
        std::array<std::uint8_t, 16> header{};
        input.read(reinterpret_cast<char*>(header.data()), static_cast<std::streamsize>(header.size()));
        const auto got = input.gcount();
        if (got == 0) break;
        if (got != static_cast<std::streamsize>(header.size())) break; // torn final header
        if (header[0] != 'C' || header[1] != 'R' || header[2] != 'W' || header[3] != 'L' ||
            header[4] != 1 || header[6] != 0 || header[7] != 0)
            throw std::runtime_error("CRISP journal contains an invalid record header");
        const auto operation = header[5];
        if (operation < 1 || operation > 3) throw std::runtime_error("CRISP journal contains an unknown operation");
        const auto length = get_u32(header.data() + 8);
        if (length > 4096) throw std::runtime_error("CRISP journal record exceeds safety limit");
        std::vector<std::uint8_t> payload(length);
        input.read(reinterpret_cast<char*>(payload.data()), static_cast<std::streamsize>(length));
        if (input.gcount() != static_cast<std::streamsize>(length)) break; // torn final payload
        if (wire::crc32(payload) != get_u32(header.data() + 12))
            throw std::runtime_error("CRISP journal checksum failure; refusing unsafe recovery");
        wire::Reader r(payload);
        const auto tx_id = r.u64();
        const auto fp = r.u64();
        const auto seq = r.u64();
        const auto handle = r.u64();
        std::uint32_t index{}, generation{};
        if (!decode_handle(handle, index, generation)) throw std::runtime_error("CRISP journal contains invalid handle");
        if (seq != sequence_ + 1) throw std::runtime_error("CRISP journal sequence discontinuity");
        MutationResult result{wire::Status::Ok, handle, seq, false};
        if (operation == 1) {
            if (index >= capacity_) throw std::runtime_error("CRISP journal exceeds configured object capacity");
            if (slots_.size() <= index) slots_.resize(static_cast<std::size_t>(index) + 1);
            auto& s = slots_[index];
            if (s.alive) throw std::runtime_error("CRISP journal creates an already-live slot");
            s.generation = generation;
            s.alive = true;
            s.value = r.f64(); s.minimum = r.f64(); s.maximum = r.f64(); s.flags = r.u32();
            for (auto& stamp : s.field_stamps) stamp = r.u64();
            s.label = r.string16(kMaxLabelBytes);
            if (!std::isfinite(s.value) || !std::isfinite(s.minimum) || !std::isfinite(s.maximum) ||
                s.minimum > s.maximum || s.value < s.minimum || s.value > s.maximum)
                throw std::runtime_error("CRISP journal contains invalid numeric state");
            s.change_stamp = seq;
            append_change(handle, 0, 1);
        } else if (operation == 2) {
            const auto field = static_cast<wire::Field>(r.u16());
            const auto value = r.f64();
            if (index >= slots_.size() || !slots_[index].alive || slots_[index].generation != generation ||
                !std::isfinite(value)) throw std::runtime_error("CRISP journal update references an invalid object");
            auto& s = slots_[index];
            if (field == wire::Field::Value) s.value = value;
            else if (field == wire::Field::Minimum) s.minimum = value;
            else if (field == wire::Field::Maximum) s.maximum = value;
            else throw std::runtime_error("CRISP journal contains an invalid field");
            if (s.minimum > s.maximum || s.value < s.minimum || s.value > s.maximum)
                throw std::runtime_error("CRISP journal update violates numeric bounds");
            s.change_stamp = seq;
            s.field_stamps[static_cast<std::size_t>(static_cast<std::uint16_t>(field) - 1)] = seq;
            append_change(handle, static_cast<std::uint16_t>(field), 2);
        } else {
            if (index >= slots_.size() || !slots_[index].alive || slots_[index].generation != generation)
                throw std::runtime_error("CRISP journal destroy references an invalid object");
            auto& s = slots_[index];
            s.alive = false; s.label.clear();
            if (s.generation < kGenerationMask) ++s.generation;
            append_change(handle, 0, 3);
        }
        if (!r.empty()) throw std::runtime_error("CRISP journal record contains trailing data");
        remember_transaction(tx_id, fp, result);
        valid_bytes += header.size() + payload.size();
    }
    input.close();
    const auto actual_size = std::filesystem::file_size(journal_path_);
    if (valid_bytes < actual_size) std::filesystem::resize_file(journal_path_, valid_bytes);
    free_slots_.clear();
    for (std::uint32_t i = 0; i < slots_.size(); ++i) {
        if (!slots_[i].alive && slots_[i].generation < kGenerationMask) free_slots_.push_back(i);
    }
}

MutationResult ObjectVault::create_numeric(double value, double minimum, double maximum,
                                           std::string label, std::uint64_t transaction_id) {
    std::uint64_t label_hash = 14695981039346656037ull;
    for (const unsigned char ch : label) { label_hash ^= ch; label_hash *= 1099511628211ull; }
    const auto fp = fingerprint(std::bit_cast<std::uint64_t>(value), std::bit_cast<std::uint64_t>(minimum),
                                std::bit_cast<std::uint64_t>(maximum), label_hash);
    std::lock_guard lock(mutex_);
    if (const auto cached = find_transaction(transaction_id, fp)) return *cached;
    MutationResult result;
    if (transaction_id == 0 || !std::isfinite(value) || !std::isfinite(minimum) || !std::isfinite(maximum) ||
        minimum > maximum || value < minimum || value > maximum || label.size() > kMaxLabelBytes ||
        label.find('\0') != std::string::npos) {
        result.status = wire::Status::Invalid;
        remember_transaction(transaction_id, fp, result);
        return result;
    }
    std::uint32_t index{};
    const bool reuse_slot = !free_slots_.empty();
    if (reuse_slot) index = free_slots_.back();
    else {
        if (slots_.size() >= capacity_) {
            result.status = wire::Status::Capacity;
            remember_transaction(transaction_id, fp, result);
            return result;
        }
        index = static_cast<std::uint32_t>(slots_.size());
    }
    Slot candidate;
    if (reuse_slot) candidate.generation = slots_[index].generation;
    candidate.alive = true;
    candidate.value = value; candidate.minimum = minimum; candidate.maximum = maximum;
    candidate.label = label; candidate.flags = 0;
    candidate.change_stamp = sequence_ + 1;
    candidate.field_stamps.fill(candidate.change_stamp);
    const auto candidate_handle = make_handle(index, candidate.generation);
    if (!append_journal(1, transaction_id, fp, sequence_ + 1, candidate_handle,
                        wire::Field::Value, 0.0, &candidate)) {
        result.status = wire::Status::Internal;
        return result;
    }
    if (reuse_slot) free_slots_.pop_back(); else slots_.emplace_back();
    auto& s = slots_[index];
    s = std::move(candidate);
    result.status = wire::Status::Ok;
    result.handle = candidate_handle;
    append_change(result.handle, 0, 1);
    result.sequence = sequence_;
    remember_transaction(transaction_id, fp, result);
    return result;
}

MutationResult ObjectVault::set_number(std::uint64_t handle, wire::Field field,
                                       std::uint64_t expected_field_stamp, std::uint64_t transaction_id,
                                       double value) {
    const auto field_id = static_cast<std::uint16_t>(field);
    const auto fp = fingerprint(handle, field_id, expected_field_stamp, std::bit_cast<std::uint64_t>(value));
    std::lock_guard lock(mutex_);
    if (const auto cached = find_transaction(transaction_id, fp)) return *cached;
    MutationResult result;
    if (transaction_id == 0) { result.status = wire::Status::Invalid; return result; }
    std::uint32_t index{}, generation{};
    if (!decode_handle(handle, index, generation) || index >= slots_.size()) {
        result.status = wire::Status::NotFound;
        remember_transaction(transaction_id, fp, result);
        return result;
    }
    auto& s = slots_[index];
    if (!s.alive || s.generation != generation) {
        result.status = wire::Status::NotFound;
        remember_transaction(transaction_id, fp, result);
        return result;
    }
    if (!std::isfinite(value) || field_id < 1 || field_id > 3) {
        result.status = wire::Status::Invalid;
        remember_transaction(transaction_id, fp, result);
        return result;
    }
    const auto field_index = static_cast<std::size_t>(field_id - 1);
    if (s.field_stamps[field_index] != expected_field_stamp) {
        result.status = wire::Status::Conflict;
        result.handle = handle;
        result.sequence = sequence_;
        remember_transaction(transaction_id, fp, result);
        return result;
    }
    double next_value = s.value, next_min = s.minimum, next_max = s.maximum;
    if (field == wire::Field::Value) next_value = value;
    else if (field == wire::Field::Minimum) next_min = value;
    else if (field == wire::Field::Maximum) next_max = value;
    if (next_min > next_max || next_value < next_min || next_value > next_max) {
        result.status = wire::Status::Invalid;
        remember_transaction(transaction_id, fp, result);
        return result;
    }
    if (!append_journal(2, transaction_id, fp, sequence_ + 1, handle, field, value)) {
        result.status = wire::Status::Internal;
        return result;
    }
    s.value = next_value;
    s.minimum = next_min;
    s.maximum = next_max;
    s.change_stamp = sequence_ + 1;
    s.field_stamps[field_index] = s.change_stamp;
    append_change(handle, field_id, 2);
    result.status = wire::Status::Ok;
    result.handle = handle;
    result.sequence = sequence_;
    remember_transaction(transaction_id, fp, result);
    return result;
}

ReadResult ObjectVault::read(std::uint64_t handle) const {
    std::lock_guard lock(mutex_);
    std::uint32_t index{}, generation{};
    if (!decode_handle(handle, index, generation) || index >= slots_.size()) return {wire::Status::NotFound, {}};
    const auto& s = slots_[index];
    if (!s.alive || s.generation != generation) return {wire::Status::NotFound, {}};
    return {wire::Status::Ok, view_of(index, s)};
}

MutationResult ObjectVault::destroy(std::uint64_t handle, std::uint64_t transaction_id) {
    const auto fp = fingerprint(handle, 0xD357u, 0, 0);
    std::lock_guard lock(mutex_);
    if (const auto cached = find_transaction(transaction_id, fp)) return *cached;
    MutationResult result;
    if (transaction_id == 0) { result.status = wire::Status::Invalid; return result; }
    std::uint32_t index{}, generation{};
    if (!decode_handle(handle, index, generation) || index >= slots_.size()) {
        result.status = wire::Status::NotFound;
        remember_transaction(transaction_id, fp, result);
        return result;
    }
    auto& s = slots_[index];
    if (!s.alive || s.generation != generation) {
        result.status = wire::Status::NotFound;
        remember_transaction(transaction_id, fp, result);
        return result;
    }
    if (!append_journal(3, transaction_id, fp, sequence_ + 1, handle)) {
        result.status = wire::Status::Internal;
        return result;
    }
    s.alive = false;
    s.label.clear();
    if (s.generation < kGenerationMask) {
        ++s.generation;
        free_slots_.push_back(index);
    } // A slot at generation exhaustion is retired, preventing stale-handle aliasing.
    append_change(handle, 0, 3);
    result.status = wire::Status::Ok;
    result.handle = handle;
    result.sequence = sequence_;
    remember_transaction(transaction_id, fp, result);
    return result;
}

ChangesResult ObjectVault::read_changes(std::uint64_t after_sequence, std::uint32_t limit) const {
    std::lock_guard lock(mutex_);
    ChangesResult out;
    out.latest_sequence = sequence_;
    out.oldest_sequence = changes_.empty() ? sequence_ + 1 : changes_.front().sequence;
    if (limit == 0 || limit > 4096 || after_sequence > sequence_) {
        out.status = wire::Status::Invalid;
        return out;
    }
    if (!changes_.empty() && after_sequence + 1 < changes_.front().sequence) {
        out.status = wire::Status::ResyncRequired;
        return out;
    }
    for (const auto& item : changes_) {
        if (item.sequence > after_sequence) {
            out.changes.push_back(item);
            if (out.changes.size() >= limit) break;
        }
    }
    return out;
}

SnapshotResult ObjectVault::read_snapshot(std::uint32_t cursor, std::uint32_t limit,
                                          std::uint64_t snapshot_sequence) const {
    std::lock_guard lock(mutex_);
    SnapshotResult out;
    if (limit == 0 || limit > 1000 || cursor > slots_.size()) {
        out.status = wire::Status::Invalid;
        return out;
    }
    out.snapshot_sequence = snapshot_sequence == std::numeric_limits<std::uint64_t>::max() ? sequence_ : snapshot_sequence;
    std::uint32_t i = cursor;
    for (; i < slots_.size() && out.objects.size() < limit; ++i) {
        if (slots_[i].alive) out.objects.push_back(view_of(i, slots_[i]));
    }
    bool more = false;
    for (std::uint32_t j = i; j < slots_.size(); ++j) {
        if (slots_[j].alive) { more = true; break; }
    }
    out.next_cursor = more ? i : 0xFFFFFFFFu;
    return out;
}

std::uint64_t ObjectVault::latest_sequence() const {
    std::lock_guard lock(mutex_);
    return sequence_;
}
} // namespace crisp
