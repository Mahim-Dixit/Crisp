#include "crisp/typed_store.hpp"

#include <algorithm>
#include <array>
#include <fstream>
#include <limits>
#include <system_error>
#ifdef _WIN32
  #ifndef WIN32_LEAN_AND_MEAN
    #define WIN32_LEAN_AND_MEAN
  #endif
  #ifndef NOMINMAX
    #define NOMINMAX
  #endif
  #include <windows.h>
#else
  #include <cerrno>
  #include <fcntl.h>
  #include <sys/stat.h>
  #include <unistd.h>
#endif

namespace crisp {
namespace {
void put_u32(std::uint8_t* p, std::uint32_t v) {
    for (unsigned i = 0; i < 4; ++i) p[i] = static_cast<std::uint8_t>((v >> (i * 8u)) & 0xffu);
}
std::uint32_t get_u32(const std::uint8_t* p) {
    return static_cast<std::uint32_t>(p[0]) | (static_cast<std::uint32_t>(p[1]) << 8u) |
           (static_cast<std::uint32_t>(p[2]) << 16u) | (static_cast<std::uint32_t>(p[3]) << 24u);
}
void put_u64(std::uint8_t* p, std::uint64_t v) {
    for (unsigned i = 0; i < 8; ++i) p[i] = static_cast<std::uint8_t>((v >> (i * 8u)) & 0xffu);
}
std::uint64_t get_u64(const std::uint8_t* p) {
    std::uint64_t v = 0;
    for (unsigned i = 0; i < 8; ++i) v |= static_cast<std::uint64_t>(p[i]) << (i * 8u);
    return v;
}
bool durable_write_file(const std::filesystem::path& path, const std::vector<std::uint8_t>& bytes, bool append) {
#ifdef _WIN32
    const DWORD disposition = append ? OPEN_ALWAYS : CREATE_ALWAYS;
    HANDLE file = CreateFileW(path.wstring().c_str(), append ? FILE_APPEND_DATA : GENERIC_WRITE,
                              FILE_SHARE_READ, nullptr, disposition, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) return false;
    std::size_t offset = 0; bool ok = true;
    while (offset < bytes.size()) {
        DWORD written = 0;
        const DWORD amount = static_cast<DWORD>(std::min<std::size_t>(bytes.size() - offset, 1u << 20u));
        if (!WriteFile(file, bytes.data() + offset, amount, &written, nullptr) || written == 0) { ok = false; break; }
        offset += written;
    }
    if (ok && !FlushFileBuffers(file)) ok = false;
    CloseHandle(file); return ok;
#else
    const int flags = O_WRONLY | O_CREAT | O_CLOEXEC | (append ? O_APPEND : O_TRUNC);
    const int fd = ::open(path.c_str(), flags, 0600);
    if (fd < 0) return false;
    std::size_t offset = 0; bool ok = true;
    while (offset < bytes.size()) {
        const auto written = ::write(fd, bytes.data() + offset, bytes.size() - offset);
        if (written < 0 && errno == EINTR) continue;
        if (written <= 0) { ok = false; break; }
        offset += static_cast<std::size_t>(written);
    }
    if (ok && ::fsync(fd) != 0) ok = false;
    ::close(fd); return ok;
#endif
}
bool truncate_file_durable(const std::filesystem::path& path, std::uintmax_t size) {
#ifdef _WIN32
    HANDLE file = CreateFileW(path.wstring().c_str(), GENERIC_WRITE, FILE_SHARE_READ, nullptr,
                              OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) return false;
    LARGE_INTEGER position{}; position.QuadPart = static_cast<LONGLONG>(size);
    const bool ok = SetFilePointerEx(file, position, nullptr, FILE_BEGIN) &&
                    SetEndOfFile(file) && FlushFileBuffers(file);
    CloseHandle(file); return ok;
#else
    const int fd = ::open(path.c_str(), O_WRONLY | O_CLOEXEC);
    if (fd < 0) return false;
    bool ok = ::ftruncate(fd, static_cast<off_t>(size)) == 0;
    if (ok && ::fsync(fd) != 0) ok = false;
    ::close(fd); return ok;
#endif
}
#ifndef _WIN32
bool sync_directory(const std::filesystem::path& path) {
    const auto directory = path.empty() ? std::filesystem::path(".") : path;
    const int fd = ::open(directory.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (fd < 0) return false;
    const bool ok = ::fsync(fd) == 0;
    ::close(fd); return ok;
}
#endif

bool valid_utf8_text(const std::string& text) noexcept {
    const auto* p = reinterpret_cast<const unsigned char*>(text.data());
    std::size_t i = 0;
    while (i < text.size()) {
        const unsigned char c = p[i++];
        if (c <= 0x7Fu) continue;
        if (c >= 0xC2u && c <= 0xDFu) {
            if (i >= text.size() || (p[i++] & 0xC0u) != 0x80u) return false;
        } else if (c >= 0xE0u && c <= 0xEFu) {
            if (i + 1 >= text.size()) return false;
            const auto c1 = p[i++], c2 = p[i++];
            if ((c1 & 0xC0u) != 0x80u || (c2 & 0xC0u) != 0x80u ||
                (c == 0xE0u && c1 < 0xA0u) || (c == 0xEDu && c1 >= 0xA0u)) return false;
        } else if (c >= 0xF0u && c <= 0xF4u) {
            if (i + 2 >= text.size()) return false;
            const auto c1 = p[i++], c2 = p[i++], c3 = p[i++];
            if ((c1 & 0xC0u) != 0x80u || (c2 & 0xC0u) != 0x80u || (c3 & 0xC0u) != 0x80u ||
                (c == 0xF0u && c1 < 0x90u) || (c == 0xF4u && c1 >= 0x90u)) return false;
        } else return false;
    }
    return true;
}

std::uint64_t fnv1a(std::span<const std::uint8_t> bytes) noexcept {
    std::uint64_t h = 14695981039346656037ull;
    for (const auto b : bytes) { h ^= b; h *= 1099511628211ull; }
    return h;
}
bool projection_fits(const std::string& label, const Value& value) {
    wire::Writer w; w.u64(0); w.u64(0); w.string16(label); write_value(w, value);
    return w.data().size() <= wire::kMaxPayload - 18;
}
std::size_t accounted_bytes(const std::string& tenant, const std::string& label, const Value& value) {
    wire::Writer encoded; write_value(encoded, value);
    constexpr std::size_t metadata_overhead = 64;
    if (encoded.data().size() > std::numeric_limits<std::size_t>::max() - tenant.size() - label.size() - metadata_overhead)
        throw wire::DecodeError("typed object size overflow");
    return encoded.data().size() + tenant.size() + label.size() + metadata_overhead;
}
}

TypedVault::TypedVault(std::size_t capacity, std::size_t change_capacity,
                       std::size_t transaction_capacity, std::filesystem::path journal_path,
                       std::size_t max_total_bytes, std::size_t max_tenant_bytes)
    : capacity_(capacity), change_capacity_(change_capacity), transaction_capacity_(transaction_capacity),
      max_total_bytes_(max_total_bytes), max_tenant_bytes_(max_tenant_bytes), journal_path_(std::move(journal_path)) {
    if (capacity_ == 0 || capacity_ > std::numeric_limits<std::uint32_t>::max())
        throw std::invalid_argument("typed object capacity must be in [1, UINT32_MAX]");
    if (change_capacity_ == 0 || transaction_capacity_ == 0)
        throw std::invalid_argument("typed history capacities must be non-zero");
    if (max_total_bytes_ == 0 || max_tenant_bytes_ == 0 || max_tenant_bytes_ > max_total_bytes_)
        throw std::invalid_argument("typed store byte budgets must be non-zero and tenant budget cannot exceed total budget");
    if (!journal_path_.empty()) {
        checkpoint_path_ = journal_path_; checkpoint_path_ += ".snapshot";
        const auto parent = journal_path_.parent_path();
        if (!parent.empty()) std::filesystem::create_directories(parent);
        load_checkpoint();
        recover_journal();
    }
}

bool TypedVault::valid_tenant_name(const std::string& tenant) noexcept {
    if (tenant.empty() || tenant.size() > 64) return false;
    for (const unsigned char c : tenant) {
        const bool ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                        (c >= '0' && c <= '9') || c == '_' || c == '-' || c == '.';
        if (!ok) return false;
    }
    return true;
}
std::uint64_t TypedVault::make_handle(std::uint32_t slot, std::uint32_t generation) const noexcept {
    return (2ull << 56u) | (static_cast<std::uint64_t>(generation & kGenerationMask) << 32u) | slot;
}
bool TypedVault::decode_handle(std::uint64_t handle, std::uint32_t& slot, std::uint32_t& generation) const noexcept {
    if ((handle >> 56u) != 2ull) return false;
    slot = static_cast<std::uint32_t>(handle & 0xFFFFFFFFull);
    generation = static_cast<std::uint32_t>((handle >> 32u) & kGenerationMask);
    return generation != 0;
}
TypedObjectView TypedVault::view_of(std::uint32_t index, const Slot& slot) const {
    return TypedObjectView{make_handle(index, slot.generation), slot.revision, slot.label, slot.value};
}
std::string TypedVault::transaction_key(const std::string& tenant, std::uint64_t id) {
    return tenant + '\0' + std::to_string(id);
}
std::uint64_t TypedVault::fingerprint(const wire::Writer& request) const noexcept { return fnv1a(request.data()); }
std::optional<TypedMutationResult> TypedVault::find_transaction(const std::string& tenant,
                                                                 std::uint64_t id, std::uint64_t fp) {
    if (id == 0) return std::nullopt;
    const auto it = transactions_.find(transaction_key(tenant, id));
    if (it == transactions_.end()) return std::nullopt;
    auto result = it->second.result;
    if (it->second.fingerprint != fp) {
        result.status = wire::Status::TransactionReuse; result.duplicate = true;
        return result;
    }
    result.duplicate = true;
    return result;
}
void TypedVault::remember_transaction(const std::string& tenant, std::uint64_t id,
                                      std::uint64_t fp, const TypedMutationResult& result) {
    // Invalid tenant identifiers are rejected before caching; persisting them would
    // create checkpoint entries that cannot pass recovery validation.
    if (id == 0 || !valid_tenant_name(tenant)) return;
    const auto key = transaction_key(tenant, id);
    if (transactions_.contains(key)) return;
    transactions_.emplace(key, CachedTransaction{tenant, id, fp, result});
    transaction_order_.push_back(key);
    while (transaction_order_.size() > transaction_capacity_) {
        transactions_.erase(transaction_order_.front()); transaction_order_.pop_front();
    }
}
std::string TypedVault::stage_transaction(const std::string& tenant, std::uint64_t id,
                                          std::uint64_t fp, const TypedMutationResult& result) {
    if (id == 0) return {};
    const auto key = transaction_key(tenant, id);
    const auto [it, inserted] = transactions_.emplace(key, CachedTransaction{tenant, id, fp, result});
    (void)it;
    if (!inserted) throw std::logic_error("transaction already staged");
    try {
        transaction_order_.push_back(key);
    } catch (...) {
        transactions_.erase(key);
        throw;
    }
    return key;
}
void TypedVault::rollback_staged_transaction(const std::string& key) noexcept {
    if (key.empty()) return;
    if (!transaction_order_.empty() && transaction_order_.back() == key) transaction_order_.pop_back();
    transactions_.erase(key);
}
void TypedVault::trim_transactions() noexcept {
    while (transaction_order_.size() > transaction_capacity_) {
        transactions_.erase(transaction_order_.front());
        transaction_order_.pop_front();
    }
}

void TypedVault::append_change(const std::string& tenant, std::uint64_t handle, std::uint8_t operation) {
    changes_.push_back(ChangeRecord{TypedChange{++sequence_, handle, operation}, tenant});
    while (changes_.size() > change_capacity_) changes_.pop_front();
}

bool TypedVault::append_journal(std::uint8_t operation, const std::string& tenant,
                                std::uint64_t tx, std::uint64_t fp, std::uint64_t seq,
                                std::uint64_t handle, const std::string& label, const Value* value,
                                const Value* method_result) {
    if (journal_path_.empty()) return !journal_failed_;
    if (journal_failed_) return false;
    try {
        wire::Writer payload;
        payload.string16(tenant); payload.u64(tx); payload.u64(fp); payload.u64(seq); payload.u64(handle);
        if (operation != 3) { payload.string16(label); if (!value) return false; write_value(payload, *value); }
        payload.u8(method_result ? 1 : 0);
        if (method_result) write_value(payload, *method_result);
        const auto& p = payload.data();
        if (p.size() > 1024 * 1024 + 256) return false;
        std::vector<std::uint8_t> record(16 + p.size());
        record[0] = 'C'; record[1] = 'R'; record[2] = 'T'; record[3] = 'W';
        record[4] = 2; record[5] = operation; record[6] = 0; record[7] = 0;
        put_u32(record.data() + 8, static_cast<std::uint32_t>(p.size()));
        put_u32(record.data() + 12, wire::crc32(p));
        std::copy(p.begin(), p.end(), record.begin() + 16);
        const auto parent = journal_path_.parent_path(); if (!parent.empty()) std::filesystem::create_directories(parent);
        const auto original_size = std::filesystem::exists(journal_path_) ? std::filesystem::file_size(journal_path_) : 0;
        if (durable_write_file(journal_path_, record, true)) return true;
        if (!std::filesystem::exists(journal_path_) || !truncate_file_durable(journal_path_, original_size)) journal_failed_ = true;
        return false;
    } catch (const std::exception&) { return false; }
}

void TypedVault::load_checkpoint() {
    if (checkpoint_path_.empty() || !std::filesystem::exists(checkpoint_path_)) return;
    const auto size = std::filesystem::file_size(checkpoint_path_);
    if (size < 20 || size > 1024ull * 1024ull * 1024ull) throw std::runtime_error("invalid CRISP typed checkpoint size");
    std::ifstream in(checkpoint_path_, std::ios::binary);
    std::vector<std::uint8_t> bytes(static_cast<std::size_t>(size));
    in.read(reinterpret_cast<char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
    if (!in || bytes[0] != 'C' || bytes[1] != 'R' || bytes[2] != 'T' || bytes[3] != 'S' || (bytes[4] != 1 && bytes[4] != 2))
        throw std::runtime_error("invalid CRISP typed checkpoint header");
    if (bytes[5] || bytes[6] || bytes[7]) throw std::runtime_error("unsupported CRISP typed checkpoint flags");
    const auto payload_size = get_u64(bytes.data() + 8);
    if (payload_size != bytes.size() - 20 || wire::crc32(std::span<const std::uint8_t>(bytes).subspan(20)) != get_u32(bytes.data() + 16))
        throw std::runtime_error("CRISP typed checkpoint checksum or size mismatch");
    wire::Reader r(std::span<const std::uint8_t>(bytes).subspan(20));
    sequence_ = r.u64();
    const auto slot_count = r.u32(); if (slot_count > capacity_) throw std::runtime_error("CRISP checkpoint exceeds configured capacity");
    slots_.resize(slot_count);
    for (auto& slot : slots_) {
        slot.generation = r.u32();
        if (slot.generation == 0 || slot.generation > kGenerationMask) throw std::runtime_error("invalid checkpoint generation");
        const auto alive = r.u8(); if (alive > 1) throw std::runtime_error("invalid checkpoint alive flag");
        slot.alive = alive != 0;
        if (slot.alive) {
            slot.tenant = r.string16(64); slot.label = r.string16(kMaxLabelBytes); slot.revision = r.u64(); slot.value = read_value(r);
            if (slot.label.empty() || !valid_utf8_text(slot.label)) throw std::runtime_error("invalid checkpoint label");
            if (!valid_tenant_name(slot.tenant)) throw std::runtime_error("invalid checkpoint tenant");
            if (slot.revision == 0 || slot.revision > sequence_)
                throw std::runtime_error("checkpoint object revision is outside the committed sequence");
            slot.accounted_bytes = accounted_bytes(slot.tenant, slot.label, slot.value);
            used_bytes_ += slot.accounted_bytes;
            tenant_usage_[slot.tenant] += slot.accounted_bytes;
            if (used_bytes_ > max_total_bytes_ || tenant_usage_[slot.tenant] > max_tenant_bytes_)
                throw std::runtime_error("typed checkpoint exceeds configured storage budget");
        }
    }
    const auto tx_count = r.u32(); if (tx_count > transaction_capacity_) throw std::runtime_error("checkpoint transaction cache exceeds configured capacity");
    for (std::uint32_t i = 0; i < tx_count; ++i) {
        auto tenant = r.string16(64); const auto id = r.u64(); const auto fp = r.u64();
        TypedMutationResult result; result.status = static_cast<wire::Status>(r.u16());
        result.handle = r.u64(); result.sequence = r.u64(); result.duplicate = false;
        const auto status_value = static_cast<std::uint16_t>(result.status);
        if (!valid_tenant_name(tenant) || id == 0 || status_value > static_cast<std::uint16_t>(wire::Status::Internal))
            throw std::runtime_error("invalid checkpoint transaction identity or status");
        if (result.sequence > sequence_ || (result.status == wire::Status::Ok && result.sequence == 0))
            throw std::runtime_error("checkpoint transaction result sequence is invalid");
        if (bytes[4] >= 2) {
            const auto has_result = r.u8();
            if (has_result > 1) throw std::runtime_error("invalid checkpoint method-result flag");
            if (has_result) result.method_result = read_value(r);
        }
        if (result.handle != 0) {
            std::uint32_t handle_slot{}, handle_generation{};
            if (!decode_handle(result.handle, handle_slot, handle_generation) || handle_slot >= capacity_ || result.sequence == 0)
                throw std::runtime_error("invalid handle in checkpoint transaction result");
        } else if (result.status == wire::Status::Ok) {
            throw std::runtime_error("successful checkpoint transaction has no object handle");
        }
        const auto key = transaction_key(tenant, id);
        const auto [it, inserted] = transactions_.emplace(key, CachedTransaction{tenant, id, fp, result});
        (void)it;
        if (!inserted) throw std::runtime_error("duplicate transaction identity in checkpoint");
        transaction_order_.push_back(key);
    }
    if (!r.empty()) throw std::runtime_error("trailing bytes in CRISP typed checkpoint");
    for (std::uint32_t i = 0; i < slots_.size(); ++i) if (!slots_[i].alive && slots_[i].generation < kGenerationMask) free_slots_.push_back(i);
}

void TypedVault::recover_journal() {
    if (journal_path_.empty() || !std::filesystem::exists(journal_path_)) return;
    std::ifstream input(journal_path_, std::ios::binary);
    if (!input) throw std::runtime_error("cannot open CRISP typed journal");
    std::uintmax_t valid_bytes = 0;
    for (;;) {
        std::array<std::uint8_t, 16> header{};
        input.read(reinterpret_cast<char*>(header.data()), static_cast<std::streamsize>(header.size()));
        const auto got = input.gcount(); if (got == 0) break;
        if (got != static_cast<std::streamsize>(header.size())) break;
        if (header[0] != 'C' || header[1] != 'R' || header[2] != 'T' || header[3] != 'W' ||
            (header[4] != 1 && header[4] != 2) || header[6] != 0 || header[7] != 0 || header[5] < 1 || header[5] > 3)
            throw std::runtime_error("invalid CRISP typed journal header");
        const auto op = header[5]; const auto len = get_u32(header.data() + 8);
        if (len > 1024 * 1024 + 256) throw std::runtime_error("CRISP typed journal record too large");
        std::vector<std::uint8_t> payload(len);
        input.read(reinterpret_cast<char*>(payload.data()), static_cast<std::streamsize>(len));
        if (input.gcount() != static_cast<std::streamsize>(len)) break;
        if (wire::crc32(payload) != get_u32(header.data() + 12)) throw std::runtime_error("CRISP typed journal checksum failure");
        wire::Reader r(payload);
        const auto tenant = r.string16(64); const auto tx = r.u64(); const auto fp = r.u64();
        const auto seq = r.u64(); const auto handle = r.u64();
        if (!valid_tenant_name(tenant) || tx == 0) throw std::runtime_error("invalid tenant or transaction identity in typed journal");
        // Records at or below a verified checkpoint sequence are already represented by that checkpoint.
        if (seq <= sequence_) { valid_bytes += header.size() + payload.size(); continue; }
        if (seq != sequence_ + 1) throw std::runtime_error("CRISP typed journal sequence discontinuity");
        std::uint32_t index{}, generation{};
        if (!decode_handle(handle, index, generation) || index >= capacity_) throw std::runtime_error("invalid handle in typed journal");
        TypedMutationResult result{wire::Status::Ok, handle, seq, false, std::nullopt, std::nullopt};
        if (op == 1 || op == 2) {
            const auto label = r.string16(kMaxLabelBytes); auto value = read_value(r);
            if (label.empty() || !valid_utf8_text(label)) throw std::runtime_error("invalid label in typed journal");
            if (op == 1) {
                if (index > slots_.size()) throw std::runtime_error("typed journal create skips an object slot");
                if (index == slots_.size()) {
                    if (generation != 1) throw std::runtime_error("typed journal new slot has an invalid generation");
                    slots_.emplace_back();
                } else if (slots_[index].alive || slots_[index].generation != generation) {
                    throw std::runtime_error("typed journal create reuses an invalid object slot");
                }
            } else if (index >= slots_.size() || !slots_[index].alive ||
                       slots_[index].generation != generation || slots_[index].tenant != tenant ||
                       slots_[index].label != label) {
                throw std::runtime_error("typed journal update references invalid object");
            }
            auto& slot = slots_[index];
            if (op == 2 && seq <= slot.revision)
                throw std::runtime_error("typed journal update revision does not advance object");
            const auto new_bytes = accounted_bytes(tenant, label, value);
            const auto old_bytes = op == 2 ? slot.accounted_bytes : 0;
            const auto total_after = used_bytes_ - old_bytes + new_bytes;
            const auto tenant_after = tenant_usage_[tenant] - old_bytes + new_bytes;
            if (total_after > max_total_bytes_ || tenant_after > max_tenant_bytes_)
                throw std::runtime_error("typed journal exceeds configured storage budget");
            used_bytes_ = total_after; tenant_usage_[tenant] = tenant_after;
            slot.generation = generation; slot.alive = true; slot.tenant = tenant; slot.label = label;
            slot.value = std::move(value); slot.revision = seq; slot.accounted_bytes = new_bytes;
        } else {
            if (index >= slots_.size() || !slots_[index].alive || slots_[index].generation != generation ||
                slots_[index].tenant != tenant || seq <= slots_[index].revision)
                throw std::runtime_error("typed journal delete references invalid object or revision");
            auto& slot = slots_[index];
            used_bytes_ -= slot.accounted_bytes;
            auto usage = tenant_usage_.find(tenant);
            if (usage != tenant_usage_.end()) {
                usage->second -= slot.accounted_bytes;
                if (usage->second == 0) tenant_usage_.erase(usage);
            }
            slot.alive = false; slot.tenant.clear(); slot.label.clear(); slot.value = Value{}; slot.accounted_bytes = 0;
            if (slot.generation < kGenerationMask) ++slot.generation;
        }
        if (header[4] >= 2) {
            const auto has_result = r.u8();
            if (has_result > 1) throw std::runtime_error("invalid typed journal method-result flag");
            if (has_result) result.method_result = read_value(r);
        }
        if (!r.empty()) throw std::runtime_error("trailing typed journal payload bytes");
        append_change(tenant, handle, op);
        if (sequence_ != seq) throw std::runtime_error("typed journal sequence replay mismatch");
        remember_transaction(tenant, tx, fp, result);
        valid_bytes += header.size() + payload.size();
    }
    input.close();
    const auto actual = std::filesystem::file_size(journal_path_);
    if (valid_bytes < actual) std::filesystem::resize_file(journal_path_, valid_bytes);
    free_slots_.clear();
    for (std::uint32_t i = 0; i < slots_.size(); ++i)
        if (!slots_[i].alive && slots_[i].generation < kGenerationMask) free_slots_.push_back(i);
}

TypedMutationResult TypedVault::create(const std::string& tenant, std::string label,
                                       Value value, std::uint64_t tx) {
    wire::Writer request; request.u8(1); request.string16(tenant); request.u64(tx); request.string16(label);
    write_value(request, value); const auto fp = fingerprint(request);
    std::lock_guard lock(mutex_);
    if (const auto cached = find_transaction(tenant, tx, fp)) return *cached;
    TypedMutationResult out;
    if (!valid_tenant_name(tenant) || tx == 0 || label.empty() || label.size() > kMaxLabelBytes || label.find('\0') != std::string::npos || !valid_utf8_text(label)) {
        out.status = wire::Status::Invalid; remember_transaction(tenant, tx, fp, out); return out;
    }
    try { validate_value(value); } catch (...) { out.status = wire::Status::Invalid; remember_transaction(tenant, tx, fp, out); return out; }
    if (!projection_fits(label, value)) { out.status = wire::Status::Capacity; remember_transaction(tenant, tx, fp, out); return out; }
    const auto object_bytes = accounted_bytes(tenant, label, value);
    const auto tenant_current = tenant_usage_.contains(tenant) ? tenant_usage_.at(tenant) : 0;
    if (object_bytes > max_total_bytes_ - std::min(used_bytes_, max_total_bytes_) ||
        object_bytes > max_tenant_bytes_ - std::min(tenant_current, max_tenant_bytes_)) {
        out.status = wire::Status::Capacity; remember_transaction(tenant, tx, fp, out); return out;
    }
    if (sequence_ == std::numeric_limits<std::uint64_t>::max()) { out.status = wire::Status::Capacity; return out; }
    const std::uint32_t index = !free_slots_.empty() ? free_slots_.back() : static_cast<std::uint32_t>(slots_.size());
    if (free_slots_.empty() && slots_.size() >= capacity_) { out.status = wire::Status::Capacity; remember_transaction(tenant, tx, fp, out); return out; }
    Slot candidate; if (!free_slots_.empty()) candidate.generation = slots_[index].generation;
    candidate.alive = true; candidate.revision = sequence_ + 1; candidate.tenant = tenant;
    candidate.label = std::move(label); candidate.value = std::move(value); candidate.accounted_bytes = object_bytes;
    const auto handle = make_handle(index, candidate.generation);
    const auto next_sequence = sequence_ + 1;
    out = TypedMutationResult{wire::Status::Ok, handle, next_sequence, false, std::nullopt, std::nullopt};
    bool appended_slot = false;
    bool staged_change = false;
    bool tenant_entry_added = false;
    std::string staged_tx;
    try {
        if (!tenant_usage_.contains(tenant)) { tenant_usage_.try_emplace(tenant, 0); tenant_entry_added = true; }
        if (free_slots_.empty()) { slots_.emplace_back(); appended_slot = true; }
        staged_tx = stage_transaction(tenant, tx, fp, out);
        changes_.push_back(ChangeRecord{TypedChange{next_sequence, handle, 1}, tenant}); staged_change = true;
    } catch (...) {
        if (staged_change) changes_.pop_back();
        rollback_staged_transaction(staged_tx);
        if (appended_slot) slots_.pop_back();
        if (tenant_entry_added) tenant_usage_.erase(tenant);
        out.status = wire::Status::Internal; out.handle = 0; out.sequence = sequence_; return out;
    }
    if (!append_journal(1, tenant, tx, fp, next_sequence, handle, candidate.label, &candidate.value)) {
        if (staged_change) changes_.pop_back();
        rollback_staged_transaction(staged_tx);
        if (appended_slot) slots_.pop_back();
        if (tenant_entry_added) tenant_usage_.erase(tenant);
        out.status = wire::Status::Internal; out.handle = 0; out.sequence = sequence_; return out;
    }
    if (!free_slots_.empty()) free_slots_.pop_back();
    slots_[index] = std::move(candidate);
    used_bytes_ += object_bytes; tenant_usage_[tenant] += object_bytes;
    sequence_ = next_sequence;
    if (changes_.size() > change_capacity_) changes_.pop_front();
    trim_transactions();
    return out;
}

TypedReadResult TypedVault::read(const std::string& tenant, std::uint64_t handle) const {
    std::lock_guard lock(mutex_); std::uint32_t index{}, generation{};
    if (!valid_tenant_name(tenant) || !decode_handle(handle, index, generation) || index >= slots_.size()) return {wire::Status::NotFound, {}};
    const auto& slot = slots_[index];
    if (!slot.alive || slot.generation != generation || slot.tenant != tenant) return {wire::Status::NotFound, {}};
    return {wire::Status::Ok, view_of(index, slot)};
}

TypedMutationResult TypedVault::mutate(const std::string& tenant, std::uint64_t handle,
                                       std::uint64_t expected_revision, std::uint64_t tx,
                                       const ValuePath& path, PathMutation operation,
                                       const Value* replacement) {
    wire::Writer request; request.u8(static_cast<std::uint8_t>(operation)); request.string16(tenant);
    request.u64(handle); request.u64(expected_revision); request.u64(tx); write_path(request, path);
    if (replacement) write_value(request, *replacement);
    const auto fp = fingerprint(request);
    std::lock_guard lock(mutex_);
    if (const auto cached = find_transaction(tenant, tx, fp)) return *cached;
    TypedMutationResult out;
    if (!valid_tenant_name(tenant) || tx == 0) { out.status = wire::Status::Invalid; remember_transaction(tenant, tx, fp, out); return out; }
    std::uint32_t index{}, generation{};
    if (!decode_handle(handle, index, generation) || index >= slots_.size()) { out.status = wire::Status::NotFound; remember_transaction(tenant, tx, fp, out); return out; }
    auto& slot = slots_[index];
    if (!slot.alive || slot.generation != generation || slot.tenant != tenant) { out.status = wire::Status::NotFound; remember_transaction(tenant, tx, fp, out); return out; }
    if (slot.revision != expected_revision) { out.status = wire::Status::Conflict; out.handle = handle; out.sequence = sequence_; remember_transaction(tenant, tx, fp, out); return out; }
    if (sequence_ == std::numeric_limits<std::uint64_t>::max()) { out.status = wire::Status::Capacity; return out; }
    Value candidate = slot.value; std::string error;
    if (!mutate_value(candidate, path, operation, replacement, error)) { out.status = wire::Status::Invalid; remember_transaction(tenant, tx, fp, out); return out; }
    if (!projection_fits(slot.label, candidate)) { out.status = wire::Status::Capacity; remember_transaction(tenant, tx, fp, out); return out; }
    const auto new_bytes = accounted_bytes(tenant, slot.label, candidate);
    const auto delta = new_bytes > slot.accounted_bytes ? new_bytes - slot.accounted_bytes : 0;
    const auto tenant_current = tenant_usage_.contains(tenant) ? tenant_usage_.at(tenant) : 0;
    if (delta > max_total_bytes_ - std::min(used_bytes_, max_total_bytes_) ||
        delta > max_tenant_bytes_ - std::min(tenant_current, max_tenant_bytes_)) {
        out.status = wire::Status::Capacity; remember_transaction(tenant, tx, fp, out); return out;
    }
    const auto next_sequence = sequence_ + 1;
    out = TypedMutationResult{wire::Status::Ok, handle, next_sequence, false, std::nullopt, std::nullopt};
    bool staged_change = false;
    std::string staged_tx;
    try {
        staged_tx = stage_transaction(tenant, tx, fp, out);
        changes_.push_back(ChangeRecord{TypedChange{next_sequence, handle, 2}, tenant}); staged_change = true;
    } catch (...) {
        if (staged_change) changes_.pop_back();
        rollback_staged_transaction(staged_tx);
        out.status = wire::Status::Internal; out.sequence = sequence_; return out;
    }
    if (!append_journal(2, tenant, tx, fp, next_sequence, handle, slot.label, &candidate)) {
        if (staged_change) changes_.pop_back();
        rollback_staged_transaction(staged_tx);
        out.status = wire::Status::Internal; out.sequence = sequence_; return out;
    }
    slot.value = std::move(candidate); slot.revision = next_sequence;
    used_bytes_ = used_bytes_ - slot.accounted_bytes + new_bytes;
    tenant_usage_[tenant] = tenant_usage_[tenant] - slot.accounted_bytes + new_bytes;
    slot.accounted_bytes = new_bytes;
    sequence_ = next_sequence;
    if (changes_.size() > change_capacity_) changes_.pop_front();
    trim_transactions();
    return out;
}

TypedMutationResult TypedVault::invoke_method(
    const std::string& tenant, std::uint64_t handle, std::uint64_t expected_revision,
    std::uint64_t tx, const std::string& method_name, const Value& arguments,
    const std::function<CustomInvocation(const Value&, const Value&)>& method_fn) {
    wire::Writer request;
    request.u8(4); request.string16(tenant); request.u64(handle);
    request.u64(expected_revision); request.u64(tx); request.string16(method_name);
    write_value(request, arguments);
    const auto fp = fingerprint(request);

    std::uint32_t index{}, generation{};
    Value source;
    std::string label;
    {
        std::lock_guard lock(mutex_);
        if (const auto cached = find_transaction(tenant, tx, fp)) return *cached;
        TypedMutationResult out;
        if (!valid_tenant_name(tenant) || tx == 0 || method_name.empty() || method_name.size() > 128 || !method_fn) {
            out.status = wire::Status::Invalid;
            remember_transaction(tenant, tx, fp, out);
            return out;
        }
        if (!decode_handle(handle, index, generation) || index >= slots_.size()) {
            out.status = wire::Status::NotFound;
            remember_transaction(tenant, tx, fp, out);
            return out;
        }
        const auto& slot = slots_[index];
        if (!slot.alive || slot.generation != generation || slot.tenant != tenant) {
            out.status = wire::Status::NotFound;
            remember_transaction(tenant, tx, fp, out);
            return out;
        }
        if (slot.revision != expected_revision) {
            out.status = wire::Status::Conflict; out.handle = handle; out.sequence = sequence_;
            remember_transaction(tenant, tx, fp, out);
            return out;
        }
        if (slot.value.type != ValueType::Custom) {
            out.status = wire::Status::Unsupported;
            remember_transaction(tenant, tx, fp, out);
            return out;
        }
        if (sequence_ == std::numeric_limits<std::uint64_t>::max()) {
            out.status = wire::Status::Capacity;
            return out;
        }
        try {
            source = slot.value;
            label = slot.label;
        } catch (...) {
            out.status = wire::Status::Internal;
            out.sequence = sequence_;
            return out;
        }
    }

    // Run trusted application code outside the store mutex. It receives a detached
    // value snapshot, never a Slot reference. The revision is checked again below,
    // so another client may commit while this method is executing without being
    // blocked or overwritten by the stale method result.
    CustomInvocation invocation;
    bool handler_failed = false;
    try {
        invocation = method_fn(source, arguments);
        if (invocation.mutates) {
            validate_value(invocation.state);
            if (invocation.state.type != ValueType::Custom || invocation.state.schema != source.schema)
                throw wire::DecodeError("custom method cannot change the object's registered schema");
        }
        validate_value(invocation.result);
    } catch (...) {
        handler_failed = true;
    }

    std::lock_guard lock(mutex_);
    if (const auto cached = find_transaction(tenant, tx, fp)) return *cached;
    TypedMutationResult out;
    if (!decode_handle(handle, index, generation) || index >= slots_.size()) {
        out.status = wire::Status::NotFound;
        remember_transaction(tenant, tx, fp, out);
        return out;
    }
    auto& slot = slots_[index];
    if (!slot.alive || slot.generation != generation || slot.tenant != tenant) {
        out.status = wire::Status::NotFound;
        remember_transaction(tenant, tx, fp, out);
        return out;
    }
    if (slot.revision != expected_revision) {
        out.status = wire::Status::Conflict; out.handle = handle; out.sequence = sequence_;
        remember_transaction(tenant, tx, fp, out);
        return out;
    }
    if (handler_failed) {
        out.status = wire::Status::Invalid;
        remember_transaction(tenant, tx, fp, out);
        return out;
    }
    if (!invocation.mutates) {
        out.status = wire::Status::Ok;
        out.handle = handle;
        out.sequence = sequence_;
        out.method_result = std::move(invocation.result);
        out.object = view_of(index, slot);
        remember_transaction(tenant, tx, fp, out);
        return out;
    }
    if (sequence_ == std::numeric_limits<std::uint64_t>::max()) {
        out.status = wire::Status::Capacity;
        return out;
    }
    Value candidate = std::move(invocation.state);
    if (!projection_fits(label, candidate)) {
        out.status = wire::Status::Capacity;
        remember_transaction(tenant, tx, fp, out);
        return out;
    }
    const auto new_bytes = accounted_bytes(tenant, label, candidate);
    const auto delta = new_bytes > slot.accounted_bytes ? new_bytes - slot.accounted_bytes : 0;
    const auto tenant_current = tenant_usage_.contains(tenant) ? tenant_usage_.at(tenant) : 0;
    if (delta > max_total_bytes_ - std::min(used_bytes_, max_total_bytes_) ||
        delta > max_tenant_bytes_ - std::min(tenant_current, max_tenant_bytes_)) {
        out.status = wire::Status::Capacity;
        remember_transaction(tenant, tx, fp, out);
        return out;
    }
    const auto next_sequence = sequence_ + 1;
    out = TypedMutationResult{wire::Status::Ok, handle, next_sequence, false, std::nullopt, std::nullopt};
    out.method_result = invocation.result;
    bool staged_change = false;
    std::string staged_tx;
    try {
        staged_tx = stage_transaction(tenant, tx, fp, out);
        changes_.push_back(ChangeRecord{TypedChange{next_sequence, handle, 2}, tenant}); staged_change = true;
    } catch (...) {
        if (staged_change) changes_.pop_back();
        rollback_staged_transaction(staged_tx);
        out.status = wire::Status::Internal; out.sequence = sequence_;
        return out;
    }
    if (!append_journal(2, tenant, tx, fp, next_sequence, handle, label, &candidate, &invocation.result)) {
        if (staged_change) changes_.pop_back();
        rollback_staged_transaction(staged_tx);
        out.status = wire::Status::Internal; out.sequence = sequence_;
        return out;
    }
    slot.value = std::move(candidate); slot.revision = next_sequence;
    used_bytes_ = used_bytes_ - slot.accounted_bytes + new_bytes;
    tenant_usage_[tenant] = tenant_usage_[tenant] - slot.accounted_bytes + new_bytes;
    slot.accounted_bytes = new_bytes;
    sequence_ = next_sequence;
    // Capture the method's own committed projection before releasing the lock.
    out.object = view_of(index, slot);
    if (changes_.size() > change_capacity_) changes_.pop_front();
    trim_transactions();
    return out;
}

TypedMutationResult TypedVault::destroy(const std::string& tenant, std::uint64_t handle,
                                        std::uint64_t expected_revision, std::uint64_t tx) {
    wire::Writer request; request.u8(3); request.string16(tenant); request.u64(handle); request.u64(expected_revision); request.u64(tx);
    const auto fp = fingerprint(request); std::lock_guard lock(mutex_);
    if (const auto cached = find_transaction(tenant, tx, fp)) return *cached;
    TypedMutationResult out;
    if (!valid_tenant_name(tenant) || tx == 0) { out.status = wire::Status::Invalid; remember_transaction(tenant, tx, fp, out); return out; }
    std::uint32_t index{}, generation{};
    if (!decode_handle(handle, index, generation) || index >= slots_.size()) { out.status = wire::Status::NotFound; remember_transaction(tenant, tx, fp, out); return out; }
    auto& slot = slots_[index];
    if (!slot.alive || slot.generation != generation || slot.tenant != tenant) { out.status = wire::Status::NotFound; remember_transaction(tenant, tx, fp, out); return out; }
    if (slot.revision != expected_revision) { out.status = wire::Status::Conflict; out.handle = handle; out.sequence = sequence_; remember_transaction(tenant, tx, fp, out); return out; }
    if (sequence_ == std::numeric_limits<std::uint64_t>::max()) { out.status = wire::Status::Capacity; return out; }
    const auto next_sequence = sequence_ + 1;
    out = TypedMutationResult{wire::Status::Ok, handle, next_sequence, false, std::nullopt, std::nullopt};
    bool staged_change = false;
    std::string staged_tx;
    try {
        if (slot.generation < kGenerationMask) free_slots_.reserve(free_slots_.size() + 1);
        staged_tx = stage_transaction(tenant, tx, fp, out);
        changes_.push_back(ChangeRecord{TypedChange{next_sequence, handle, 3}, tenant}); staged_change = true;
    } catch (...) {
        if (staged_change) changes_.pop_back();
        rollback_staged_transaction(staged_tx);
        out.status = wire::Status::Internal; out.sequence = sequence_; return out;
    }
    if (!append_journal(3, tenant, tx, fp, next_sequence, handle, {}, nullptr)) {
        if (staged_change) changes_.pop_back();
        rollback_staged_transaction(staged_tx);
        out.status = wire::Status::Internal; out.sequence = sequence_; return out;
    }
    used_bytes_ -= slot.accounted_bytes;
    auto usage = tenant_usage_.find(tenant);
    if (usage != tenant_usage_.end()) { usage->second -= slot.accounted_bytes; if (usage->second == 0) tenant_usage_.erase(usage); }
    slot.alive = false; slot.tenant.clear(); slot.label.clear(); slot.value = Value{}; slot.accounted_bytes = 0;
    if (slot.generation < kGenerationMask) { ++slot.generation; free_slots_.push_back(index); }
    sequence_ = next_sequence;
    if (changes_.size() > change_capacity_) changes_.pop_front();
    trim_transactions();
    return out;
}

TypedChangesResult TypedVault::read_changes(const std::string& tenant, std::uint64_t after, std::uint32_t limit) const {
    std::lock_guard lock(mutex_); TypedChangesResult out; out.latest_sequence = sequence_;
    out.next_sequence = sequence_;
    out.oldest_sequence = changes_.empty() ? sequence_ + 1 : changes_.front().change.sequence;
    if (!valid_tenant_name(tenant) || limit == 0 || limit > 4096 || after > sequence_) { out.status = wire::Status::Invalid; return out; }
    if ((changes_.empty() && after < sequence_) || (!changes_.empty() && after + 1 < changes_.front().change.sequence)) {
        out.status = wire::Status::ResyncRequired; return out;
    }
    for (const auto& item : changes_) if (item.tenant == tenant && item.change.sequence > after) {
        out.changes.push_back(item.change); if (out.changes.size() >= limit) break;
    }
    if (out.changes.size() == limit && !out.changes.empty())
        out.next_sequence = out.changes.back().sequence;
    return out;
}

TypedSnapshotResult TypedVault::read_snapshot(const std::string& tenant, std::uint32_t cursor,
                                              std::uint32_t limit, std::uint64_t snapshot_sequence) const {
    std::lock_guard lock(mutex_); TypedSnapshotResult out;
    if (!valid_tenant_name(tenant) || limit == 0 || limit > 64 || cursor > slots_.size()) {
        out.status = wire::Status::Invalid; return out;
    }
    if (snapshot_sequence != std::numeric_limits<std::uint64_t>::max() && snapshot_sequence != sequence_) {
        // A paged snapshot is only consistent while the global commit sequence is unchanged.
        // Clients restart from page zero after any intervening mutation.
        out.status = wire::Status::ResyncRequired;
        out.snapshot_sequence = sequence_;
        return out;
    }
    out.snapshot_sequence = snapshot_sequence == std::numeric_limits<std::uint64_t>::max() ? sequence_ : snapshot_sequence;
    std::uint32_t i = cursor;
    for (; i < slots_.size() && out.objects.size() < limit; ++i) {
        const auto& slot = slots_[i]; if (slot.alive && slot.tenant == tenant && slot.revision <= out.snapshot_sequence) out.objects.push_back(view_of(i, slot));
    }
    bool more = false;
    for (std::uint32_t j = i; j < slots_.size(); ++j) {
        if (slots_[j].alive && slots_[j].tenant == tenant && slots_[j].revision <= out.snapshot_sequence) { more = true; break; }
    }
    out.next_cursor = more ? i : 0xFFFFFFFFu;
    return out;
}
std::uint64_t TypedVault::latest_sequence() const { std::lock_guard lock(mutex_); return sequence_; }

bool TypedVault::write_checkpoint_locked() {
    if (checkpoint_path_.empty() || journal_failed_) return false;
    try {
        wire::Writer payload; payload.u64(sequence_); payload.u32(static_cast<std::uint32_t>(slots_.size()));
        for (const auto& slot : slots_) {
            payload.u32(slot.generation); payload.u8(slot.alive ? 1 : 0);
            if (slot.alive) { payload.string16(slot.tenant); payload.string16(slot.label); payload.u64(slot.revision); write_value(payload, slot.value); }
        }
        payload.u32(static_cast<std::uint32_t>(transaction_order_.size()));
        for (const auto& key : transaction_order_) {
            const auto it = transactions_.find(key); if (it == transactions_.end()) continue;
            const auto& tx = it->second;
            payload.string16(tx.tenant); payload.u64(tx.id); payload.u64(tx.fingerprint);
            payload.u16(static_cast<std::uint16_t>(tx.result.status)); payload.u64(tx.result.handle); payload.u64(tx.result.sequence);
            payload.u8(tx.result.method_result ? 1 : 0);
            if (tx.result.method_result) write_value(payload, *tx.result.method_result);
        }
        const auto& p = payload.data();
        if (p.size() > 1024ull * 1024ull * 1024ull - 20ull) return false;
        std::vector<std::uint8_t> file(20 + p.size());
        file[0] = 'C'; file[1] = 'R'; file[2] = 'T'; file[3] = 'S'; file[4] = 2; file[5] = file[6] = file[7] = 0;
        put_u64(file.data() + 8, p.size()); put_u32(file.data() + 16, wire::crc32(p));
        std::copy(p.begin(), p.end(), file.begin() + 20);
        auto temp = checkpoint_path_; temp += ".tmp";
        if (!durable_write_file(temp, file, false)) return false;
#ifdef _WIN32
        if (!MoveFileExW(temp.wstring().c_str(), checkpoint_path_.wstring().c_str(),
                         MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) return false;
#else
        std::error_code ec; std::filesystem::rename(temp, checkpoint_path_, ec);
        if (ec || !sync_directory(checkpoint_path_.parent_path())) return false;
#endif
        // Checkpoint is durable first; a crash during WAL truncation is safe because older sequence records are skipped.
        if (!journal_path_.empty()) {
            std::vector<std::uint8_t> empty;
            if (!durable_write_file(journal_path_, empty, false)) return false;
        }
        changes_.clear();
        return true;
    } catch (const std::exception&) { return false; }
}
bool TypedVault::compact() { std::lock_guard lock(mutex_); return write_checkpoint_locked(); }

} // namespace crisp
