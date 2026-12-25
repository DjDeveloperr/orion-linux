#pragma once

#include <core/password_storage.h>

namespace orion {

PasswordStorage* app_password_storage();
void invalidate_icp_password_cache();

} // namespace orion
