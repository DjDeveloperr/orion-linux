#define ENABLE_VERBOSE_LOGS 0

#include "enum_reflect.h"
#include <iostream>
#include <cassert>
#include <src/log.h>

namespace orion::enum_reflect {

// Define an enum
enum class HttpStatus {
    OK,
    NotFound,
    Unauthorized,
    ServerError
};

const auto& handler = REGISTER_ENUM(HttpStatus,
     ENUM_ENTRY(HttpStatus::OK)
    , ENUM_ENTRY(HttpStatus::NotFound)
    , ENUM_ENTRY(HttpStatus::Unauthorized)
    , ENUM_ENTRY(HttpStatus::ServerError)
);

// ============================================================================
// Usage Examples
// ============================================================================

int
enum_reflect_test()
{
    using namespace orion::enum_reflect;
 
    // 1. runtime enum to string
    
    auto status_ok_str = handler.to_string(HttpStatus::ServerError);
    if (!status_ok_str || status_ok_str.value() != "ServerError") {
        orion::log_error("enum_reflect_test: to_string(ServerError) failed");
        return 1;
    }
    orion::log_verbose("Runtime ServerError: %s", std::string(status_ok_str.value()).c_str());

    // 2. runtime string to enum

    auto status_from_str = handler.from_string("ServerError");
    if (!status_from_str || status_from_str.value() != HttpStatus::ServerError) {
        orion::log_error("enum_reflect_test: from_string(\"ServerError\") failed");
        return 1;
    }
    orion::log_verbose("String 'ServerError' -> HttpStatus::ServerError");

    // 3. Invalid string returns std::nullopt
    auto invalid_status = handler.from_string("InvalidStatus");
    if (invalid_status) {
        orion::log_error("enum_reflect_test: from_string(\"InvalidStatus\") should be std::nullopt");
        return 1;
    }
    orion::log_verbose("String 'InvalidStatus' -> std::nullopt");

    // ========================================================================
    // 4. Loop through all enum values and their names (runtime)
    // ========================================================================
    // Access the reflection table to iterate through all enum values
    
    orion::log_verbose("All registered HTTP status codes:");
    size_t count = 0;
    for (const auto& [name, value] : handler.values()) {
        orion::log_verbose("  %s", std::string(name).c_str());
        ++count;
    }
    if (count != 4) {
        orion::log_error("enum_reflect_test: expected 4 registered values, got %zu", count);
        return 1;
    }

    return 0;
}

} // namespace orion::enum_reflect
