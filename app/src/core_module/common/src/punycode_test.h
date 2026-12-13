#pragma once

#include <src/error.h>

namespace orion::punycode {

void punycode_test();

// Runs all punycode checks synchronously; returns an error on first failure.
Error run_punycode_tests();

} // namespace orion::punycode