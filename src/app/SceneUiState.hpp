#pragma once

namespace rack {
namespace widget {
struct Widget;
}
namespace app {

struct Scene;

/** Binds a Presentation view widget to its owning Scene.
State is stored in a private side table keyed by Scene* (never in public
Scene/Widget layouts), so multiple in-process contexts cannot observe each
other's presentation mode. */
void bindPresentationScene(Scene* scene, widget::Widget* view);
/** Removes the Presentation side-table entry for a Scene (called by ~Scene). */
void unbindPresentationScene(Scene* scene);

/** Binds a Panel Designer view widget to its owning Scene. */
void bindDesignerScene(Scene* scene, widget::Widget* view);
/** Removes the Panel Designer + clipboard side-table entries for a Scene. */
void unbindDesignerScene(Scene* scene);

} // namespace app
} // namespace rack
