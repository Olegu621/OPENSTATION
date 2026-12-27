#include "assistant/gemini_location.hpp"
#ifdef NDEBUG
#undef NDEBUG
#endif
#include <cassert>

int main() {
    using openstation::gemini_location_rejected;
    for (const char* reason : {
             "User location is not supported for the API use.",
             "User country is not supported", "unsupported region", "unsupported_country_region_territory",
             "Gemini API is NOT available in your country!",
             R"({"error":{"message":"Gemini is unavailable in this region."}})",
             "close_1008: user location not supported"})
        assert(gemini_location_rejected(reason));
    for (const char* reason : {
             "", "1007", "code=1006", "code=1007: invalid payload",
             "Service UNAVAILABLE", "Location header is missing", "UNAVAILABLE: model does not exist",
             "Invalid argument: unknown field location", "region location country",
             "Proactivity not supported for this model", "Quota exceeded for region",
             "The Gemini API free tier is not available in your country.",
             "FREE_TIER_NOT_AVAILABLE: User location is not supported",
             "API key is restricted to this country", "Billing unavailable in your country",
             "API key not supported in this region"})
        assert(!gemini_location_rejected(reason));
}
