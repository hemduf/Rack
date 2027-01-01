#include <settings.hpp>

#include <cstdio>


/** ABI fixture: precompiled plugins may reference the exported settings::* globals.
This test compiles against the public header and links against libRack to ensure
those symbols remain exported. */
int main() {
	volatile bool invertZoom = rack::settings::invertZoom;
	volatile bool mouseWheelZoom = rack::settings::mouseWheelZoom;
	std::printf("ABI settings globals ok: invertZoom=%d mouseWheelZoom=%d\n",
	            (int) invertZoom, (int) mouseWheelZoom);
	return 0;
}
