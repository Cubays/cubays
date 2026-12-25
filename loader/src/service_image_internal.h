#pragma once
// The pictures of "cubays.exp.image" for the core's other services (service_backdrop.cpp). UI thread.
#include <string>
#include "service_image_store.h"

namespace cucu::service {

// The picture `id` of the mod `owner`, whatever its state; null: it holds none by that number. Good until imageGone.
const image::Item* imageOf(const std::string& owner, uint64_t id);
// service_backdrop.cpp: the picture is gone, by its mod or with it.
void imageGone(uint64_t id);

} // namespace cucu::service
