#pragma once

#include "crisp/custom.hpp"
#include "crisp/custom_registry.hpp"

#include <string>
#include <algorithm>
#include <stdexcept>

namespace crisp_example {

struct GeoPoint {
    double x{};
    double y{};
    double z{};

    GeoPoint() = default;
    GeoPoint(double px, double py, double pz) : x(px), y(py), z(pz) {}

    void translate(double dx, double dy, double dz) {
        x += dx;
        y += dy;
        z += dz;
    }
    GeoPoint operator+(const GeoPoint& other) const {
        return GeoPoint{x + other.x, y + other.y, z + other.z};
    }
};

struct NamedGeoPoint : GeoPoint {
    std::string label;
    NamedGeoPoint() = default;
    NamedGeoPoint(double x, double y, double z, std::string text)
        : GeoPoint(x, y, z), label(std::move(text)) {}
};

void scale_point(GeoPoint& point, double factor);
double distance_from_origin(const GeoPoint& point);

class Motor;
double motor_efficiency(const Motor& motor, double load);

class Motor {
public:
    Motor() = default;
    Motor(std::string name, double rpm, double maximum_rpm, bool running)
        : name_(std::move(name)), rpm_(rpm), maximum_rpm_(maximum_rpm), running_(running) {
        if (maximum_rpm_ < 0.0 || rpm_ < 0.0 || rpm_ > maximum_rpm_)
            throw std::invalid_argument("invalid motor speed");
    }

    const std::string& name() const noexcept { return name_; }
    double rpm() const noexcept { return rpm_; }
    double maximum_rpm() const noexcept { return maximum_rpm_; }
    bool running() const noexcept { return running_; }

    void accelerate(double amount) {
        if (amount < 0.0 || amount > 10000.0) throw std::invalid_argument("acceleration outside allowed range");
        running_ = true;
        rpm_ = std::min(maximum_rpm_, rpm_ + amount);
    }
    void stop() { rpm_ = 0.0; running_ = false; }
    void set_maximum_rpm(double value) {
        if (!(value > 0.0) || value > 100000.0 || value < rpm_)
            throw std::invalid_argument("new maximum RPM is invalid");
        maximum_rpm_ = value;
    }
    double accelerate_and_report(double amount) { accelerate(amount); return rpm_; }
    double power_estimate() const { return rpm_ * 0.0007355; }
    std::string status_text() const { return running_ ? "running" : "stopped"; }
    void set_target(int value) { set_maximum_rpm(static_cast<double>(value)); }
    void set_target(double value) { set_maximum_rpm(value); }
    static double clamp_target(double value) { return std::clamp(value, 0.0, 100000.0); }

    // Used only by the explicit codec adapter to reconstruct the class.
    void restore(std::string name, double rpm, double maximum_rpm, bool running) {
        Motor restored(std::move(name), rpm, maximum_rpm, running);
        *this = std::move(restored);
    }

private:
    std::string name_{"motor"};
    double rpm_{};
    double maximum_rpm_{3000.0};
    bool running_{};
};

} // namespace crisp_example

CRISP_DEFINE_STRUCT(crisp_example::GeoPoint, "crisp.example.GeoPoint.v1",
    CRISP_MEMBER(crisp_example::GeoPoint, x),
    CRISP_MEMBER(crisp_example::GeoPoint, y),
    CRISP_MEMBER(crisp_example::GeoPoint, z));

CRISP_DEFINE_DERIVED_STRUCT(crisp_example::NamedGeoPoint, crisp_example::GeoPoint,
    "crisp.example.NamedGeoPoint.v1",
    CRISP_MEMBER(crisp_example::NamedGeoPoint, label));

template <>
struct crisp::Codec<crisp_example::Motor> {
    static constexpr std::string_view schema = "crisp.example.Motor.v1";
    static constexpr std::uint32_t schema_version = 1;

    static crisp::Value encode(const crisp_example::Motor& value) {
        return crisp::Value::custom(std::string(schema), {
            {"name", crisp::to_value(value.name())},
            {"rpm", crisp::to_value(value.rpm())},
            {"maximum_rpm", crisp::to_value(value.maximum_rpm())},
            {"running", crisp::to_value(value.running())}
        });
    }
    static crisp_example::Motor decode(const crisp::Value& value) {
        if (value.type != crisp::ValueType::Custom || value.schema != schema)
            throw crisp::wire::DecodeError("Motor schema mismatch");
        const auto* name = crisp::find_value(value, {crisp::PathSegment::key_segment("name")});
        const auto* rpm = crisp::find_value(value, {crisp::PathSegment::key_segment("rpm")});
        const auto* maximum = crisp::find_value(value, {crisp::PathSegment::key_segment("maximum_rpm")});
        const auto* running = crisp::find_value(value, {crisp::PathSegment::key_segment("running")});
        if (!name || !rpm || !maximum || !running) throw crisp::wire::DecodeError("Motor is missing a required field");
        return crisp_example::Motor(crisp::from_value<std::string>(*name), crisp::from_value<double>(*rpm),
                                    crisp::from_value<double>(*maximum), crisp::from_value<bool>(*running));
    }
};

namespace crisp_example { void register_application_custom_types(crisp::CustomTypeRegistry& registry); }
