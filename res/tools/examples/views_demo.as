// Views demo — a group/presentation panel with two pages and view management.
//
// Attach it to a group with: group.setPanel("views_demo.as")
// or open it as a root presentation with:
//   rack.setPresentation("views_demo.as");
// The panel builds two views, duplicates the second one, reorders it and wires
// navigation buttons with Component.viewTarget.

void buildPanel(Panel@ p) {
    p.hp = 16;
    p.title = "Views Demo";
    p.background = "#141821";
    p.accent = "#4f8cff";

    p.addView("Main");
    p.addView("Second");
    p.duplicateView("Second", "Third");
    p.moveView("Third", 1);

    p.setView("Main");
    p.addLabel("MAIN VIEW", 16, 18, 14, "#f0f0f0");
    p.addLabel("Components belong to the active build view.", 16, 42, 9, "#9aa4b2");
    Component@ toSecond = p.addButton("Open Second", 16, 80, 110, 28);
    if (toSecond !is null)
        toSecond.viewTarget = "Second";

    p.setView("Second");
    p.addLabel("SECOND VIEW", 16, 18, 14, "#f0f0f0");
    Component@ toThird = p.addButton("Open Third", 16, 80, 110, 28);
    if (toThird !is null)
        toThird.viewTarget = "Third";
    Component@ back = p.addButton("Back to Main", 16, 116, 110, 28);
    if (back !is null)
        back.viewTarget = "Main";

    p.setView("Third");
    p.addLabel("THIRD VIEW", 16, 18, 14, "#f0f0f0");
    p.addLabel("Duplicated from Second and moved after Main.", 16, 42, 9, "#9aa4b2");
    Component@ home = p.addButton("Home", 16, 80, 110, 28);
    if (home !is null)
        home.viewTarget = "Main";

    p.setView(p.viewCount > 0 ? p.viewAt(0) : "");
}
