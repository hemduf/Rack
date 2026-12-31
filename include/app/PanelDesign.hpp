#pragma once
#include <jansson.h>
#include <string>


namespace rack {
namespace app {
namespace paneldesign {


/** Creates a new empty panel design (version 1). */
json_t* createDefault(bool presentation, int hp = 12, double canvasWidth = 1024.0, double canvasHeight = 720.0);

/** Validates a design object and returns false with an error message when invalid. */
bool validate(json_t* design, bool presentation, int hpFallback, std::string* error);

/** Generates deterministic AngelScript buildPanel(Panel@ p) source from a design. */
std::string generateScript(json_t* design, bool presentation);

/** Applies a granular design operation (used by the designer, scripting and MCP). */
bool applyOperation(json_t* design, bool presentation, int hpFallback, const std::string& op, json_t* args,
                    json_t** resultOut, std::string* error);

/** Finds a component by name; returns NULL when missing. */
json_t* findComponent(json_t* design, const std::string& name, int* viewIndexOut = NULL, int* componentIndexOut = NULL);

/** Finds a macro by name; returns NULL when missing. */
json_t* findMacro(json_t* design, const std::string& name, int* indexOut = NULL);

/** Serializes a design to compact JSON text. */
std::string serialize(json_t* design);


} // namespace paneldesign
} // namespace app
} // namespace rack
