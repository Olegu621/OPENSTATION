#include "system/device_profile.hpp"

using namespace openstation;

static_assert(is_station_1("tulip-d1", "23"));
static_assert(!is_station_1("tulip-d1", "28"));
static_assert(!is_station_1("yandexstation_2", "23"));
static_assert(accepts_max_ota("yandexstation_2", "yandexstation_2"));
static_assert(!accepts_max_ota("tulip-d1", "yandexstation_2"));
static_assert(!accepts_max_ota("yandexstation_2", "tulip-d1"));
static_assert(!accepts_max_ota("yandexstation_2", ""));

int main() {}
