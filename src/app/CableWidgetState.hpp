#pragma once
#include <cstdint>
#include <vector>


namespace rack {
namespace app {


struct CableWidget;


/** Virtual ports auto-created at subpatch boundaries for this cable.
Stored in CableWidget::Internal to keep the public CableWidget layout stable.
Returns NULL if the cable widget is NULL.
*/
const std::vector<int64_t>* getCableAutoVirtualPortIds(const CableWidget* cw);


} // namespace app
} // namespace rack
