#include "custom_types.hpp"

#include <algorithm>
#include <cmath>
#include <stdexcept>

namespace crisp_example {

void scale_point(GeoPoint& point, double factor) {
    if (!std::isfinite(factor) || factor < -1000.0 || factor > 1000.0)
        throw std::invalid_argument("point scale factor outside allowed range");
    point.x *= factor; point.y *= factor; point.z *= factor;
}

double distance_from_origin(const GeoPoint& point) {
    return std::sqrt(point.x * point.x + point.y * point.y + point.z * point.z);
}

double motor_efficiency(const Motor& motor, double load) {
    if (!std::isfinite(load) || load < 0.0 || load > 1.0)
        throw std::invalid_argument("motor load must be between zero and one");
    return std::clamp(1.0 - motor.power_estimate() / 100.0 - load * 0.1, 0.0, 1.0);
}

void register_application_custom_types(crisp::CustomTypeRegistry& registry) {
    registry.register_type(crisp::CustomTypeInfo{
        "crisp.example.GeoPoint.v1", 1, "Three-dimensional point struct",
        {{"x", "float64", true}, {"y", "float64", true}, {"z", "float64", true}}, {}});
    registry.register_member_method<GeoPoint, void, double, double, double>(
        "crisp.example.GeoPoint.v1", "translate", "Translate", "Translate point by dx, dy, dz", &GeoPoint::translate);
    registry.register_function<GeoPoint, void, double>(
        "crisp.example.GeoPoint.v1", "scale", "scale", "Scale coordinates", &scale_point);
    registry.register_const_method<GeoPoint, GeoPoint, const GeoPoint&>(
        "crisp.example.GeoPoint.v1", "operator_add", "operator+", "Add another point", &GeoPoint::operator+);
    registry.register_query_function<GeoPoint, double>(
        "crisp.example.GeoPoint.v1", "distance", "distance_from_origin", "Compute Euclidean distance", &distance_from_origin);

    registry.register_type(crisp::CustomTypeInfo{
        "crisp.example.NamedGeoPoint.v1", 1, "Named point derived from GeoPoint",
        {{"x", "float64", true}, {"y", "float64", true}, {"z", "float64", true}, {"label", "string", true}},
        "crisp.example.GeoPoint.v1"});
    registry.register_constructor<NamedGeoPoint, double, double, double, std::string>(
        "crisp.example.NamedGeoPoint.v1", "named_point_create", "Construct a named 3D point");
    registry.register_constructor_factory<NamedGeoPoint, double, double, double, std::string>(
        "crisp.example.NamedGeoPoint.v1", "named_point_factory", "Build a named 3D point with application validation",
        [](double x, double y, double z, std::string label) {
            if (!std::isfinite(x) || !std::isfinite(y) || !std::isfinite(z) || label.empty())
                throw std::invalid_argument("invalid named point factory input");
            return NamedGeoPoint{x, y, z, std::move(label)};
        });

    registry.register_type(crisp::CustomTypeInfo{
        "crisp.example.Motor.v1", 1, "Motor class with private state and registered operations",
        {{"name", "string", false}, {"rpm", "float64", true},
         {"maximum_rpm", "float64", true}, {"running", "boolean", true}}, {}});
    registry.register_constructor<Motor, std::string, double, double, bool>(
        "crisp.example.Motor.v1", "motor_create", "Construct a motor(name, rpm, maximum_rpm, running)");
    registry.register_member_method<Motor, void, double>(
        "crisp.example.Motor.v1", "accelerate", "accelerate", "Increase RPM", &Motor::accelerate);
    registry.register_member_method<Motor>(
        "crisp.example.Motor.v1", "stop", "Stop motor", &Motor::stop);
    registry.register_member_method<Motor, void, double>(
        "crisp.example.Motor.v1", "set_maximum", "set_maximum_rpm", "Change maximum RPM", &Motor::set_maximum_rpm);
    registry.register_member_method<Motor, double, double>(
        "crisp.example.Motor.v1", "accelerate_report", "accelerate_and_report", "Increase RPM and return new RPM", &Motor::accelerate_and_report);
    registry.register_const_method<Motor, double>(
        "crisp.example.Motor.v1", "get_rpm", "rpm", "Read current RPM", &Motor::rpm);
    registry.register_const_method<Motor, double>(
        "crisp.example.Motor.v1", "power_estimate", "power_estimate", "Calculate estimated power", &Motor::power_estimate);
    registry.register_const_method<Motor, std::string>(
        "crisp.example.Motor.v1", "status_text", "status_text", "Read running status", &Motor::status_text);
    registry.register_member_method<Motor, void, int>(
        "crisp.example.Motor.v1", "set_target_int", "set_target", "Set target RPM from int", static_cast<void (Motor::*)(int)>(&Motor::set_target));
    registry.register_member_method<Motor, void, double>(
        "crisp.example.Motor.v1", "set_target_float", "set_target", "Set target RPM from double", static_cast<void (Motor::*)(double)>(&Motor::set_target));
    registry.register_static_method<double, double>(
        "crisp.example.Motor.v1", "clamp_target", "clamp_target", "Clamp an RPM target", &Motor::clamp_target);
    registry.register_query_function<Motor, double, double>(
        "crisp.example.Motor.v1", "efficiency", "motor_efficiency", "Estimate efficiency at a load", &motor_efficiency);

    registry.register_migration("crisp.example.GeoPoint.v1", "crisp.example.NamedGeoPoint.v1",
        [](const crisp::Value& source) {
            auto fields = source.fields;
            fields.emplace_back("label", crisp::Value::string("migrated point"));
            return crisp::Value::custom("crisp.example.NamedGeoPoint.v1", std::move(fields));
        });
}

} // namespace crisp_example
