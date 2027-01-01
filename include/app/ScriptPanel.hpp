#pragma once
#include <app/common.hpp>
#include <app/CodeEditorModel.hpp>
#include <app/ScriptRuntime.hpp>
#include <jansson.h>
#include <widget/OpaqueWidget.hpp>
#include <string>
#include <vector>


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
	bool confirmDiscardChanges();
	bool confirmQuit();
	void saveDraft();
	void loadDraft();
	void clearDraft();
	void jumpToLocation(int line, int col);
	void jumpToDiagnostic(int index);
	void snapshotActiveBuffer(bool copyHistory = true);
	void restoreActiveBuffer();
	void switchBuffer(int index);
	void closeBuffer(int index);
	void syncDraft();
	bool confirmDiscardBuffer(int index);
	bool anyDirtyBuffers();
	void reloadActiveEditor();
	void debugStartOrContinue();
	void debugResume(doc::DebugResumeMode mode);
	void debugStop();
	void checkEditor();
	void openFind(bool replaceMode);
	void closeFind();
	void updateFindSearch();
	void openPalette(const std::string& initial = "");
	void closePalette();
	void rebuildPalette();
	void executePaletteRow(int index);
	void openGoToLine();
	void createNewEditor();
	std::vector<editor::CompletionItem> completionItemsFor(const editor::CompletionContext& ctx);
	std::string hoverDocFor(const std::string& word);
	std::string signatureHelpFor(const std::string& name, int argIndex);
	/** Synchronize the editor with externally modified presentation/panel/file scripts.
	When allowBind is true, an untouched untitled editor can bind to the loaded
	presentation or first attached script. */
	void syncEditorFromDocument(bool allowBind);
	bool applyPanelScript();
	void runEditor();
	void saveEditor(const std::string& name = "");
	void refreshLibrary();
	void refreshApi();
	void reloadApi();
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
PRIVATE void scriptPanelHide();
PRIVATE int scriptPanelTab();
PRIVATE std::string scriptPanelTabName(int tab);
PRIVATE float scriptPanelHeight();
PRIVATE void scriptPanelSetHeight(float height);
PRIVATE void scriptPanelOpenScript(const std::string& name);
/** Opens the script editor on a script-authored panel/presentation source. */
PRIVATE void scriptPanelOpenPanelSource(bool presentation, int64_t subpatchId);
/** Returns a new JSON reference with the active editor buffer, tabs and diagnostics, or NULL. */
PRIVATE bool scriptPanelConfirmQuit();
PRIVATE json_t* scriptPanelEditorStateJson();
/** Returns diagnostics/status/cursor without the full editor text. */
PRIVATE json_t* scriptPanelEditorDiagnosticsJson();
/** Returns the active buffer source and logical filename. */
PRIVATE bool scriptPanelEditorSource(std::string* source, std::string* filename, bool* panel);
/** Replaces the active buffer text (undoable). */
PRIVATE bool scriptPanelEditorApplyText(const std::string& source);
/** Saves the active editor buffer (script file) or applies a panel/presentation source. */
PRIVATE bool scriptPanelEditorSave(const std::string& name, std::string* statusOut, bool* errorOut);


} // namespace app
} // namespace rack
