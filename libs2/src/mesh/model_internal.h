// SPDX-License-Identifier: MIT
#pragma once

#include <libs2/s2_model.h>
#include <libs2/s2_resource.h>

namespace s2::model_internal {

// Returns the resource retained by a model handle. Internal use only:
// cross-module access for the animation module.
s2_resource* resource_of(s2_model* model);

} // namespace s2::model_internal
