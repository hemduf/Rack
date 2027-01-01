#pragma once
#include <app/common.hpp>
#include <jansson.h>
#include <string>


namespace rack {
namespace app {

namespace doc {
struct Document;
}

namespace uinav {


/** Returns a new JSON reference describing the current top-level interface,
 * workspace state and available interfaces. */
PRIVATE json_t* stateJson(doc::Document* document);
/** Returns `{current, count, interfaces:[...]}` with a new reference. */
PRIVATE json_t* listJson(doc::Document* document);
/** Navigates to an interface id/alias, or `next`/`prev`. Consumes no args.
 * On success writes a new state JSON reference (with ok/requested) to resultJ.
 */
PRIVATE bool navigate(doc::Document* document, json_t* args, json_t** resultJ, std::string* error);
/** Captures only the VCV Rack window framebuffer as PNG. When path is non-empty
 * and allowPathWrite is true, also saves the PNG there. Returns a new JSON ref.
 */
PRIVATE bool screenshot(doc::Document* document, const std::string& path, bool includeData,
                        bool allowPathWrite, json_t** resultJ, std::string* error);


} // namespace uinav
} // namespace app
} // namespace rack
