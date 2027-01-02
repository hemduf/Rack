#pragma once
#include <app/common.hpp>
#include <string>


namespace rack {
namespace widget {
struct Widget;
} // namespace widget
namespace app {


/** Creates the non-modal toast overlay owned by Scene. */
PRIVATE widget::Widget* createToastWidget();
/** Shows a short status message. When undoActionName is non-empty and still the
top undo history action, the toast shows an Undo button.
*/
PRIVATE void toastShow(const std::string& message, const std::string& undoActionName = "");
PRIVATE void toastDismiss();


} // namespace app
} // namespace rack
