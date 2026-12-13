#pragma once

#include <src/error.h>

namespace orion::crypto {

void crypto_test();

// Runs all crypto checks synchronously; returns an error on first failure.
Error run_crypto_tests();
    
} // namespace orion::crypto