#include "crisp/protocol.hpp"
#include "crisp/store.hpp"
#include "crisp/value.hpp"
#include "crisp/typed_store.hpp"
#include "crisp/custom.hpp"
#include "crisp/custom_registry.hpp"
#include "custom_types.hpp"

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstdlib>
#include <iostream>
#include <limits>
#include <string>
#include <filesystem>
#include <fstream>
#include <thread>
#include <chrono>
#include <atomic>
#include <vector>
#include <span>
#include <cstdint>

namespace {
int failures = 0;
#define CHECK(expr) do { if (!(expr)) { std::cerr << "FAIL " << __FILE__ << ':' << __LINE__ << " : " #expr "\n"; ++failures; } } while (false)

void test_protocol_roundtrip() {
    crisp::wire::Writer w;
    w.u64(0x0102030405060708ull);
    w.f64(12.5);
    w.string16("crisp");
    crisp::wire::Frame input{crisp::wire::Kind::CreateNumeric, 0, 99, w.data()};
    const auto encoded = crisp::wire::encode(input);
    const auto decoded = crisp::wire::decode(encoded);
    CHECK(decoded.kind == input.kind);
    CHECK(decoded.request_id == 99);
    crisp::wire::Reader r(decoded.payload);
    CHECK(r.u64() == 0x0102030405060708ull);
    CHECK(r.f64() == 12.5);
    CHECK(r.string16(16) == "crisp");
    CHECK(r.empty());
}

void test_protocol_rejects_corruption() {
    crisp::wire::Frame f{crisp::wire::Kind::ReadObject, 0, 1, {1,2,3}};
    auto data = crisp::wire::encode(f);
    data.back() ^= 0x20;
    bool rejected = false;
    try { (void)crisp::wire::decode(data); } catch (const crisp::wire::DecodeError&) { rejected = true; }
    CHECK(rejected);
}

void test_store_lifecycle_and_cas() {
    crisp::ObjectVault vault(4, 32, 32);
    auto created = vault.create_numeric(10.0, 0.0, 100.0, "meter", 1);
    CHECK(created.status == crisp::wire::Status::Ok);
    auto read = vault.read(created.handle);
    CHECK(read.status == crisp::wire::Status::Ok);
    CHECK(read.object.value == 10.0);
    const auto stamp = read.object.field_stamps[0];
    auto changed = vault.set_number(created.handle, crisp::wire::Field::Value, stamp, 2, 25.0);
    CHECK(changed.status == crisp::wire::Status::Ok);
    auto conflict = vault.set_number(created.handle, crisp::wire::Field::Value, stamp, 3, 30.0);
    CHECK(conflict.status == crisp::wire::Status::Conflict);
    CHECK(vault.read(created.handle).object.value == 25.0);
    auto destroyed = vault.destroy(created.handle, 4);
    CHECK(destroyed.status == crisp::wire::Status::Ok);
    CHECK(vault.read(created.handle).status == crisp::wire::Status::NotFound);
    auto replacement = vault.create_numeric(1.0, 0.0, 2.0, "replacement", 5);
    CHECK(replacement.status == crisp::wire::Status::Ok);
    CHECK(replacement.handle != created.handle);
    CHECK(vault.read(created.handle).status == crisp::wire::Status::NotFound);
}

void test_transaction_idempotency() {
    crisp::ObjectVault vault(4, 32, 32);
    const auto first = vault.create_numeric(2.0, 0.0, 10.0, "x", 77);
    const auto duplicate = vault.create_numeric(2.0, 0.0, 10.0, "x", 77);
    CHECK(first.status == crisp::wire::Status::Ok);
    CHECK(duplicate.status == crisp::wire::Status::Ok);
    CHECK(duplicate.duplicate);
    CHECK(first.handle == duplicate.handle);
    const auto reuse = vault.create_numeric(3.0, 0.0, 10.0, "x", 77);
    CHECK(reuse.status == crisp::wire::Status::TransactionReuse);
}

void test_store_validation_and_capacity() {
    crisp::ObjectVault vault(1, 2, 8);
    CHECK(vault.create_numeric(std::numeric_limits<double>::quiet_NaN(), 0.0, 1.0, "bad", 1).status == crisp::wire::Status::Invalid);
    auto a = vault.create_numeric(0.5, 0.0, 1.0, "a", 2);
    CHECK(a.status == crisp::wire::Status::Ok);
    CHECK(vault.create_numeric(0.5, 0.0, 1.0, "b", 3).status == crisp::wire::Status::Capacity);
    CHECK(vault.set_number(a.handle, crisp::wire::Field::Minimum, 1, 4, 0.8).status == crisp::wire::Status::Invalid);
}

void test_concurrent_compare_and_set() {
    crisp::ObjectVault vault(8, 128, 128);
    const auto created = vault.create_numeric(10.0, 0.0, 100.0, "shared", 1000);
    const auto read = vault.read(created.handle);
    std::atomic<int> accepted{0};
    std::atomic<int> conflicts{0};
    std::vector<std::thread> threads;
    for (std::uint64_t i = 0; i < 16; ++i) {
        threads.emplace_back([&, i] {
            const auto result = vault.set_number(created.handle, crisp::wire::Field::Value,
                                                 read.object.field_stamps[0], 1100 + i,
                                                 20.0 + static_cast<double>(i));
            if (result.status == crisp::wire::Status::Ok) ++accepted;
            else if (result.status == crisp::wire::Status::Conflict) ++conflicts;
        });
    }
    for (auto& thread : threads) thread.join();
    CHECK(accepted.load() == 1);
    CHECK(conflicts.load() == 15);
}

void test_journal_recovery() {
    const auto path = std::filesystem::temp_directory_path() / "crisp-recovery-test.wal";
    std::error_code ec;
    std::filesystem::remove(path, ec);
    std::uint64_t handle = 0;
    {
        crisp::ObjectVault vault(8, 64, 64, path);
        const auto created = vault.create_numeric(4.0, 0.0, 10.0, "persisted", 901);
        CHECK(created.status == crisp::wire::Status::Ok);
        handle = created.handle;
        const auto read = vault.read(handle);
        const auto updated = vault.set_number(handle, crisp::wire::Field::Value,
                                               read.object.field_stamps[0], 902, 7.5);
        CHECK(updated.status == crisp::wire::Status::Ok);
    }
    // Simulate a torn final record. Recovery must retain all complete committed records.
    {
        std::ofstream tail(path, std::ios::binary | std::ios::app);
        const char torn[] = {'C', 'R', 'W'};
        tail.write(torn, sizeof(torn));
    }
    {
        crisp::ObjectVault recovered(8, 64, 64, path);
        const auto read = recovered.read(handle);
        CHECK(read.status == crisp::wire::Status::Ok);
        CHECK(read.object.value == 7.5);
        CHECK(recovered.latest_sequence() == 2);
        const auto duplicate = recovered.set_number(handle, crisp::wire::Field::Value,
                                                     1, 902, 7.5);
        CHECK(duplicate.status == crisp::wire::Status::Ok);
        CHECK(duplicate.duplicate);
    }
    std::filesystem::remove(path, ec);
}

void test_change_gap_detection() {
    crisp::ObjectVault vault(10, 2, 16);
    const auto a = vault.create_numeric(1, 0, 10, "a", 1);
    auto r = vault.read(a.handle);
    (void)vault.set_number(a.handle, crisp::wire::Field::Value, r.object.field_stamps[0], 2, 2);
    r = vault.read(a.handle);
    (void)vault.set_number(a.handle, crisp::wire::Field::Value, r.object.field_stamps[0], 3, 3);
    CHECK(vault.read_changes(0, 10).status == crisp::wire::Status::ResyncRequired);
    CHECK(vault.read_changes(1, 10).status == crisp::wire::Status::Ok);
}

crisp::Value make_demo_value() {
    using crisp::Value;
    return Value::custom("crisp.tests.Asset", {
        {"name", Value::string("pump")},
        {"enabled", Value::boolean_value(true)},
        {"counter", Value::int64(7)},
        {"samples", Value::array({Value::float64(1.5), Value::float64(2.5)})},
        {"matrix", Value::matrix(2, 2, {1.0, 0.0, 0.0, 1.0})},
        {"tensor", Value::tensor({2, 2, 1}, {1.0, 2.0, 3.0, 4.0})},
        {"graph", Value::graph({
            {"nodes", Value::array({Value::record({{"id", Value::string("a")}})})},
            {"edges", Value::array({})}
        })},
        {"payload", Value::binary({0, 1, 2, 255})}
    });
}

void test_typed_value_roundtrip() {
    auto value = make_demo_value();
    crisp::wire::Writer writer;
    crisp::write_value(writer, value);
    crisp::wire::Reader reader(writer.data());
    auto decoded = crisp::read_value(reader);
    CHECK(reader.empty());
    CHECK(decoded.type == crisp::ValueType::Custom);
    CHECK(decoded.schema == "crisp.tests.Asset");
    CHECK(crisp::find_value(decoded, {crisp::PathSegment::key_segment("name")})->text == "pump");
    const auto* matrix = crisp::find_value(decoded, {crisp::PathSegment::key_segment("matrix")});
    CHECK(matrix != nullptr);
    if (matrix) { CHECK(matrix->type == crisp::ValueType::Matrix); CHECK(matrix->shape.size() == 2); CHECK(matrix->elements.size() == 4); }
    const auto* graph = crisp::find_value(decoded, {crisp::PathSegment::key_segment("graph")});
    CHECK(graph && graph->type == crisp::ValueType::Graph);
    CHECK(crisp::value_type_name(crisp::ValueType::Tensor) == "tensor");
}

void test_typed_value_path_mutations() {
    auto value = make_demo_value();
    std::string error;
    crisp::Value next = crisp::Value::string("updated-pump");
    CHECK(crisp::mutate_value(value, {crisp::PathSegment::key_segment("name")}, crisp::PathMutation::Set, &next, error));
    crisp::Value appended = crisp::Value::float64(3.5);
    CHECK(crisp::mutate_value(value, {crisp::PathSegment::key_segment("samples")}, crisp::PathMutation::Append, &appended, error));
    CHECK(crisp::mutate_value(value, {crisp::PathSegment::key_segment("samples"), crisp::PathSegment::index_segment(0)}, crisp::PathMutation::Erase, nullptr, error));
    crisp::Value matrix_value = crisp::Value::float64(9.0);
    CHECK(crisp::mutate_value(value, {crisp::PathSegment::key_segment("matrix"), crisp::PathSegment::index_segment(1)}, crisp::PathMutation::Set, &matrix_value, error));
    CHECK(crisp::find_value(value, {crisp::PathSegment::key_segment("name")})->text == "updated-pump");
    const auto* samples = crisp::find_value(value, {crisp::PathSegment::key_segment("samples")});
    CHECK(samples && samples->elements.size() == 2);
    const auto* matrix = crisp::find_value(value, {crisp::PathSegment::key_segment("matrix")});
    CHECK(matrix && matrix->elements[1].floating == 9.0);
    crisp::Value bad = crisp::Value::string("not numeric");
    CHECK(!crisp::mutate_value(value, {crisp::PathSegment::key_segment("matrix"), crisp::PathSegment::index_segment(0)}, crisp::PathMutation::Set, &bad, error));
    CHECK(!crisp::mutate_value(value, {crisp::PathSegment::key_segment("missing")}, crisp::PathMutation::Set, &next, error));
}

void test_typed_vault_lifecycle_and_tenant_isolation() {
    crisp::TypedVault vault(8, 32, 32);
    const auto created = vault.create("tenant_a", "asset", make_demo_value(), 1001);
    CHECK(created.status == crisp::wire::Status::Ok);
    auto read = vault.read("tenant_a", created.handle);
    CHECK(read.status == crisp::wire::Status::Ok);
    CHECK(read.object.revision == created.sequence);
    CHECK(vault.read("tenant_b", created.handle).status == crisp::wire::Status::NotFound);
    const auto next_value = crisp::Value::string("compressor");
    const auto path = crisp::ValuePath{crisp::PathSegment::key_segment("name")};
    const auto updated = vault.mutate("tenant_a", created.handle, read.object.revision, 1002,
                                      path, crisp::PathMutation::Set, &next_value);
    CHECK(updated.status == crisp::wire::Status::Ok);
    const auto conflict = vault.mutate("tenant_a", created.handle, read.object.revision, 1003,
                                       path, crisp::PathMutation::Set, &next_value);
    CHECK(conflict.status == crisp::wire::Status::Conflict);
    read = vault.read("tenant_a", created.handle);
    CHECK(read.object.revision == updated.sequence);
    const auto current_name = crisp::find_value(read.object.value, path);
    CHECK(current_name && current_name->text == "compressor");
    const auto duplicate = vault.mutate("tenant_a", created.handle, read.object.revision, 1004,
                                        path, crisp::PathMutation::Set, &next_value);
    CHECK(duplicate.status == crisp::wire::Status::Ok);
    const auto replay = vault.mutate("tenant_a", created.handle, read.object.revision, 1004,
                                     path, crisp::PathMutation::Set, &next_value);
    CHECK(replay.status == crisp::wire::Status::Ok && replay.duplicate);
    read = vault.read("tenant_a", created.handle);
    const auto deletion = vault.destroy("tenant_a", created.handle, read.object.revision, 1005);
    CHECK(deletion.status == crisp::wire::Status::Ok);
    CHECK(vault.read("tenant_a", created.handle).status == crisp::wire::Status::NotFound);
    CHECK(!crisp::TypedVault::valid_tenant_name("bad tenant"));
}

void test_typed_vault_concurrent_revision_conflict() {
    crisp::TypedVault vault(8, 128, 128);
    auto initial = crisp::Value::record({{"left", crisp::Value::int64(0)}, {"right", crisp::Value::int64(0)}});
    const auto created = vault.create("concurrency", "pair", std::move(initial), 2001);
    const auto read = vault.read("concurrency", created.handle);
    std::atomic<int> accepted{0};
    std::atomic<int> conflicts{0};
    std::thread a([&] {
        auto v = crisp::Value::int64(1);
        const auto result = vault.mutate("concurrency", created.handle, read.object.revision, 2002,
            {crisp::PathSegment::key_segment("left")}, crisp::PathMutation::Set, &v);
        if (result.status == crisp::wire::Status::Ok) ++accepted; else if (result.status == crisp::wire::Status::Conflict) ++conflicts;
    });
    std::thread b([&] {
        auto v = crisp::Value::int64(1);
        const auto result = vault.mutate("concurrency", created.handle, read.object.revision, 2003,
            {crisp::PathSegment::key_segment("right")}, crisp::PathMutation::Set, &v);
        if (result.status == crisp::wire::Status::Ok) ++accepted; else if (result.status == crisp::wire::Status::Conflict) ++conflicts;
    });
    a.join(); b.join();
    CHECK(accepted.load() == 1);
    CHECK(conflicts.load() == 1);
}

void test_typed_vault_checkpoint_recovery_and_torn_tail() {
    const auto path = std::filesystem::temp_directory_path() / "crisp-typed-recovery.wal";
    std::error_code ec;
    std::filesystem::remove(path, ec);
    auto checkpoint = path; checkpoint += ".snapshot"; std::filesystem::remove(checkpoint, ec);
    std::uint64_t handle{};
    {
        crisp::TypedVault vault(16, 64, 64, path);
        const auto created = vault.create("persist", "typed", make_demo_value(), 3001);
        CHECK(created.status == crisp::wire::Status::Ok); handle = created.handle;
        auto read = vault.read("persist", handle);
        const auto value = crisp::Value::string("after-first");
        auto changed = vault.mutate("persist", handle, read.object.revision, 3002,
            {crisp::PathSegment::key_segment("name")}, crisp::PathMutation::Set, &value);
        CHECK(changed.status == crisp::wire::Status::Ok);
        CHECK(vault.compact());
        read = vault.read("persist", handle);
        const auto value2 = crisp::Value::string("after-checkpoint");
        changed = vault.mutate("persist", handle, read.object.revision, 3003,
            {crisp::PathSegment::key_segment("name")}, crisp::PathMutation::Set, &value2);
        CHECK(changed.status == crisp::wire::Status::Ok);
    }
    {
        std::ofstream tail(path, std::ios::binary | std::ios::app);
        const char torn[] = {'C', 'R', 'T'}; tail.write(torn, sizeof(torn));
    }
    {
        crisp::TypedVault recovered(16, 64, 64, path);
        const auto read = recovered.read("persist", handle);
        CHECK(read.status == crisp::wire::Status::Ok);
        CHECK(crisp::find_value(read.object.value, {crisp::PathSegment::key_segment("name")})->text == "after-checkpoint");
        CHECK(recovered.latest_sequence() == 3);
        const auto value2 = crisp::Value::string("after-checkpoint");
        const auto replay = recovered.mutate("persist", handle, 2, 3003,
            {crisp::PathSegment::key_segment("name")}, crisp::PathMutation::Set, &value2);
        CHECK(replay.status == crisp::wire::Status::Ok && replay.duplicate);
        CHECK(recovered.latest_sequence() == 3);
    }
    std::filesystem::remove(path, ec); std::filesystem::remove(checkpoint, ec);
}



void put_u32_le(std::vector<std::uint8_t>& bytes, std::size_t offset, std::uint32_t value) {
    for (unsigned i = 0; i < 4; ++i) bytes.at(offset + i) = static_cast<std::uint8_t>((value >> (i * 8u)) & 0xFFu);
}
void put_u64_le(std::vector<std::uint8_t>& bytes, std::size_t offset, std::uint64_t value) {
    for (unsigned i = 0; i < 8; ++i) bytes.at(offset + i) = static_cast<std::uint8_t>((value >> (i * 8u)) & 0xFFu);
}


void test_typed_change_feed_pagination_safe_cursor() {
    crisp::TypedVault vault(700, 1024, 1024);
    for (std::uint64_t i = 0; i < 300; ++i) {
        const auto a = vault.create("tenant_a", "a" + std::to_string(i), crisp::Value::uint64(i), 5000 + i * 2);
        const auto b = vault.create("tenant_b", "b" + std::to_string(i), crisp::Value::uint64(i), 5001 + i * 2);
        CHECK(a.status == crisp::wire::Status::Ok);
        CHECK(b.status == crisp::wire::Status::Ok);
    }
    const auto first = vault.read_changes("tenant_a", 0, 256);
    CHECK(first.status == crisp::wire::Status::Ok);
    CHECK(first.changes.size() == 256);
    CHECK(first.latest_sequence == 600);
    CHECK(first.next_sequence == first.changes.back().sequence);
    CHECK(first.next_sequence < first.latest_sequence);

    const auto second = vault.read_changes("tenant_a", first.next_sequence, 256);
    CHECK(second.status == crisp::wire::Status::Ok);
    CHECK(second.changes.size() == 44);
    CHECK(second.next_sequence == second.latest_sequence);
    CHECK(second.next_sequence == 600);
    CHECK(second.changes.back().sequence == 599);
}

void test_typed_checkpoint_rejects_future_revision_and_invalid_tenant_cache() {
    const auto path = std::filesystem::temp_directory_path() / "crisp-checkpoint-validation.wal";
    auto checkpoint = path; checkpoint += ".snapshot";
    std::error_code ec;
    std::filesystem::remove(path, ec); std::filesystem::remove(checkpoint, ec);

    // Invalid tenant names must not be retained in the transaction cache or checkpoint.
    {
        crisp::TypedVault vault(16, 64, 64, path);
        const auto invalid = vault.create("bad/tenant", "invalid", crisp::Value::int64(1), 4101);
        CHECK(invalid.status == crisp::wire::Status::Invalid);
        CHECK(vault.compact());
    }
    {
        crisp::TypedVault recovered(16, 64, 64, path);
        CHECK(recovered.latest_sequence() == 0);
    }

    // Build a valid checkpoint, then alter an active slot revision while recomputing
    // the checksum. Recovery must reject semantic corruption, not just bad CRCs.
    {
        crisp::TypedVault vault(16, 64, 64, path);
        const auto created = vault.create("audit", "sample", crisp::Value::int64(5), 4102);
        CHECK(created.status == crisp::wire::Status::Ok);
        CHECK(vault.compact());
    }
    {
        std::ifstream input(checkpoint, std::ios::binary);
        std::vector<std::uint8_t> bytes((std::istreambuf_iterator<char>(input)), {});
        CHECK(bytes.size() > 20);
        // Header(20), sequence(8), slot count(4), generation(4), alive(1),
        // tenant string length+bytes, label string length+bytes, then revision(8).
        constexpr std::size_t revision_offset = 20 + 8 + 4 + 4 + 1 + 2 + 5 + 2 + 6;
        CHECK(bytes.size() >= revision_offset + 8);
        put_u64_le(bytes, revision_offset, 2); // checkpoint sequence is only 1
        const auto crc = crisp::wire::crc32(std::span<const std::uint8_t>(bytes).subspan(20));
        put_u32_le(bytes, 16, crc);
        std::ofstream output(checkpoint, std::ios::binary | std::ios::trunc);
        output.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
        CHECK(static_cast<bool>(output));
    }
    bool rejected = false;
    try { crisp::TypedVault corrupt(16, 64, 64, path); }
    catch (const std::runtime_error&) { rejected = true; }
    CHECK(rejected);

    std::filesystem::remove(path, ec); std::filesystem::remove(checkpoint, ec);
}

void test_typed_mutation_failure_is_atomic() {
    auto graph = crisp::Value::graph({
        {"nodes", crisp::Value::array({crisp::Value::record({{"id", crisp::Value::string("n1")}})})},
        {"edges", crisp::Value::array({})},
        {"metadata", crisp::Value::string("kept")}
    });
    crisp::wire::Writer before_writer;
    crisp::write_value(before_writer, graph);
    std::string error;
    const bool accepted = crisp::mutate_value(graph,
        {crisp::PathSegment::key_segment("nodes")}, crisp::PathMutation::Erase, nullptr, error);
    CHECK(!accepted);
    crisp::wire::Writer after_writer;
    crisp::write_value(after_writer, graph);
    CHECK(before_writer.data() == after_writer.data());
}

void test_typed_snapshot_requires_stable_sequence() {
    crisp::TypedVault vault(16, 64, 64);
    const auto one = vault.create("snap", "one", crisp::Value::record({{"v", crisp::Value::int64(1)}}), 4101);
    const auto two = vault.create("snap", "two", crisp::Value::record({{"v", crisp::Value::int64(2)}}), 4102);
    CHECK(one.status == crisp::wire::Status::Ok && two.status == crisp::wire::Status::Ok);
    const auto first_page = vault.read_snapshot("snap", 0, 1, UINT64_MAX);
    CHECK(first_page.status == crisp::wire::Status::Ok);
    CHECK(first_page.objects.size() == 1);
    CHECK(first_page.next_cursor != 0xFFFFFFFFu);
    const auto current = vault.read("snap", two.handle);
    const auto replacement = crisp::Value::int64(22);
    const auto mutation = vault.mutate("snap", two.handle, current.object.revision, 4103,
        {crisp::PathSegment::key_segment("v")}, crisp::PathMutation::Set, &replacement);
    CHECK(mutation.status == crisp::wire::Status::Ok);
    const auto second_page = vault.read_snapshot("snap", first_page.next_cursor, 1, first_page.snapshot_sequence);
    CHECK(second_page.status == crisp::wire::Status::ResyncRequired);
}


void test_typed_storage_budgets_and_utf8_validation() {
    crisp::TypedVault vault(16, 64, 64, {}, 4096, 1024);
    const auto too_large = vault.create("quota", "oversized", crisp::Value::string(std::string(1200, 'x')), 5101);
    CHECK(too_large.status == crisp::wire::Status::Capacity);
    const auto accepted = vault.create("quota", "small", crisp::Value::string("ok"), 5102);
    CHECK(accepted.status == crisp::wire::Status::Ok);

    bool rejected_invalid_utf8 = false;
    try {
        crisp::wire::Writer writer;
        crisp::write_value(writer, crisp::Value::string(std::string("\xC0\x80", 2)));
    } catch (const crisp::wire::DecodeError&) {
        rejected_invalid_utf8 = true;
    }
    CHECK(rejected_invalid_utf8);
}


void test_cpp_struct_and_class_codecs() {
    crisp_example::GeoPoint point{1.25, -2.5, 9.0};
    const auto encoded_point = crisp::to_value(point);
    CHECK(encoded_point.type == crisp::ValueType::Custom);
    CHECK(encoded_point.schema == "crisp.example.GeoPoint.v1");
    const auto decoded_point = crisp::from_value<crisp_example::GeoPoint>(encoded_point);
    CHECK(decoded_point.x == point.x && decoded_point.y == point.y && decoded_point.z == point.z);
    crisp_example::NamedGeoPoint named{4.0, 5.0, 6.0, "origin-label"};
    const auto named_roundtrip = crisp::from_value<crisp_example::NamedGeoPoint>(crisp::to_value(named));
    CHECK(named_roundtrip.x == 4.0 && named_roundtrip.y == 5.0 && named_roundtrip.z == 6.0);
    CHECK(named_roundtrip.label == "origin-label");
    enum class TestMode : std::uint8_t { Idle = 1, Active = 2 };
    CHECK(crisp::from_value<TestMode>(crisp::to_value(TestMode::Active)) == TestMode::Active);

    crisp_example::Motor motor("pump-17", 500.0, 2400.0, true);
    const auto encoded_motor = crisp::to_value(motor);
    const auto decoded_motor = crisp::from_value<crisp_example::Motor>(encoded_motor);
    CHECK(decoded_motor.name() == "pump-17");
    CHECK(decoded_motor.rpm() == 500.0);
    CHECK(decoded_motor.maximum_rpm() == 2400.0);
    CHECK(decoded_motor.running());
}

void test_registered_custom_methods_and_idempotent_commit() {
    crisp::CustomTypeRegistry registry;
    crisp_example::register_application_custom_types(registry);
    CHECK(registry.has_type("crisp.example.Motor.v1"));
    CHECK(registry.has_method("crisp.example.Motor.v1", "accelerate"));
    CHECK(registry.has_method("crisp.example.GeoPoint.v1", "scale"));
    CHECK(registry.methods("crisp.example.Motor.v1").size() >= 10);
    bool duplicate_descriptor_rejected = false;
    try {
        registry.register_type(crisp::CustomTypeInfo{"test.Bad.v1", 1, "bad", {
            {"x", "float64", true}, {"x", "float64", true}
        }});
    } catch (const std::invalid_argument&) { duplicate_descriptor_rejected = true; }
    CHECK(duplicate_descriptor_rejected);
    std::string validation_error;
    const crisp_example::Motor sample_motor("locked-name", 100.0, 2000.0, true);
    const auto sample_value = crisp::to_value(sample_motor);
    CHECK(registry.validate_object(sample_value, validation_error));
    auto invalid_motor = sample_value;
    std::string mutation_error;
    const auto changed_name = crisp::Value::string("not-allowed");
    CHECK(crisp::mutate_value(invalid_motor, {crisp::PathSegment::key_segment("name")},
        crisp::PathMutation::Set, &changed_name, mutation_error));
    CHECK(!registry.validate_user_mutation(sample_value, invalid_motor, validation_error));
    auto changed_rpm = sample_value;
    const auto new_rpm = crisp::Value::float64(125.0);
    CHECK(crisp::mutate_value(changed_rpm, {crisp::PathSegment::key_segment("rpm")},
        crisp::PathMutation::Set, &new_rpm, mutation_error));
    CHECK(registry.validate_user_mutation(sample_value, changed_rpm, validation_error));

    crisp::TypedVault point_vault(8, 32, 32);
    const auto point_created = point_vault.create("method-test", "point",
        crisp::to_value(crisp_example::GeoPoint{1.0, 2.0, 3.0}), 8991);
    CHECK(point_created.status == crisp::wire::Status::Ok);
    const auto point_before = point_vault.read("method-test", point_created.handle);
    const auto scale = registry.method("crisp.example.GeoPoint.v1", "scale");
    const auto scaled = point_vault.invoke_method("method-test", point_created.handle,
        point_before.object.revision, 8992, "scale", crisp::Value::array({crisp::Value::float64(2.0)}), scale);
    CHECK(scaled.status == crisp::wire::Status::Ok);
    const auto point_after = point_vault.read("method-test", point_created.handle);
    const auto point_value = crisp::from_value<crisp_example::GeoPoint>(point_after.object.value);
    CHECK(point_value.x == 2.0 && point_value.y == 4.0 && point_value.z == 6.0);
    const auto wrong_arity = point_vault.invoke_method("method-test", point_created.handle,
        point_after.object.revision, 8993, "scale", crisp::Value::array({}), scale);
    CHECK(wrong_arity.status == crisp::wire::Status::Invalid);

    crisp::TypedVault vault(16, 64, 64);
    const crisp_example::Motor motor("motor-test", 100.0, 2000.0, true);
    const auto created = vault.create("method-test", "motor", crisp::to_value(motor), 9001);
    CHECK(created.status == crisp::wire::Status::Ok);
    const auto initial = vault.read("method-test", created.handle);
    const auto handler = registry.method("crisp.example.Motor.v1", "accelerate");
    const auto args = crisp::Value::array({crisp::Value::float64(250.0)});
    const auto result = vault.invoke_method("method-test", created.handle, initial.object.revision,
                                            9002, "accelerate", args, handler);
    CHECK(result.status == crisp::wire::Status::Ok);
    CHECK(result.sequence == 2);
    const auto replay = vault.invoke_method("method-test", created.handle, initial.object.revision,
                                            9002, "accelerate", args, handler);
    CHECK(replay.status == crisp::wire::Status::Ok && replay.duplicate);
    CHECK(vault.latest_sequence() == 2);
    const auto after = vault.read("method-test", created.handle);
    const auto decoded = crisp::from_value<crisp_example::Motor>(after.object.value);
    CHECK(decoded.rpm() == 350.0);

    const auto stop_handler = registry.method("crisp.example.Motor.v1", "stop");
    const auto conflict = vault.invoke_method("method-test", created.handle, initial.object.revision,
                                              9003, "stop", crisp::Value::null(), stop_handler);
    CHECK(conflict.status == crisp::wire::Status::Conflict);
    CHECK(vault.latest_sequence() == 2);
}


void test_custom_method_runs_outside_store_lock() {
    crisp::TypedVault vault(16, 64, 64);
    auto initial = crisp::Value::custom("test.Counter.v1", {
        {"value", crisp::Value::int64(1)}
    });
    const auto created = vault.create("method-lock", "counter", initial, 9301);
    CHECK(created.status == crisp::wire::Status::Ok);
    const auto snapshot = vault.read("method-lock", created.handle);
    CHECK(snapshot.status == crisp::wire::Status::Ok);

    std::atomic<bool> entered{false};
    std::atomic<bool> release_handler{false};
    crisp::TypedMutationResult method_result;
    const auto handler = [&](const crisp::Value& state, const crisp::Value&) {
        entered.store(true, std::memory_order_release);
        while (!release_handler.load(std::memory_order_acquire)) std::this_thread::yield();
        auto updated = state;
        const auto replacement = crisp::Value::int64(2);
        std::string error;
        if (!crisp::mutate_value(updated, {crisp::PathSegment::key_segment("value")},
                                 crisp::PathMutation::Set, &replacement, error))
            throw std::runtime_error(error);
        return updated;
    };
    std::thread method_thread([&] {
        method_result = vault.invoke_method("method-lock", created.handle, snapshot.object.revision,
            9302, "increment", crisp::Value::null(), handler);
    });

    for (int i = 0; i < 1000 && !entered.load(std::memory_order_acquire); ++i)
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    CHECK(entered.load(std::memory_order_acquire));

    std::atomic<bool> writer_done{false};
    crisp::TypedMutationResult writer_result;
    std::thread writer_thread([&] {
        const auto ten = crisp::Value::int64(10);
        writer_result = vault.mutate("method-lock", created.handle, snapshot.object.revision,
            9303, {crisp::PathSegment::key_segment("value")}, crisp::PathMutation::Set, &ten);
        writer_done.store(true, std::memory_order_release);
    });
    for (int i = 0; i < 100 && !writer_done.load(std::memory_order_acquire); ++i)
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    const bool writer_was_not_blocked = writer_done.load(std::memory_order_acquire);
    release_handler.store(true, std::memory_order_release);
    writer_thread.join();
    method_thread.join();

    CHECK(writer_was_not_blocked);
    CHECK(writer_result.status == crisp::wire::Status::Ok);
    CHECK(method_result.status == crisp::wire::Status::Conflict);
    const auto final = vault.read("method-lock", created.handle);
    CHECK(final.status == crisp::wire::Status::Ok);
    const auto* field = crisp::find_value(final.object.value,
        {crisp::PathSegment::key_segment("value")});
    CHECK(field && field->type == crisp::ValueType::Int64 && field->signed_integer == 10);
}

void test_extended_custom_callables_and_constructors() {
    crisp::CustomTypeRegistry registry;
    crisp_example::register_application_custom_types(registry);
    const auto schema = std::string("crisp.example.Motor.v1");

    const auto descriptor = registry.methods(schema);
    CHECK(descriptor.size() >= 10);
    CHECK(std::any_of(descriptor.begin(), descriptor.end(), [](const auto& method) {
        return method.id == "set_target_int" && method.name == "set_target" && method.argument_types.size() == 1;
    }));
    CHECK(std::any_of(descriptor.begin(), descriptor.end(), [](const auto& method) {
        return method.id == "set_target_float" && method.name == "set_target";
    }));
    CHECK(std::any_of(descriptor.begin(), descriptor.end(), [](const auto& method) {
        return method.id == "power_estimate" && !method.mutates && method.result_type == "float64";
    }));

    const auto constructed = registry.construct(schema, "motor_create", crisp::Value::array({
        crisp::Value::string("constructed-motor"), crisp::Value::float64(100.0),
        crisp::Value::float64(2500.0), crisp::Value::boolean_value(true)}));
    std::string validation_error;
    CHECK(registry.validate_object(constructed, validation_error));
    const auto motor = crisp::from_value<crisp_example::Motor>(constructed);
    CHECK(motor.name() == "constructed-motor" && motor.rpm() == 100.0);

    crisp::TypedVault vault(32, 64, 64);
    const auto created = vault.create("extended-methods", "motor", constructed, 9501);
    CHECK(created.status == crisp::wire::Status::Ok);
    auto current = vault.read("extended-methods", created.handle);
    const auto initial_sequence = vault.latest_sequence();

    const auto query = vault.invoke_method("extended-methods", created.handle, current.object.revision, 9502,
        "power_estimate", crisp::Value::array({}), registry.method(schema, "power_estimate"));
    CHECK(query.status == crisp::wire::Status::Ok && query.object.has_value());
    CHECK(query.method_result && query.method_result->type == crisp::ValueType::Float64);
    CHECK(vault.latest_sequence() == initial_sequence);
    CHECK(query.object && query.object->revision == current.object.revision);

    const auto report = vault.invoke_method("extended-methods", created.handle, current.object.revision, 9503,
        "accelerate_report", crisp::Value::array({crisp::Value::float64(50.0)}),
        registry.method(schema, "accelerate_report"));
    CHECK(report.status == crisp::wire::Status::Ok && report.method_result.has_value());
    CHECK(report.method_result && report.method_result->type == crisp::ValueType::Float64 && report.method_result->floating == 150.0);
    current = vault.read("extended-methods", created.handle);

    const auto integer_overload = vault.invoke_method("extended-methods", created.handle, current.object.revision, 9504,
        "set_target_int", crisp::Value::array({crisp::Value::int64(2000)}),
        registry.method(schema, "set_target_int"));
    CHECK(integer_overload.status == crisp::wire::Status::Ok);
    current = vault.read("extended-methods", created.handle);
    const auto float_overload = vault.invoke_method("extended-methods", created.handle, current.object.revision, 9505,
        "set_target_float", crisp::Value::array({crisp::Value::float64(2100.0)}),
        registry.method(schema, "set_target_float"));
    CHECK(float_overload.status == crisp::wire::Status::Ok);

    const auto static_clamp = registry.static_method(schema, "clamp_target");
    CHECK(static_cast<bool>(static_clamp));
    const auto clamped = static_clamp(crisp::Value::array({crisp::Value::float64(120000.0)}));
    CHECK(clamped.type == crisp::ValueType::Float64 && clamped.floating == 100000.0);

    const auto named_point = registry.construct("crisp.example.NamedGeoPoint.v1", "named_point_create",
        crisp::Value::array({crisp::Value::float64(1.0), crisp::Value::float64(2.0),
                             crisp::Value::float64(3.0), crisp::Value::string("warehouse") }));
    const auto named = crisp::from_value<crisp_example::NamedGeoPoint>(named_point);
    CHECK(named.x == 1.0 && named.y == 2.0 && named.z == 3.0 && named.label == "warehouse");
    const auto named_factory = registry.construct("crisp.example.NamedGeoPoint.v1", "named_point_factory",
        crisp::Value::array({crisp::Value::float64(4.0), crisp::Value::float64(5.0),
                             crisp::Value::float64(6.0), crisp::Value::string("factory") }));
    CHECK(crisp::from_value<crisp_example::NamedGeoPoint>(named_factory).label == "factory");

    const auto point_schema = std::string("crisp.example.GeoPoint.v1");
    const auto point = crisp::to_value(crisp_example::GeoPoint{3.0, 4.0, 0.0});
    const auto promoted = registry.migrate(point_schema, "crisp.example.NamedGeoPoint.v1", point);
    const auto promoted_point = crisp::from_value<crisp_example::NamedGeoPoint>(promoted);
    CHECK(promoted_point.x == 3.0 && promoted_point.y == 4.0 && promoted_point.label == "migrated point");
    const auto distance = registry.method(point_schema, "distance")(point, crisp::Value::array({}));
    CHECK(!distance.mutates && distance.result.type == crisp::ValueType::Float64 && distance.result.floating == 5.0);
    const auto sum = registry.method(point_schema, "operator_add")(point, crisp::Value::array({point}));
    CHECK(!sum.mutates && crisp::from_value<crisp_example::GeoPoint>(sum.result).x == 6.0);
}

void test_custom_method_journal_replay() {
    const auto path = std::filesystem::temp_directory_path() / "crisp-custom-method.wal";
    auto checkpoint = path; checkpoint += ".snapshot";
    std::error_code ec; std::filesystem::remove(path, ec); std::filesystem::remove(checkpoint, ec);
    crisp::CustomTypeRegistry registry; crisp_example::register_application_custom_types(registry);
    const auto initial = crisp::to_value(crisp_example::Motor("persisted", 50.0, 500.0, true));
    std::uint64_t handle{};
    {
        crisp::TypedVault vault(16, 64, 64, path);
        const auto created = vault.create("method-wal", "motor", initial, 9201);
        CHECK(created.status == crisp::wire::Status::Ok); handle = created.handle;
        const auto current = vault.read("method-wal", handle);
        const auto result = vault.invoke_method("method-wal", handle, current.object.revision, 9202,
            "accelerate_report", crisp::Value::array({crisp::Value::float64(75.0)}),
            registry.method("crisp.example.Motor.v1", "accelerate_report"));
        CHECK(result.status == crisp::wire::Status::Ok);
        CHECK(result.method_result && result.method_result->type == crisp::ValueType::Float64);
        CHECK(result.method_result && result.method_result->floating == 125.0);
        CHECK(vault.compact());
    }
    {
        crisp::TypedVault recovered(16, 64, 64, path);
        const auto replay = recovered.invoke_method("method-wal", handle, 1, 9202,
            "accelerate_report", crisp::Value::array({crisp::Value::float64(75.0)}),
            registry.method("crisp.example.Motor.v1", "accelerate_report"));
        CHECK(replay.status == crisp::wire::Status::Ok && replay.duplicate);
        CHECK(replay.method_result && replay.method_result->type == crisp::ValueType::Float64);
        CHECK(replay.method_result && replay.method_result->floating == 125.0);
        CHECK(recovered.latest_sequence() == 2);
        const auto restored = recovered.read("method-wal", handle);
        const auto motor = crisp::from_value<crisp_example::Motor>(restored.object.value);
        CHECK(motor.rpm() == 125.0);
    }
    std::filesystem::remove(path, ec); std::filesystem::remove(checkpoint, ec);
}


void test_decoder_malformed_input_fuzz_smoke() {
    // Deterministic malformed-input corpus. This is a regression smoke test,
    // not a replacement for coverage-guided libFuzzer campaigns.
    std::uint64_t state = 0x9E3779B97F4A7C15ull;
    const auto next_random = [&state]() {
        state ^= state >> 12u;
        state ^= state << 25u;
        state ^= state >> 27u;
        return state * 0x2545F4914F6CDD1Dull;
    };

    for (std::size_t sample = 0; sample < 8192; ++sample) {
        const auto length = static_cast<std::size_t>(next_random() % 513u);
        std::vector<std::uint8_t> bytes(length);
        for (auto& byte : bytes)
            byte = static_cast<std::uint8_t>(next_random() & 0xFFu);

        try {
            (void)crisp::wire::decode(bytes);
        } catch (const std::exception&) {
            // Malformed frames are expected to fail closed.
        }

        try {
            crisp::wire::Reader reader(bytes);
            (void)crisp::read_value(reader);
        } catch (const std::exception&) {
            // Malformed value encodings are expected to fail closed.
        }
    }
}

void test_typed_vault_concurrent_increment_stress() {
    crisp::TypedVault vault(4, 4096, 8192);
    const auto created = vault.create("stress", "counter",
        crisp::Value::record({{"count", crisp::Value::int64(0)}}), 70001);
    CHECK(created.status == crisp::wire::Status::Ok);

    constexpr int thread_count = 8;
    constexpr int increments_per_thread = 100;
    std::atomic<std::uint64_t> next_transaction{71000};
    std::atomic<int> errors{0};
    std::vector<std::thread> workers;
    workers.reserve(thread_count);

    for (int worker = 0; worker < thread_count; ++worker) {
        workers.emplace_back([&] {
            for (int n = 0; n < increments_per_thread; ++n) {
                bool committed = false;
                while (!committed) {
                    const auto current = vault.read("stress", created.handle);
                    if (current.status != crisp::wire::Status::Ok) {
                        ++errors;
                        break;
                    }
                    const auto* count = crisp::find_value(current.object.value,
                        {crisp::PathSegment::key_segment("count")});
                    if (!count || count->type != crisp::ValueType::Int64) {
                        ++errors;
                        break;
                    }
                    const auto replacement = crisp::Value::int64(count->signed_integer + 1);
                    const auto result = vault.mutate("stress", created.handle,
                        current.object.revision, next_transaction.fetch_add(1),
                        {crisp::PathSegment::key_segment("count")},
                        crisp::PathMutation::Set, &replacement);
                    if (result.status == crisp::wire::Status::Ok) {
                        committed = true;
                    } else if (result.status != crisp::wire::Status::Conflict) {
                        ++errors;
                        break;
                    }
                }
            }
        });
    }
    for (auto& worker : workers) worker.join();

    const auto final = vault.read("stress", created.handle);
    CHECK(errors.load() == 0);
    CHECK(final.status == crisp::wire::Status::Ok);
    if (final.status == crisp::wire::Status::Ok) {
        const auto* count = crisp::find_value(final.object.value,
            {crisp::PathSegment::key_segment("count")});
        CHECK(count && count->type == crisp::ValueType::Int64);
        if (count && count->type == crisp::ValueType::Int64)
            CHECK(count->signed_integer == thread_count * increments_per_thread);
        CHECK(final.object.revision == 1u + static_cast<std::uint64_t>(thread_count * increments_per_thread));
    }
}


void test_typed_vault_clean_backup_restore_pair() {
    const auto root = std::filesystem::temp_directory_path() / "crisp-backup-restore-test";
    const auto source_dir = root / "source";
    const auto restore_dir = root / "restored";
    std::error_code ec;
    std::filesystem::remove_all(root, ec);
    std::filesystem::create_directories(source_dir);
    std::filesystem::create_directories(restore_dir);

    const auto source_wal = source_dir / "typed.wal";
    auto source_snapshot = source_wal;
    source_snapshot += ".snapshot";
    const auto restored_wal = restore_dir / "typed.wal";
    auto restored_snapshot = restored_wal;
    restored_snapshot += ".snapshot";

    std::uint64_t handle{};
    {
        crisp::TypedVault vault(16, 128, 128, source_wal);
        const auto created = vault.create("backup", "asset",
            crisp::Value::record({{"state", crisp::Value::string("before")}}), 81001);
        CHECK(created.status == crisp::wire::Status::Ok);
        handle = created.handle;
        CHECK(vault.compact());
        const auto current = vault.read("backup", handle);
        const auto replacement = crisp::Value::string("after-backup-point");
        const auto changed = vault.mutate("backup", handle, current.object.revision, 81002,
            {crisp::PathSegment::key_segment("state")}, crisp::PathMutation::Set, &replacement);
        CHECK(changed.status == crisp::wire::Status::Ok);
    }

    // Copy both persistence files only after the source store has stopped cleanly.
    CHECK(std::filesystem::exists(source_wal));
    CHECK(std::filesystem::exists(source_snapshot));
    std::filesystem::copy_file(source_wal, restored_wal,
        std::filesystem::copy_options::overwrite_existing, ec);
    CHECK(!ec);
    ec.clear();
    std::filesystem::copy_file(source_snapshot, restored_snapshot,
        std::filesystem::copy_options::overwrite_existing, ec);
    CHECK(!ec);

    {
        crisp::TypedVault restored(16, 128, 128, restored_wal);
        const auto read = restored.read("backup", handle);
        CHECK(read.status == crisp::wire::Status::Ok);
        if (read.status == crisp::wire::Status::Ok) {
            const auto* state = crisp::find_value(read.object.value,
                {crisp::PathSegment::key_segment("state")});
            CHECK(state && state->type == crisp::ValueType::String);
            if (state && state->type == crisp::ValueType::String)
                CHECK(state->text == "after-backup-point");
        }
        CHECK(restored.latest_sequence() == 2);
    }

    std::filesystem::remove_all(root, ec);
}

}

