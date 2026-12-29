#include "custom_types.hpp"
#include "crisp/client.hpp"

#include <algorithm>
#include <cstdlib>
#include <iomanip>
#include <iostream>
#include <string>

int main(int argc, char** argv) {
    try {
        const std::string host = argc > 1 ? argv[1] : "127.0.0.1";
        const auto port = static_cast<std::uint16_t>(argc > 2 ? std::stoul(argv[2]) : 9080);
        const char* token = std::getenv("CRISP_API_TOKEN");
        crisp::CrispClient client(host, port, token ? token : "");

        crisp_example::Motor motor("demo-motor", 500.0, 3000.0, true);
        const auto created = client.create_object("Motor class example", motor);
        if (created.status != crisp::wire::Status::Ok) throw std::runtime_error("could not create Motor object");
        auto motor_proxy = crisp::RemoteObject<crisp_example::Motor>::open(client, created.handle);
        if (!motor_proxy) throw std::runtime_error("could not open typed Motor proxy");
        const auto methods = client.list_custom_methods("crisp.example.Motor.v1");
        if (methods.size() < 3) throw std::runtime_error("Motor methods were not registered by the server");
        const auto accelerated = motor_proxy->invoke("accelerate",
            crisp::Value::array({crisp::Value::float64(250.0)}));
        if (accelerated.status != crisp::wire::Status::Ok) throw std::runtime_error("Motor::accelerate invocation failed");
        if (motor_proxy->get().rpm() != 750.0 || !motor_proxy->get().running())
            throw std::runtime_error("Motor state after accelerate was incorrect");

        const auto stopped = motor_proxy->invoke("stop");
        if (stopped.status != crisp::wire::Status::Ok) throw std::runtime_error("Motor::stop invocation failed");
        if (motor_proxy->get().rpm() != 0.0 || motor_proxy->get().running())
            throw std::runtime_error("Motor state after stop was incorrect");

        const auto name_edit = motor_proxy->set({crisp::PathSegment::key_segment("name")},
                                                 crisp::Value::string("unauthorized-change"));
        if (name_edit.status != crisp::wire::Status::Invalid)
            throw std::runtime_error("read-only Motor field was editable through generic path mutation");

        crisp_example::GeoPoint point{1.0, 2.0, 3.0};
        const auto point_created = client.create_object("GeoPoint struct example", point);
        if (point_created.status != crisp::wire::Status::Ok) throw std::runtime_error("could not create GeoPoint object");
        auto point_view = client.read_value(point_created.handle);
        const auto translated = client.invoke_custom_method(point_created.handle, point_view.object.revision,
            "translate", crisp::Value::array({crisp::Value::float64(1.0),
                                               crisp::Value::float64(1.0),
                                               crisp::Value::float64(1.0)}));
        if (translated.mutation.status != crisp::wire::Status::Ok || !translated.object)
            throw std::runtime_error("GeoPoint::translate invocation failed");
        const auto point_decoded = crisp::from_value<crisp_example::GeoPoint>(translated.object->value);
        if (point_decoded.x != 2.0 || point_decoded.y != 3.0 || point_decoded.z != 4.0)
            throw std::runtime_error("GeoPoint struct state after translate was incorrect");
        const auto scaled = client.invoke_custom_method(point_created.handle, translated.object->revision,
            "scale", crisp::Value::array({crisp::Value::float64(2.0)}));
        if (scaled.mutation.status != crisp::wire::Status::Ok || !scaled.object)
            throw std::runtime_error("GeoPoint free function invocation failed");
        const auto scaled_point = crisp::from_value<crisp_example::GeoPoint>(scaled.object->value);
        if (scaled_point.x != 4.0 || scaled_point.y != 6.0 || scaled_point.z != 8.0)
            throw std::runtime_error("GeoPoint state after free function scale was incorrect");
        const auto invalid_scale = client.invoke_custom_method(point_created.handle, scaled.object->revision,
            "scale", crisp::Value::array({crisp::Value::float64(2000.0)}));
        if (invalid_scale.mutation.status != crisp::wire::Status::Invalid)
            throw std::runtime_error("invalid free-function argument was not rejected");
        const auto point_after_rejection = client.read_value(point_created.handle);
        const auto unchanged_point = crisp::from_value<crisp_example::GeoPoint>(point_after_rejection.object.value);
        if (unchanged_point.x != 4.0 || unchanged_point.y != 6.0 || unchanged_point.z != 8.0)
            throw std::runtime_error("failed custom function partially modified the stored object");

        // Extended 0.5 API: constructor factories, query results, non-void
        // mutators, overload identities, static methods and operator adapters.
        const auto motor_schema = std::string("crisp.example.Motor.v1");
        const auto schema_info = client.describe_custom_schema(motor_schema);
        if (schema_info.constructors.empty() || schema_info.methods.size() < 10 || !schema_info.type ||
            schema_info.type->fields.size() != 4 || schema_info.type->fields.front().writable)
            throw std::runtime_error("extended custom schema catalogue is incomplete");
        const auto constructed = client.construct_custom_object("factory motor", motor_schema, "motor_create",
            crisp::Value::array({crisp::Value::string("factory-motor"), crisp::Value::float64(200.0),
                                 crisp::Value::float64(2400.0), crisp::Value::boolean_value(true)}));
        if (constructed.status != crisp::wire::Status::Ok)
            throw std::runtime_error("registered constructor factory failed");
        auto factory_view = client.read_value(constructed.handle);
        auto factory_proxy = crisp::RemoteObject<crisp_example::Motor>::open(client, constructed.handle);
        if (!factory_proxy) throw std::runtime_error("could not open constructor-created Motor proxy");
        const auto rpm_query = factory_proxy->call<double>("get_rpm");
        if (!rpm_query || *rpm_query != 200.0 || factory_proxy->revision() != factory_view.object.revision)
            throw std::runtime_error("typed const query method did not return the current RPM");
        const auto accelerate_report = factory_proxy->call<double>("accelerate_report", 35.0);
        if (!accelerate_report || *accelerate_report != 235.0 || factory_proxy->get().rpm() != 235.0)
            throw std::runtime_error("typed non-void mutating member method failed");
        const auto overloaded = factory_proxy->invoke_v2("set_target_int", 2600);
        if (overloaded.status != crisp::wire::Status::Ok || factory_proxy->get().maximum_rpm() != 2600.0)
            throw std::runtime_error("integer overload dispatch failed");
        const auto static_result = client.invoke_custom_static(motor_schema, "clamp_target",
            crisp::Value::array({crisp::Value::float64(120000.0)}));
        if (static_result.type != crisp::ValueType::Float64 || static_result.floating != 100000.0)
            throw std::runtime_error("static custom method failed");

        const crisp_example::GeoPoint other{1.0, 2.0, 3.0};
        auto point_proxy = crisp::RemoteObject<crisp_example::GeoPoint>::open(client, point_created.handle);
        if (!point_proxy) throw std::runtime_error("could not open GeoPoint proxy");
        const auto sum = point_proxy->call<crisp_example::GeoPoint>("operator_add", other);
        if (!sum || sum->x != 5.0 || sum->y != 8.0 || sum->z != 11.0)
            throw std::runtime_error("registered operator+ return value failed");
        const auto distance = point_proxy->call<double>("distance");
        if (!distance || *distance < 10.0)
            throw std::runtime_error("registered const free-function query failed");

        const auto named = client.construct_custom_object("named point", "crisp.example.NamedGeoPoint.v1", "named_point_create",
            crisp::Value::array({crisp::Value::float64(1.0), crisp::Value::float64(2.0),
                                 crisp::Value::float64(3.0), crisp::Value::string("warehouse")}));
        if (named.status != crisp::wire::Status::Ok) throw std::runtime_error("derived object constructor failed");
        crisp::TypedObjectView named_view;
        const auto decoded_named = client.decode_object<crisp_example::NamedGeoPoint>(named.handle, &named_view);
        if (!decoded_named || decoded_named->label != "warehouse" || decoded_named->z != 3.0)
            throw std::runtime_error("derived struct codec round-trip failed");
        const auto derived_schema = client.describe_custom_schema("crisp.example.NamedGeoPoint.v1");
        if (!derived_schema.type || derived_schema.type->base_schema != "crisp.example.GeoPoint.v1")
            throw std::runtime_error("inheritance-aware schema metadata failed");
        const auto source_schema = client.describe_custom_schema("crisp.example.GeoPoint.v1");
        if (std::find(source_schema.migration_targets.begin(), source_schema.migration_targets.end(),
                      "crisp.example.NamedGeoPoint.v1") == source_schema.migration_targets.end())
            throw std::runtime_error("registered schema migration was not advertised");
        const auto migratable = client.create_object("migration source", crisp_example::GeoPoint{9.0, 8.0, 7.0});
        if (migratable.status != crisp::wire::Status::Ok) throw std::runtime_error("migration source creation failed");
        const auto migratable_view = client.read_value(migratable.handle);
        constexpr std::uint64_t migration_transaction = 0x43524953504D4947ull;
        const auto migration = client.migrate_custom_object(migratable.handle, migratable_view.object.revision,
            "crisp.example.NamedGeoPoint.v1", migration_transaction);
        if (migration.status != crisp::wire::Status::Ok || migration.duplicate)
            throw std::runtime_error("registered schema migration failed");
        const auto migration_retry = client.migrate_custom_object(migratable.handle, migratable_view.object.revision,
            "crisp.example.NamedGeoPoint.v1", migration_transaction);
        if (migration_retry.status != crisp::wire::Status::Ok || !migration_retry.duplicate ||
            migration_retry.sequence != migration.sequence)
            throw std::runtime_error("schema migration retry was not idempotent");
        const auto migrated_value = client.read_value(migratable.handle);
        if (migrated_value.object.revision != migration.sequence)
            throw std::runtime_error("idempotent migration retry created an extra revision");
        const auto migrated_point = crisp::from_value<crisp_example::NamedGeoPoint>(migrated_value.object.value);
        if (migrated_point.x != 9.0 || migrated_point.label != "migrated point")
            throw std::runtime_error("schema migration produced an incorrect target object");

        std::cout << "custom object integration passed\n"
                  << "Motor class: accelerate(250) -> 750 rpm; stop() -> 0 rpm\n"
                  << "GeoPoint struct: translate(1,1,1) -> (2,3,4)\n"
                  << "GeoPoint free function: scale(2) -> (4,6,8)\n"
                  << "Invalid scale rejected without partial mutation\n"
                  << "Extended API: factories, typed query/mutation returns, overloads, static call\n"
                  << "Operator adapter: GeoPoint operator+ returned typed GeoPoint\n"
                  << "Derived schema: NamedGeoPoint codec, constructor, and base metadata\n"
                  << "Schema evolution: explicit/idempotent GeoPoint → NamedGeoPoint migration\n"
                  << "Registered Motor methods: " << methods.size() << "\n";
        return EXIT_SUCCESS;
    } catch (const std::exception& error) {
        std::cerr << "custom object demo failed: " << error.what() << '\n';
        return EXIT_FAILURE;
    }
}
