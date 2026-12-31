#pragma once
#include <app/common.hpp>
#include <widget/Widget.hpp>

#include <vector>


namespace rack {
namespace plugin {
struct Model;
}
namespace app {


PRIVATE void browserInit();
PRIVATE widget::Widget* browserCreate();
/** Loads or renders a module preview image (RGBA, premultiplied, top-down). */
PRIVATE bool getModulePreviewPixels(plugin::Model* model, int* width, int* height, std::vector<uint8_t>* pixels);


} // namespace app
} // namespace rack