int main() {
    test_protocol_roundtrip();
    test_protocol_rejects_corruption();
    test_store_lifecycle_and_cas();
    test_transaction_idempotency();
    test_store_validation_and_capacity();
    test_change_gap_detection();
    test_journal_recovery();
    test_concurrent_compare_and_set();
    test_typed_value_roundtrip();
    test_typed_value_path_mutations();
    test_typed_vault_lifecycle_and_tenant_isolation();
    test_typed_vault_concurrent_revision_conflict();
    test_typed_vault_checkpoint_recovery_and_torn_tail();
    test_typed_checkpoint_rejects_future_revision_and_invalid_tenant_cache();
    test_typed_change_feed_pagination_safe_cursor();
    test_typed_mutation_failure_is_atomic();
    test_typed_snapshot_requires_stable_sequence();
    test_typed_storage_budgets_and_utf8_validation();
    test_cpp_struct_and_class_codecs();
    test_registered_custom_methods_and_idempotent_commit();
    test_extended_custom_callables_and_constructors();
    test_custom_method_journal_replay();
    test_custom_method_runs_outside_store_lock();
    test_decoder_malformed_input_fuzz_smoke();
    test_typed_vault_concurrent_increment_stress();
    test_typed_vault_clean_backup_restore_pair();
    if (failures) {
        std::cerr << failures << " test(s) failed\n";
        return EXIT_FAILURE;
    }
    std::cout << "All CRISP tests passed\n";
    return EXIT_SUCCESS;
}
