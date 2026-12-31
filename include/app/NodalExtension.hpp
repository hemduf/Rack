#pragma once
#include <common.hpp>
#include <nanovg.h>


namespace rack {


namespace widget {
struct Widget;
}


namespace engine {
struct Module;
}


namespace app {


struct ModuleWidget;


/** Optional, ABI-safe extension for the Nodal view.
Plugins register this from their init() function to customize their nodal card:
- a custom mini-view drawing callback,
- the preferred card size in discrete grid units (0 = automatic),
- an optional custom inspector widget.

The extension is versioned with `structSize` and `abiVersion` and is copied by
libRack. Future versions will only append fields at the end.
*/
struct NodalExtension {
	/** Set to sizeof(NodalExtension). */
	uint32_t structSize;
	/** Currently 1. */
	uint32_t abiVersion;
	void* userData;
	/** Draws the module's mini-view in local coordinates (0, 0)-(width, height). */
	void (*drawMiniView)(NVGcontext* vg, float width, float height, engine::Module* module, void* userData);
	/** Preferred nodal width in grid units. Return 0 for automatic. */
	int (*getWidthUnits)(engine::Module* module, void* userData);
	/** Preferred nodal height in grid units. Return 0 for automatic. */
	int (*getHeightUnits)(engine::Module* module, void* userData);
	/** Optional custom inspector widget, owned by libRack. Return NULL for the generic inspector. */
	widget::Widget* (*createInspector)(ModuleWidget* moduleWidget, void* userData);
};


/** Registers a nodal extension for a plugin/model slug pair.
Returns false if the extension is invalid.
*/
bool registerNodalExtension(const char* pluginSlug, const char* modelSlug, const NodalExtension* extension);


} // namespace app
} // namespace rack
