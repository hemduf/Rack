#pragma once
#include <app/common.hpp>
#include <widget/OpaqueWidget.hpp>


namespace rack {
namespace app {


struct ScriptPanel : widget::OpaqueWidget {
	struct Internal;
	Internal* internal;
	float panelHeight = 330.f;
	bool resizing = false;

	ScriptPanel();
	~ScriptPanel();

	void step() override;
	void draw(const DrawArgs& args) override;
	void onDragStart(const DragStartEvent& e) override;
	void onDragHover(const DragHoverEvent& e) override;
	void onDragMove(const DragMoveEvent& e) override;
	void onDragEnd(const DragEndEvent& e) override;
	void onHoverScroll(const HoverScrollEvent& e) override;
	void onButton(const ButtonEvent& e) override;
	void onDoubleClick(const DoubleClickEvent& e) override;
	void onSelectKey(const SelectKeyEvent& e) override;

	void showTab(int tab);
	void toggle();
	void openScript(const std::string& name, bool builtin = false);
	/** Switch to the Editor tab editing a script-authored panel/presentation source in place. */
	void openPanelSource(bool presentation, int64_t subpatchId);
	/** Synchronize the editor with externally modified presentation/panel/file scripts.
	When allowBind is true, an untouched untitled editor can bind to the loaded
	presentation or first attached script. */
	void syncEditorFromDocument(bool allowBind);
	bool applyPanelScript();
	void runEditor();
	void saveEditor(const std::string& name = "");
	void refreshLibrary();
	void refreshApi();
	bool handleListKey(const SelectKeyEvent& e);
	void insertApiSelection();
	bool copyConsoleOutput(bool all, bool fallbackToAll);
	bool consolePosFromMouse(const math::Vec& pos, int* line, int* col);
};


PRIVATE widget::Widget* createScriptPanel();
PRIVATE bool scriptPanelIsVisible();
PRIVATE void scriptPanelToggle();
PRIVATE void scriptPanelShow();
PRIVATE void scriptPanelShowTab(int tab);
PRIVATE float scriptPanelHeight();
PRIVATE void scriptPanelSetHeight(float height);
PRIVATE void scriptPanelOpenScript(const std::string& name);
/** Opens the script editor on a script-authored panel/presentation source. */
PRIVATE void scriptPanelOpenPanelSource(bool presentation, int64_t subpatchId);


} // namespace app
} // namespace rack
