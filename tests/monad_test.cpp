#include "../src/engine/Monad.hpp"
#include <history.hpp>
#include <engine/Engine.hpp>
#include <engine/Module.hpp>
#include <engine/ParamQuantity.hpp>
#include <plugin.hpp>
#include <plugin/Plugin.hpp>
#include <plugin/Model.hpp>
#include <context.hpp>
#include <asset.hpp>
#include <settings.hpp>
#include <system.hpp>
#include <string.hpp>

#include <jansson.h>

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <limits.h>
#include <string>
#include <unistd.h>


using namespace rack;


static int failures = 0;
static plugin::Model* testModel = NULL;
static plugin::Model* otherModel = NULL;


static void check(bool condition, const char* message) {
	if (!condition) {
		std::fprintf(stderr, "FAIL: %s\n", message);
		failures++;
	}
}


struct TestModule : engine::Module {
	int counter = 0;

	TestModule() {
		config(2, 0, 2, 0);
		configParam(0, 0.f, 10.f, 0.f, "Value");
		configParam(1, 0.f, 10.f, 0.f, "Snapped");
		getParamQuantity(1)->snapEnabled = true;
		getParamQuantity(0)->smoothEnabled = true;
		configOutput(0, "Out 0");
		configOutput(1, "Out 1");
	}

	void process(const ProcessArgs&) override {
		float value = (float) (counter % 1000) + params[0].getValue();
		outputs[0].setVoltage(value, 0);
		outputs[0].setVoltage(value + 0.5f, 1);
		outputs[1].setVoltage(value + 1.f, 0);
		counter++;
	}
};


struct TestModel : plugin::Model {
	engine::Module* createModule() override {
		TestModule* module = new TestModule;
		module->model = this;
		return module;
	}
	app::ModuleWidget* createModuleWidget(engine::Module*) override {
		return NULL;
	}
};


struct TestEnv {
	Context* ctx;
	engine::Engine* engine;

	TestEnv() {
		ctx = new Context;
		contextSet(ctx);
		engine = new engine::Engine;
		ctx->engine = engine;
		contextSet(ctx);
	}

	~TestEnv() {
		contextSet(ctx);
		delete ctx;
		contextSet(NULL);
	}
};


static TestModule* addModule(engine::Engine* engine, plugin::Model* model, int64_t id = -1) {
	TestModule* module = (TestModule*) model->createModule();
	if (id >= 0)
		module->id = id;
	engine->addModule(module);
	return module;
}


static json_t* moduleJsonWithId(engine::Engine* engine, TestModule* module, int64_t newId = -1) {
	json_t* moduleJ = engine->moduleToJson(module);
	engine::Module::jsonStripIds(moduleJ);
	if (newId >= 0)
		json_object_set_new(moduleJ, "id", json_integer(newId));
	return moduleJ;
}


static TestModule* cloneFromJson(engine::Engine* engine, json_t* moduleJ, plugin::Model* model = NULL) {
	if (!model)
		model = testModel;
	TestModule* module = (TestModule*) model->createModule();
	module->fromJson(moduleJ);
	engine->addModule(module);
	return module;
}


static void testInitPluginRegistry() {
	char cwd[PATH_MAX];
	if (!getcwd(cwd, sizeof(cwd)))
		cwd[0] = '\0';
	const char* tmp = getenv("TMPDIR");
	if (!tmp || !*tmp)
		tmp = "/tmp";
	std::string userDir = std::string(tmp) + "/rack-monad-test-" + std::to_string((long long) getpid());
	asset::systemDir = cwd;
	asset::userDir = userDir;
	asset::oldUserDir = "";
	system::createDirectory(userDir);

	plugin::initCore();
	plugin::Plugin* core = plugin::getPlugin("Core");
	check(core != NULL, "Core plugin loads for test model registration");

	testModel = new TestModel;
	testModel->slug = "MonadTest";
	testModel->name = "Monad Test";
	core->addModel(testModel);

	otherModel = new TestModel;
	otherModel->slug = "MonadTestOther";
	otherModel->name = "Monad Test Other";
	core->addModel(otherModel);
}


static void testCreateDuplicateAndParams() {
	TestEnv env;
	TestModule* a = addModule(env.engine, testModel, 100);
	check(!env.engine->monadIsLinked(a), "fresh module starts unlinked");
	check(env.engine->monadCreate(a), "monadCreate succeeds");
	check(env.engine->monadIsLinked(a), "created module is linked");

	std::string monadId;
	int count = 0;
	bool syncOutputs = true;
	check(env.engine->monadGetInfo(a, &monadId, &count, &syncOutputs), "monadGetInfo works");
	check(!monadId.empty(), "monad id is non-empty");
	check(count == 1, "new monad has one member");
	check(!syncOutputs, "new monad disables output sync by default");
	check(env.engine->monadGetSharedParamIds(a).empty(), "new monad shares no params by default");
	check(!env.engine->monadIsParamShared(a, 0), "param 0 starts unshared");

	// Share only parameter 0; parameter 1 must stay independent.
	check(env.engine->monadSetParamShared(a, 0, true), "share param 0");
	check(env.engine->monadIsParamShared(a, 0), "param 0 is shared");
	check(!env.engine->monadIsParamShared(a, 1), "param 1 remains unshared");
	std::vector<int> initialShared = env.engine->monadGetSharedParamIds(a);
	check(initialShared.size() == 1 && initialShared[0] == 0, "shared mask contains only param 0");

	// Set a value before duplicating so the duplicate receives it.
	a->getParamQuantity(0)->setImmediateValue(3.5f);
	check(a->params[0].getValue() == 3.5f, "source param set");

	// Clone via the same Module JSON path used by Ctrl+D / selection duplicate.
	json_t* moduleJ = moduleJsonWithId(env.engine, a, 200);
	TestModule* b = cloneFromJson(env.engine, moduleJ);
	json_decref(moduleJ);

	check(env.engine->monadIsLinked(b), "duplicated module auto-joins monad");
	std::string bMonadId;
	int bCount = 0;
	check(env.engine->monadGetInfo(b, &bMonadId, &bCount, &syncOutputs), "duplicate monad info");
	check(bMonadId == monadId, "duplicate has same monad id");
	check(bCount == 2, "monad has two members after duplicate");
	check(b->params[0].getValue() == 3.5f, "duplicate snaps params to group value");

	// Bidirectional live parameter sharing through ParamQuantity.
	a->getParamQuantity(0)->setImmediateValue(6.25f);
	check(b->params[0].getValue() == 6.25f, "setting A updates B for shared param");
	b->getParamQuantity(0)->setImmediateValue(2.75f);
	check(a->params[0].getValue() == 2.75f, "setting B updates A for shared param");

	// Non-shared parameter 1 stays completely independent in both directions.
	a->getParamQuantity(1)->setImmediateValue(4.f);
	check(a->params[1].getValue() == 4.f && b->params[1].getValue() == 0.f, "unshared param A change does not affect B");
	b->getParamQuantity(1)->setImmediateValue(2.f);
	check(b->params[1].getValue() == 2.f && a->params[1].getValue() == 4.f, "unshared param B change does not affect A");

	// Engine API and VST3 ParameterSurface-style parameter methods propagate.
	env.engine->setParamValue(a, 0, 4.5f);
	check(b->params[0].getValue() == 4.5f, "Engine::setParamValue propagates A->B");
	env.engine->setParamValue(b, 0, 5.5f);
	check(a->params[0].getValue() == 5.5f, "Engine::setParamValue propagates B->A");
	check(env.engine->setModuleParamValue(a->id, 0, 7.25f), "setModuleParamValue succeeds");
	check(b->params[0].getValue() == 7.25f, "setModuleParamValue propagates A->B");
	float value = 0.f;
	check(env.engine->getModuleParamValue(b->id, 0, &value) && value == 7.25f, "getModuleParamValue returns shared value");
	check(env.engine->setModuleParamValue(b->id, 0, 1.25f), "setModuleParamValue A->B reverse");
	check(a->params[0].getValue() == 1.25f, "setModuleParamValue propagates B->A");
	check(env.engine->setModuleParamValue(a->id, 1, 3.3f), "setModuleParamValue on unshared param succeeds");
	check(a->params[1].getValue() == 3.3f && b->params[1].getValue() == 2.f, "unshared setModuleParamValue does not propagate");

	// Reset/randomize apply all params on the acting module, but unshared params
	// on other members must remain untouched.
	env.engine->setParamValue(a, 0, 5.f);
	env.engine->setParamValue(a, 1, 7.f);
	env.engine->setParamValue(b, 0, 5.f);
	env.engine->setParamValue(b, 1, 6.f);
	env.engine->resetModule(a);
	check(a->params[0].getValue() == 0.f && b->params[0].getValue() == 0.f, "reset propagates shared param 0");
	check(a->params[1].getValue() == 0.f && b->params[1].getValue() == 6.f, "reset leaves peer unshared param untouched");
	env.engine->setParamValue(b, 1, 5.f);
	env.engine->randomizeModule(a);
	check(a->params[0].getValue() == b->params[0].getValue(), "randomize propagates shared param 0");
	check(b->params[1].getValue() == 5.f, "randomize leaves peer unshared param untouched");

	// paramsFromJson on one member only propagates shared params.
	a->getParamQuantity(0)->setImmediateValue(1.f);
	a->getParamQuantity(1)->setImmediateValue(6.f);
	json_t* fromJsonJ = env.engine->moduleToJson(a);
	a->getParamQuantity(0)->setImmediateValue(2.f);
	a->getParamQuantity(1)->setImmediateValue(8.f);
	b->getParamQuantity(1)->setImmediateValue(7.f);
	env.engine->moduleFromJson(a, fromJsonJ);
	json_decref(fromJsonJ);
	check(a->params[0].getValue() == 1.f && b->params[0].getValue() == 1.f, "paramsFromJson propagates shared param");
	check(a->params[1].getValue() == 6.f && b->params[1].getValue() == 7.f, "paramsFromJson leaves unshared peer param untouched");

	// Toggling param 1 ON snapshots the leader's current value to followers.
	a->getParamQuantity(0)->setImmediateValue(0.f);
	a->getParamQuantity(1)->setImmediateValue(4.f);
	b->getParamQuantity(1)->setImmediateValue(9.f);
	check(env.engine->monadSetParamShared(b, 1, true), "share param 1 from follower");
	check(a->params[1].getValue() == 4.f && b->params[1].getValue() == 4.f, "toggling ON snapshots leader value to follower");
	check(env.engine->monadIsParamShared(b, 1), "param 1 now shared");
	std::vector<int> bothShared = env.engine->monadGetSharedParamIds(a);
	check(bothShared.size() == 2 && bothShared[0] == 0 && bothShared[1] == 1, "mask now contains params 0 and 1");

	// Toggling OFF preserves current values and stops propagation.
	check(env.engine->monadSetParamShared(a, 1, false), "unshare param 1");
	check(a->params[1].getValue() == 4.f && b->params[1].getValue() == 4.f, "toggling OFF preserves values");
	a->getParamQuantity(1)->setImmediateValue(5.f);
	check(a->params[1].getValue() == 5.f && b->params[1].getValue() == 4.f, "unshared param stops A->B propagation");
	b->getParamQuantity(1)->setImmediateValue(6.f);
	check(b->params[1].getValue() == 6.f && a->params[1].getValue() == 5.f, "unshared param stops B->A propagation");

	// Re-share param 1 for clamping/snap tests. A raw unnormalized unshared
	// value on the leader is normalized once for every member on sharing.
	env.engine->setParamValue(a, 1, 5.4f);
	check(a->params[1].getValue() == 5.4f, "unshared raw value stays unnormalized");
	check(env.engine->monadSetParamShared(b, 1, true), "re-share param 1");
	check(a->params[1].getValue() == 5.f && b->params[1].getValue() == 5.f, "re-share normalizes and snapshots leader value to all members");

	// Clamping and snapping stay identical across members for shared params.
	a->getParamQuantity(1)->setImmediateValue(3.6f);
	check(a->params[1].getValue() == 4.f, "snap on A rounds to 4");
	check(b->params[1].getValue() == 4.f, "snap propagates rounded value to B");
	b->getParamQuantity(1)->setImmediateValue(-5.f);
	check(b->params[1].getValue() == 0.f, "clamp on B");
	check(a->params[1].getValue() == 0.f, "clamp propagates to A");
	env.engine->setParamValue(a, 1, 99.f);
	check(a->params[1].getValue() == 10.f && b->params[1].getValue() == 10.f, "direct Engine setParamValue clamps/snaps shared monad params");
	env.engine->setParamValue(b, 0, -3.f);
	check(a->params[0].getValue() == 0.f && b->params[0].getValue() == 0.f, "clamped negative shared value propagates");

	// Reset and randomize propagation when both params are shared.
	env.engine->setParamValue(a, 0, 5.f);
	env.engine->setParamValue(b, 1, 3.f);
	env.engine->resetModule(a);
	check(a->params[0].getValue() == 0.f && b->params[0].getValue() == 0.f, "reset propagates shared parameter 0");
	check(a->params[1].getValue() == 0.f && b->params[1].getValue() == 0.f, "reset propagates shared parameter 1");
	env.engine->randomizeModule(a);
	check(a->params[0].getValue() == b->params[0].getValue(), "randomize keeps shared parameter 0 identical");
	check(a->params[1].getValue() == b->params[1].getValue(), "randomize keeps shared parameter 1 identical");

	// Make param 1 unshared again so joining lower-ID c verifies join snapshots
	// only shared params.
	check(env.engine->monadSetParamShared(a, 1, false), "unshare param 1 before lower-ID join");
	env.engine->setParamValue(a, 0, 6.f);
	a->getParamQuantity(1)->setImmediateValue(4.f);
	TestModule* c = addModule(env.engine, testModel, 50);
	c->getParamQuantity(0)->setImmediateValue(9.f);
	c->getParamQuantity(1)->setImmediateValue(8.f);
	check(env.engine->monadJoin(c, monadId), "manual join succeeds");
	check(c->params[0].getValue() == 6.f, "joining module snaps shared param to group value");
	check(c->params[1].getValue() == 8.f, "joining module preserves own unshared param");
	check(env.engine->monadGetGroupMemberCount(monadId) == 3, "group now has three members");
	std::vector<int64_t> ids = env.engine->monadGetGroupMemberIds(monadId);
	check(ids.size() == 3 && ids[0] == 50 && ids[1] == 100 && ids[2] == 200, "member IDs include lower ID");

	// Joining a different model with the same monad id is rejected.
	TestModule* other = addModule(env.engine, otherModel, 300);
	json_t* otherJ = moduleJsonWithId(env.engine, other, 301);
	json_t* monadJ = json_object();
	json_object_set_new(monadJ, "id", json_string(monadId.c_str()));
	json_object_set_new(otherJ, "monad", monadJ);
	TestModule* otherFromJson = cloneFromJson(env.engine, otherJ, otherModel);
	json_decref(otherJ);
	check(!env.engine->monadIsLinked(otherFromJson), "different model cannot join monad group");
	check(env.engine->monadGetGroupMemberCount(monadId) == 3, "rejected model does not alter group");

	// Unlink keeps remaining members linked and removes a singleton group.
	env.engine->monadUnlink(c);
	check(!env.engine->monadIsLinked(c), "unlinked module is no longer linked");
	check(env.engine->monadIsLinked(a) && env.engine->monadIsLinked(b), "remaining members stay linked");
	check(env.engine->monadGetGroupMemberCount(monadId) == 2, "unlink removes only one member");

	// Removing members via Engine keeps group alive until the last one is gone.
	json_t* savedBJson = env.engine->moduleToJson(b);
	env.engine->removeModule(b);
	check(env.engine->monadGetGroupMemberCount(monadId) == 1, "removing one member keeps group");
	check(env.engine->monadIsLinked(a), "remaining member stays linked after remove");
	delete b;

	// Re-adding the saved module JSON (history undo/redo) rejoins the group.
	TestModule* b2 = cloneFromJson(env.engine, savedBJson);
	json_decref(savedBJson);
	check(env.engine->monadIsLinked(b2), "re-added module restores monad link");
	check(env.engine->monadGetGroupMemberCount(monadId) == 2, "re-added module rejoins existing group");
	check(b2->params[0].getValue() == a->params[0].getValue(), "re-added module snaps to current group params");
	env.engine->removeModule(b2);
	delete b2;
	check(env.engine->monadGetGroupMemberCount(monadId) == 1, "removing restored member keeps group alive");

	env.engine->monadUnlink(a);
	check(env.engine->monadGetGroupIds(testModel).empty(), "unlinking last member removes group");

	// Removal of last member also cleans up the group.
	TestEnv env2;
	TestModule* d = addModule(env2.engine, testModel, 400);
	env2.engine->monadCreate(d);
	std::string dId;
	int dCount = 0;
	bool dSync = false;
	env2.engine->monadGetInfo(d, &dId, &dCount, &dSync);
	env2.engine->removeModule(d);
	check(env2.engine->monadGetGroupIds(testModel).empty(), "removing last member removes group");
	delete d;

	// Sharing a parameter of an unlinked module creates a monad with that
	// parameter shared (ParamWidget "Share with monad" workflow).
	TestModule* e = addModule(env2.engine, testModel, 500);
	check(!env2.engine->monadIsLinked(e), "module starts unlinked before share");
	check(env2.engine->monadSetParamShared(e, 0, true), "sharing unlinked param creates monad");
	check(env2.engine->monadIsLinked(e), "share auto-creates monad link");
	std::vector<int> autoShared = env2.engine->monadGetSharedParamIds(e);
	check(autoShared.size() == 1 && autoShared[0] == 0, "auto-created monad shares triggering param");
	env2.engine->monadUnlink(e);
	check(env2.engine->monadGetGroupIds(testModel).empty(), "unlink cleans auto-created monad");
}


static void testNaming() {
	TestEnv env;
	check(engine::monadNameSuffix(0) == "A", "name suffix 0 is A");
	check(engine::monadNameSuffix(25) == "Z", "name suffix 25 is Z");
	check(engine::monadNameSuffix(26) == "AA", "name suffix 26 is AA");
	check(engine::monadNameSuffix(27) == "AB", "name suffix 27 is AB");
	check(engine::monadNameSuffix(52) == "BA", "name suffix 52 is BA");
	check(engine::sanitizeMonadName("  Branches\n\t  A  ") == "Branches A", "sanitize trims and collapses whitespace");
	check(engine::sanitizeMonadName("   \n\t ") == "", "sanitize rejects blank names");
	check(engine::sanitizeMonadName("Alpha\x01" "Beta") == "Alpha Beta", "sanitize replaces control characters with space");
	std::string longName(120, 'x');
	check(engine::sanitizeMonadName(longName).size() == 64, "sanitize bounds name length");

	TestModule* a = addModule(env.engine, testModel, 100);
	check(env.engine->monadGetName(a).empty(), "unlinked module has empty monad name");
	check(env.engine->monadCreate(a), "create named group A");
	check(env.engine->monadGetName(a) == "Monad Test A", "generated default name uses model name and suffix A");
	TestModule* b = addModule(env.engine, testModel, 200);
	check(env.engine->monadCreate(b), "create second group of same model");
	check(env.engine->monadGetName(b) == "Monad Test B", "second generated name uses suffix B");
	TestModule* other = addModule(env.engine, otherModel, 300);
	check(env.engine->monadCreate(other), "create group of other model");
	check(env.engine->monadGetName(other) == "Monad Test Other A", "default names are scoped per model");

	std::string idA;
	int countA = 0;
	bool syncA = false;
	env.engine->monadGetInfo(a, &idA, &countA, &syncA);
	TestModule* a2 = addModule(env.engine, testModel, 150);
	check(env.engine->monadJoin(a2, idA), "join second member to group A");
	check(env.engine->monadGetName(a2) == "Monad Test A", "joined member mirrors group name");

	// Custom rename updates every member and persists in every member JSON.
	check(env.engine->monadSetName(a, "  Aiguillage\n A  "), "rename group A");
	check(env.engine->monadGetName(a) == "Aiguillage A", "renamed name is sanitized");
	check(env.engine->monadGetName(a2) == "Aiguillage A", "renamed name visible from every member");
	for (TestModule* m : {a, a2}) {
		json_t* j = env.engine->moduleToJson(m);
		json_t* monadJ = json_object_get(j, "monad");
		json_t* nameJ = monadJ ? json_object_get(monadJ, "name") : NULL;
		check(nameJ && json_is_string(nameJ) && std::string(json_string_value(nameJ)) == "Aiguillage A",
		      "module JSON persists monad name on every member");
		json_decref(j);
	}
	// Renaming to empty resets to a generated free name; existing names stay unique.
	check(env.engine->monadSetName(a2, ""), "empty rename resets to default");
	check(env.engine->monadGetName(a2) == "Monad Test A", "reset name picks first free suffix");
	check(env.engine->monadGetName(a) == "Monad Test A", "reset name updates every member");
	check(env.engine->monadSetName(b, "Monad Test A"), "custom name can collide with another group");
	check(env.engine->monadSetName(a, ""), "reset group A avoids collision with group B");
	check(env.engine->monadGetName(a) == "Monad Test B", "reset avoids existing generated/custom names");

	// Unlinked / foreign modules reject renames and report empty names.
	TestModule* unlinked = addModule(env.engine, testModel, 250);
	check(!env.engine->monadSetName(unlinked, "Nope"), "rename on unlinked module fails");
	check(env.engine->monadGetName(unlinked).empty(), "unlinked module name remains empty");
	TestEnv env2;
	TestModule* foreign = addModule(env2.engine, testModel, 260);
	env2.engine->monadCreate(foreign);
	contextSet(env.ctx);
	check(!env.engine->monadSetName(foreign, "Foreign"), "rename on foreign module fails");
	check(env2.engine->monadGetName(foreign) == "Monad Test A", "foreign group name unchanged");

	// Reusing a deleted default name works.
	check(env.engine->monadSetName(b, "Monad Test B"), "rename group B back to default");
	env.engine->monadUnlink(a2);
	env.engine->monadUnlink(a);
	check(env.engine->monadGetName(a).empty(), "unlinked module loses monad name");
	TestModule* c = addModule(env.engine, testModel, 400);
	env.engine->monadCreate(c);
	check(env.engine->monadGetName(c) == "Monad Test A", "deleted default name can be reused");

	// Patch JSON persistence: custom name survives round-trip, including batch load.
	json_t* patchJ = env.engine->toJson();
	TestEnv loaded;
	loaded.engine->fromJson(patchJ);
	json_decref(patchJ);
	TestModule* loadedC = dynamic_cast<TestModule*>(loaded.engine->getModule(400));
	check(loadedC && loaded.engine->monadGetName(loadedC) == "Monad Test A", "patch round-trip preserves monad name");

	// Batch load resolves legacy/default names deterministically by leader ID,
	// independent of module array order, and leader name wins when members disagree.
	for (int order = 0; order < 2; order++) {
		TestEnv tmp;
		TestModule* low1 = addModule(tmp.engine, testModel, 100);
		TestModule* low2 = addModule(tmp.engine, testModel, 200);
		TestModule* high1 = addModule(tmp.engine, testModel, 300);
		TestModule* high2 = addModule(tmp.engine, testModel, 400);
		tmp.engine->monadCreate(low1);
		std::string lowId;
		int cnt = 0;
		bool syn = false;
		tmp.engine->monadGetInfo(low1, &lowId, &cnt, &syn);
		tmp.engine->monadJoin(low2, lowId);
		tmp.engine->monadCreate(high1);
		std::string highId;
		tmp.engine->monadGetInfo(high1, &highId, &cnt, &syn);
		tmp.engine->monadJoin(high2, highId);
		json_t* low1J = tmp.engine->moduleToJson(low1);
		json_t* low2J = tmp.engine->moduleToJson(low2);
		json_t* high1J = tmp.engine->moduleToJson(high1);
		json_t* high2J = tmp.engine->moduleToJson(high2);
		// Strip names (legacy patch) and set conflicting names on second group:
		// leader carries "Custom High", follower carries another value.
		json_object_del(json_object_get(low1J, "monad"), "name");
		json_object_del(json_object_get(low2J, "monad"), "name");
		json_object_set_new(json_object_get(high1J, "monad"), "name", json_string("Custom High"));
		json_object_set_new(json_object_get(high2J, "monad"), "name", json_string("Other Name"));
		json_t* rootJ = json_object();
		json_t* modulesJ = json_array();
		if (order == 0) {
			json_array_append_new(modulesJ, low1J);
			json_array_append_new(modulesJ, high2J);
			json_array_append_new(modulesJ, high1J);
			json_array_append_new(modulesJ, low2J);
		}
		else {
			json_array_append_new(modulesJ, high2J);
			json_array_append_new(modulesJ, low2J);
			json_array_append_new(modulesJ, low1J);
			json_array_append_new(modulesJ, high1J);
		}
		json_object_set_new(rootJ, "modules", modulesJ);
		json_object_set_new(rootJ, "cables", json_array());
		TestEnv loaded2;
		loaded2.engine->fromJson(rootJ);
		json_decref(rootJ);
		TestModule* l1 = dynamic_cast<TestModule*>(loaded2.engine->getModule(100));
		TestModule* l2 = dynamic_cast<TestModule*>(loaded2.engine->getModule(200));
		TestModule* h1 = dynamic_cast<TestModule*>(loaded2.engine->getModule(300));
		TestModule* h2 = dynamic_cast<TestModule*>(loaded2.engine->getModule(400));
		check(l1 && l2 && h1 && h2, "naming batch load loads all modules");
		check(l1 && loaded2.engine->monadGetName(l1) == "Monad Test A", "legacy unnamed group gets suffix A by leader order");
		check(l2 && loaded2.engine->monadGetName(l2) == "Monad Test A", "all legacy members share generated name");
		check(h1 && loaded2.engine->monadGetName(h1) == "Custom High", "leader saved name wins over follower name");
		check(h2 && loaded2.engine->monadGetName(h2) == "Custom High", "follower mirrors resolved leader name");
		check(loaded2.engine->monadGetName(l1) != loaded2.engine->monadGetName(h1), "generated name avoids existing custom names");
	}

	// Multiple unnamed legacy groups of the same model receive A/B in leader-ID
	// order independent of module array order, skipping existing custom names.
	for (int order = 0; order < 2; order++) {
		TestEnv tmp;
		TestModule* g1a = addModule(tmp.engine, testModel, 100);
		TestModule* g1b = addModule(tmp.engine, testModel, 200);
		TestModule* g2a = addModule(tmp.engine, testModel, 300);
		TestModule* g2b = addModule(tmp.engine, testModel, 400);
		tmp.engine->monadCreate(g1a);
		std::string id1;
		int c1 = 0;
		bool s1 = false;
		tmp.engine->monadGetInfo(g1a, &id1, &c1, &s1);
		tmp.engine->monadJoin(g1b, id1);
		tmp.engine->monadCreate(g2a);
		std::string id2;
		int c2 = 0;
		bool s2 = false;
		tmp.engine->monadGetInfo(g2a, &id2, &c2, &s2);
		tmp.engine->monadJoin(g2b, id2);
		json_t* j1a = tmp.engine->moduleToJson(g1a);
		json_t* j1b = tmp.engine->moduleToJson(g1b);
		json_t* j2a = tmp.engine->moduleToJson(g2a);
		json_t* j2b = tmp.engine->moduleToJson(g2b);
		json_t* ms[4] = {j1a, j1b, j2a, j2b};
		for (json_t* mj : ms)
			json_object_del(json_object_get(mj, "monad"), "name");
		json_t* rootJ = json_object();
		json_t* modulesJ = json_array();
		if (order == 0) {
			json_array_append_new(modulesJ, j1a);
			json_array_append_new(modulesJ, j1b);
			json_array_append_new(modulesJ, j2a);
			json_array_append_new(modulesJ, j2b);
		}
		else {
			json_array_append_new(modulesJ, j2b);
			json_array_append_new(modulesJ, j2a);
			json_array_append_new(modulesJ, j1b);
			json_array_append_new(modulesJ, j1a);
		}
		json_object_set_new(rootJ, "modules", modulesJ);
		json_object_set_new(rootJ, "cables", json_array());
		TestEnv loaded3;
		loaded3.engine->fromJson(rootJ);
		json_decref(rootJ);
		TestModule* l1 = dynamic_cast<TestModule*>(loaded3.engine->getModule(100));
		TestModule* l2 = dynamic_cast<TestModule*>(loaded3.engine->getModule(300));
		check(l1 && loaded3.engine->monadGetName(l1) == "Monad Test A", "first unnamed legacy group gets A by leader ID");
		check(l2 && loaded3.engine->monadGetName(l2) == "Monad Test B", "second unnamed legacy group gets B by leader ID");
	}
	// Collision test: an explicit custom name equal to a generated candidate
	// forces the unnamed group to pick the next suffix.
	{
		TestEnv tmp;
		TestModule* a = addModule(tmp.engine, testModel, 100);
		TestModule* b = addModule(tmp.engine, testModel, 200);
		tmp.engine->monadCreate(a);
		tmp.engine->monadCreate(b);
		tmp.engine->monadSetName(b, "Monad Test A");
		json_t* ja = tmp.engine->moduleToJson(a);
		json_t* jb = tmp.engine->moduleToJson(b);
		json_object_del(json_object_get(ja, "monad"), "name");
		json_t* rootJ = json_object();
		json_t* modulesJ = json_array();
		json_array_append_new(modulesJ, ja);
		json_array_append_new(modulesJ, jb);
		json_object_set_new(rootJ, "modules", modulesJ);
		json_object_set_new(rootJ, "cables", json_array());
		TestEnv loaded4;
		loaded4.engine->fromJson(rootJ);
		json_decref(rootJ);
		TestModule* la = dynamic_cast<TestModule*>(loaded4.engine->getModule(100));
		TestModule* lb = dynamic_cast<TestModule*>(loaded4.engine->getModule(200));
		check(la && loaded4.engine->monadGetName(la) == "Monad Test B", "unnamed legacy group skips generated name already used by custom group");
		check(lb && loaded4.engine->monadGetName(lb) == "Monad Test A", "custom name is preserved when generated name would collide");
	}

	// Rename history undo/redo restores every member's serialized name via MonadChange.
	{
		TestEnv histEnv;
		TestModule* h1 = addModule(histEnv.engine, testModel, 100);
		TestModule* h2 = addModule(histEnv.engine, testModel, 200);
		histEnv.engine->monadCreate(h1);
		std::string gid;
		int cnt = 0;
		bool syn = false;
		histEnv.engine->monadGetInfo(h1, &gid, &cnt, &syn);
		histEnv.engine->monadJoin(h2, gid);
		history::State state;
		bool ok = history::runMonadMutation(histEnv.engine, &state, h1->id, "", "rename monad", [&]() -> bool {
			return histEnv.engine->monadSetName(h1, "Renamed Group");
		});
		check(ok && histEnv.engine->monadGetName(h1) == "Renamed Group", "rename history mutation applies");
		check(histEnv.engine->monadGetName(h2) == "Renamed Group", "rename history mutation updates peer name");
		check(state.canUndo() && state.getUndoName() == "rename monad", "rename pushes one history action");
		state.undo();
		check(histEnv.engine->monadGetName(h1) == "Monad Test A", "rename undo restores original name on leader");
		check(histEnv.engine->monadGetName(h2) == "Monad Test A", "rename undo restores original name on peer");
		state.redo();
		check(histEnv.engine->monadGetName(h1) == "Renamed Group", "rename redo reapplies name");
		check(histEnv.engine->monadGetName(h2) == "Renamed Group", "rename redo reapplies peer name");
		// No-op rename pushes no history action.
		history::State noopState;
		bool noopOk = history::runMonadMutation(histEnv.engine, &noopState, h1->id, "", "rename monad", [&]() -> bool {
			return histEnv.engine->monadSetName(h1, "Renamed Group");
		});
		check(noopOk && !noopState.canUndo(), "unchanged rename does not push history");
	}

	// Joining an existing group ignores the joining module's serialized name (live group authoritative).
	{
		TestEnv joinEnv;
		TestModule* leader = addModule(joinEnv.engine, testModel, 100);
		joinEnv.engine->monadCreate(leader);
		std::string id;
		int cnt = 0;
		bool syn = false;
		joinEnv.engine->monadGetInfo(leader, &id, &cnt, &syn);
		joinEnv.engine->monadSetName(leader, "Live Group");
		json_t* followerJ = joinEnv.engine->moduleToJson(leader);
		engine::Module::jsonStripIds(followerJ);
		json_object_set_new(followerJ, "id", json_integer(200));
		json_object_set_new(json_object_get(followerJ, "monad"), "name", json_string("Stale Name"));
		TestModule* follower = cloneFromJson(joinEnv.engine, followerJ);
		json_decref(followerJ);
		check(joinEnv.engine->monadGetName(follower) == "Live Group", "joining existing group keeps live group name");

		// Corrupt/non-string name falls back to default.
		json_t* unnamedJ = joinEnv.engine->moduleToJson(follower);
		engine::Module::jsonStripIds(unnamedJ);
		json_object_set_new(unnamedJ, "id", json_integer(300));
		json_object_set_new(json_object_get(unnamedJ, "monad"), "id", json_string("unnamed-fresh"));
		json_object_set_new(json_object_get(unnamedJ, "monad"), "name", json_integer(42));
		TestModule* unnamed = cloneFromJson(joinEnv.engine, unnamedJ);
		json_decref(unnamedJ);
		check(joinEnv.engine->monadGetName(unnamed) == "Monad Test A", "invalid name type falls back to generated name");
		joinEnv.engine->monadUnlink(unnamed);
	}
}


static void testMultiModuleHistory() {
	TestEnv env;
	engine::Engine* engine = env.engine;
	TestModule* a = addModule(engine, testModel, 100);
	TestModule* b = addModule(engine, testModel, 200);
	TestModule* c = addModule(engine, testModel, 300);
	TestModule* d = addModule(engine, testModel, 400);

	// a and d share group "Old Group" with a shared param and sync outputs.
	engine->monadCreate(a);
	std::string oldGroupId;
	int cnt = 0;
	bool syn = false;
	engine->monadGetInfo(a, &oldGroupId, &cnt, &syn);
	engine->monadJoin(d, oldGroupId);
	engine->monadSetParamShared(a, 0, true);
	engine->monadSetSyncOutputs(a, true);
	engine->monadSetName(a, "Old Group");
	// b has its own singleton group.
	engine->monadCreate(b);
	engine->monadSetName(b, "B Group");

	std::vector<int64_t> ids;
	ids.push_back(a->id);
	ids.push_back(b->id);
	std::vector<int64_t> scope = history::monadScope(engine, ids, "");
	std::vector<int64_t> expected;
	expected.push_back(100);
	expected.push_back(200);
	expected.push_back(400);
	check(scope == expected, "multi-module monadScope includes both old groups sorted/unique");

	// Move a and b into a new group; d keeps the old group, b's old group disappears.
	history::State moveState;
	bool moved = history::runMonadMutation(engine, &moveState, ids, "",
		[&]() -> std::string {
			engine::Module* first = engine->getModule(a->id);
			return first ? std::string("new monad ") + engine->monadGetName(first) : std::string("new monad");
		},
		[&]() -> bool {
			engine::Module* liveA = engine->getModule(a->id);
			engine::Module* liveB = engine->getModule(b->id);
			if (!liveA || !liveB)
				return false;
			if (engine->monadIsLinked(liveA))
				engine->monadUnlink(liveA);
			if (engine->monadIsLinked(liveB))
				engine->monadUnlink(liveB);
			if (!engine->monadCreate(liveA))
				return false;
			std::string gid;
			int n = 0;
			bool s = false;
			if (!engine->monadGetInfo(liveA, &gid, &n, &s) || gid.empty())
				return false;
			return engine->monadJoin(liveB, gid);
		});
	check(moved, "multi-module create-from-selection mutation succeeds");
	std::string newId;
	int newCount = 0;
	bool newSync = false;
	engine->monadGetInfo(a, &newId, &newCount, &newSync);
	check(newCount == 2 && engine->monadIsLinked(b), "new group contains selected modules");
	std::string bId;
	engine->monadGetInfo(b, &bId, &newCount, &newSync);
	check(bId == newId, "both selected modules share the new group id");
	check(engine->monadIsLinked(d), "unselected old peer stays linked");
	check(engine->monadGetName(a) == "Monad Test A", "new group gets generated readable name");
	check(moveState.canUndo() && moveState.getUndoName() == "new monad Monad Test A", "dynamic history name uses post-mutation group name");
	check(engine->monadGetName(d) == "Old Group", "old group keeps its name after losing a member");

	moveState.undo();
	check(engine->monadIsLinked(a) && engine->monadIsLinked(d) && engine->monadIsLinked(b), "undo restores old group memberships");
	std::string restoredA, restoredB, restoredD;
	int ca = 0, cb = 0, cd = 0;
	bool sa = false, sb = false, sd = false;
	engine->monadGetInfo(a, &restoredA, &ca, &sa);
	engine->monadGetInfo(b, &restoredB, &cb, &sb);
	engine->monadGetInfo(d, &restoredD, &cd, &sd);
	check(restoredA == restoredD && restoredA == oldGroupId && restoredB != oldGroupId, "undo restores both old groups");
	check(engine->monadGetName(a) == "Old Group" && engine->monadGetName(b) == "B Group", "undo restores old group names");
	std::vector<int> restoredShared = engine->monadGetSharedParamIds(a);
	check(restoredShared.size() == 1 && restoredShared[0] == 0, "undo restores shared mask");
	engine->monadGetInfo(a, &restoredA, &ca, &sa);
	check(sa, "undo restores sync flag");

	moveState.redo();
	std::string redoId;
	engine->monadGetInfo(a, &redoId, &newCount, &newSync);
	check(newCount == 2 && redoId == newId && engine->monadIsLinked(b), "redo recreates new group");
	check(engine->monadIsLinked(d) && engine->monadGetName(d) == "Old Group", "redo keeps unselected peer in old group");

	// Dissolve the new group with shared mask/sync/name, then undo/redo.
	engine->monadSetParamShared(a, 0, true);
	engine->monadSetSyncOutputs(a, true);
	engine->monadSetName(a, "Moved Group");
	std::vector<int64_t> newGroupIds = engine->monadGetGroupMemberIds(redoId);
	history::State dissolveState;
	bool dissolved = history::runMonadMutation(engine, &dissolveState, newGroupIds, redoId, "dissolve monad",
		[&]() -> bool {
			bool any = false;
			for (int64_t id : newGroupIds) {
				engine::Module* m = engine->getModule(id);
				if (m && engine->monadIsLinked(m)) {
					engine->monadUnlink(m);
					any = true;
				}
			}
			return any;
		});
	check(dissolved && !engine->monadIsLinked(a) && !engine->monadIsLinked(b), "dissolve unlinks all members");
	check(engine->monadIsLinked(d), "dissolve leaves other groups intact");
	dissolveState.undo();
	check(engine->monadIsLinked(a) && engine->monadIsLinked(b), "dissolve undo restores membership");
	check(engine->monadGetName(a) == "Moved Group" && engine->monadGetName(b) == "Moved Group", "dissolve undo restores group name");
	restoredShared = engine->monadGetSharedParamIds(a);
	check(restoredShared.size() == 1 && restoredShared[0] == 0, "dissolve undo restores shared mask");
	engine->monadGetInfo(a, &restoredA, &ca, &sa);
	check(sa, "dissolve undo restores sync flag");
	dissolveState.redo();
	check(!engine->monadIsLinked(a) && !engine->monadIsLinked(b), "dissolve redo removes members again");

	// Dynamic history name is evaluated only after a successful, changed mutation.
	history::State failState;
	bool nameCalled = false;
	bool failOk = history::runMonadMutation(engine, &failState, std::vector<int64_t>(1, c->id), "",
		[&]() -> std::string {
			nameCalled = true;
			return "should not be used";
		},
		[&]() -> bool {
			return false;
		});
	check(!failOk && !nameCalled && !failState.canUndo(), "dynamic history name skipped when mutation fails");

	history::State okState;
	int nameCalls = 0;
	bool okOk = history::runMonadMutation(engine, &okState, std::vector<int64_t>(1, c->id), "",
		[&]() -> std::string {
			nameCalls++;
			return "create c monad";
		},
		[&]() -> bool {
			engine::Module* liveC = engine->getModule(c->id);
			return liveC && engine->monadCreate(liveC);
		});
	check(okOk && nameCalls == 1 && okState.getUndoName() == "create c monad", "dynamic history name evaluated once after success");
}


static void testJsonPersistenceAndLegacy() {
	TestEnv env;
	TestModule* a = addModule(env.engine, testModel, 100);
	TestModule* b = addModule(env.engine, testModel, 200);
	env.engine->monadCreate(a);
	std::string monadId;
	int count = 0;
	bool sync = false;
	env.engine->monadGetInfo(a, &monadId, &count, &sync);
	check(env.engine->monadJoin(b, monadId), "join before save");
	check(env.engine->monadSetParamShared(a, 0, true), "share param 0 before save");
	check(env.engine->monadSetParamShared(a, 1, true), "share param 1 before save");
	env.engine->setParamValue(a, 0, 4.f);
	env.engine->setParamValue(a, 1, 7.f);
	check(env.engine->monadSetSyncOutputs(b, true), "enable sync before save");

	// Module preset paste / history ModuleChange through Engine::moduleFromJson
	// propagates changed parameters to existing monad peers and keeps the link.
	env.engine->setParamValue(a, 0, 5.f);
	json_t* presetJ = env.engine->moduleToJson(a);
	env.engine->setParamValue(a, 0, 4.f);
	env.engine->moduleFromJson(b, presetJ);
	json_decref(presetJ);
	check(a->params[0].getValue() == 5.f && b->params[0].getValue() == 5.f, "moduleFromJson same-group params propagate");
	check(env.engine->monadIsLinked(a) && env.engine->monadIsLinked(b), "moduleFromJson preserves monad link");
	env.engine->setParamValue(a, 0, 4.f);

	// Module JSON contains the optional monad object.
	json_t* moduleJ = env.engine->moduleToJson(a);
	json_t* monadJ = json_object_get(moduleJ, "monad");
	check(monadJ && json_is_object(monadJ), "module JSON has monad object");
	if (monadJ) {
		json_t* idJ = json_object_get(monadJ, "id");
		json_t* syncJ = json_object_get(monadJ, "syncOutputs");
		json_t* sharedJ = json_object_get(monadJ, "sharedParams");
		check(idJ && json_is_string(idJ) && std::string(json_string_value(idJ)) == monadId, "module JSON persists monad id");
		check(syncJ && json_is_true(syncJ), "module JSON persists syncOutputs");
		check(sharedJ && json_is_array(sharedJ) && json_array_size(sharedJ) == 2, "module JSON persists sharedParams mask");
		if (sharedJ && json_is_array(sharedJ)) {
			check(json_integer_value(json_array_get(sharedJ, 0)) == 0 && json_integer_value(json_array_get(sharedJ, 1)) == 1,
			      "module JSON sharedParams contains [0, 1]");
		}
	}
	json_decref(moduleJ);

	// Legacy modules without monad fields load normally and remain unlinked.
	json_t* legacyJ = env.engine->moduleToJson(a);
	json_object_del(legacyJ, "monad");
	engine::Module::jsonStripIds(legacyJ);
	json_object_set_new(legacyJ, "id", json_integer(350));
	TestModule* legacy = cloneFromJson(env.engine, legacyJ);
	json_decref(legacyJ);
	check(!env.engine->monadIsLinked(legacy), "legacy module without monad loads unlinked");
	check(legacy->params[0].getValue() == 4.f && legacy->params[1].getValue() == 7.f, "legacy module params load");
	// Its serialization also omits monad.
	json_t* legacyOut = env.engine->moduleToJson(legacy);
	check(json_object_get(legacyOut, "monad") == NULL, "unlinked module omits monad field");
	json_decref(legacyOut);

	// Corrupt monad metadata is ignored safely.
	for (int corruptCase = 0; corruptCase < 3; corruptCase++) {
		json_t* corruptJ = env.engine->moduleToJson(a);
		engine::Module::jsonStripIds(corruptJ);
		json_object_set_new(corruptJ, "id", json_integer(351 + corruptCase));
		json_t* badMonad = json_object();
		if (corruptCase == 0) {
			json_object_set_new(badMonad, "id", json_integer(123));
		}
		else if (corruptCase == 1) {
			json_object_set_new(badMonad, "id", json_string("bad id!"));
		}
		else {
			json_object_set_new(badMonad, "id", json_string(""));
		}
		json_object_set_new(corruptJ, "monad", badMonad);
		TestModule* corrupt = cloneFromJson(env.engine, corruptJ);
		json_decref(corruptJ);
		check(!env.engine->monadIsLinked(corrupt), "corrupt monad metadata ignored");
	}

	// Stale valid ID creates a fresh single-member group safely.
	json_t* staleJ = env.engine->moduleToJson(a);
	engine::Module::jsonStripIds(staleJ);
	json_object_set_new(staleJ, "id", json_integer(360));
	json_t* staleMonad = json_object();
	json_object_set_new(staleMonad, "id", json_string("stale-monad-id"));
	json_object_set_new(staleJ, "monad", staleMonad);
	TestModule* stale = cloneFromJson(env.engine, staleJ);
	json_decref(staleJ);
	check(env.engine->monadIsLinked(stale), "stale monad id creates safe group");
	check(env.engine->monadGetGroupMemberCount("stale-monad-id") == 1, "stale group has single member");
	check(env.engine->monadGetSharedParamIds(stale).empty(), "monad JSON without sharedParams defaults to empty mask");
	env.engine->monadUnlink(stale);

	// Monad JSON with sharedParams containing out-of-range/corrupt entries keeps
	// only valid parameter IDs.
	json_t* corruptMaskJ = env.engine->moduleToJson(a);
	engine::Module::jsonStripIds(corruptMaskJ);
	json_object_set_new(corruptMaskJ, "id", json_integer(361));
	json_t* corruptMaskMonad = json_object();
	json_object_set_new(corruptMaskMonad, "id", json_string("corrupt-mask-monad"));
	json_t* badShared = json_array();
	json_array_append_new(badShared, json_integer(0));
	json_array_append_new(badShared, json_integer(999));
	json_array_append_new(badShared, json_integer(-1));
	json_array_append_new(badShared, json_string("not-a-number"));
	json_object_set_new(corruptMaskMonad, "sharedParams", badShared);
	json_object_set_new(corruptMaskJ, "monad", corruptMaskMonad);
	TestModule* corruptMask = cloneFromJson(env.engine, corruptMaskJ);
	json_decref(corruptMaskJ);
	check(env.engine->monadIsLinked(corruptMask), "monad with partially corrupt mask still loads");
	std::vector<int> corruptShared = env.engine->monadGetSharedParamIds(corruptMask);
	check(corruptShared.size() == 1 && corruptShared[0] == 0, "out-of-range/corrupt shared param IDs ignored");
	env.engine->monadUnlink(corruptMask);

	// Legacy monad JSON without sharedParams field defaults to no shared params.
	json_t* legacyMonadJ = env.engine->moduleToJson(a);
	engine::Module::jsonStripIds(legacyMonadJ);
	json_object_set_new(legacyMonadJ, "id", json_integer(362));
	json_t* legacyMonadObj = json_object();
	json_object_set_new(legacyMonadObj, "id", json_string("legacy-no-mask-monad"));
	json_object_set_new(legacyMonadJ, "monad", legacyMonadObj);
	TestModule* legacyMonad = cloneFromJson(env.engine, legacyMonadJ);
	json_decref(legacyMonadJ);
	check(env.engine->monadIsLinked(legacyMonad), "legacy monad object without mask loads linked");
	check(env.engine->monadGetSharedParamIds(legacyMonad).empty(), "missing sharedParams defaults to empty mask");
	env.engine->monadUnlink(legacyMonad);

	// Full Engine patch round-trip (also covers VST3 RKV3 module JSON persistence).
	// (b was joined before sync was enabled; enable sync on the group first.)
	env.engine->removeModule(b); // keep only a in group for clean load assertions
	delete b;
	b = NULL;
	json_t* patchJ = env.engine->toJson();
	TestEnv loadedEnv;
	loadedEnv.engine->fromJson(patchJ);
	TestModule* loadedA = dynamic_cast<TestModule*>(loadedEnv.engine->getModule(a->id));
	check(loadedA != NULL, "patch load restores module A");
	if (loadedA) {
		check(loadedEnv.engine->monadIsLinked(loadedA), "patch load restores monad link");
		std::string loadedId;
		int loadedCount = 0;
		bool loadedSync = false;
		loadedEnv.engine->monadGetInfo(loadedA, &loadedId, &loadedCount, &loadedSync);
		check(loadedId == monadId, "patch load restores monad id");
		check(loadedCount == 1, "patch load restores member count");
		check(loadedSync, "patch load restores syncOutputs");
		std::vector<int> loadedShared = loadedEnv.engine->monadGetSharedParamIds(loadedA);
		check(loadedShared.size() == 2 && loadedShared[0] == 0 && loadedShared[1] == 1, "patch load restores sharedParams mask");
		check(loadedA->params[0].getValue() == 4.f && loadedA->params[1].getValue() == 7.f, "patch load restores params");
	}

	// Legacy full patch without any monad fields loads unlinked.
	json_t* legacyPatchJ = json_deep_copy(patchJ);
	json_t* modulesJ = json_object_get(legacyPatchJ, "modules");
	if (modulesJ) {
		size_t i;
		json_t* mJ;
		json_array_foreach(modulesJ, i, mJ) {
			json_object_del(mJ, "monad");
		}
	}
	TestEnv legacyEnv;
	legacyEnv.engine->fromJson(legacyPatchJ);
	TestModule* legacyLoaded = dynamic_cast<TestModule*>(legacyEnv.engine->getModule(a->id));
	check(legacyLoaded != NULL, "legacy patch loads module");
	if (legacyLoaded) {
		check(!legacyEnv.engine->monadIsLinked(legacyLoaded), "legacy patch module unlinked");
		check(legacyLoaded->params[0].getValue() == 4.f && legacyLoaded->params[1].getValue() == 7.f, "legacy patch preserves params");
	}
	json_decref(legacyPatchJ);
	json_decref(patchJ);

	// Batch patch load: when saved member params disagree, the lowest module ID
	// (deterministic leader) wins, independent of module array order.
	{
		TestEnv tmp;
		TestModule* high = addModule(tmp.engine, testModel, 200);
		TestModule* low = addModule(tmp.engine, testModel, 100);
		tmp.engine->monadCreate(high);
		std::string id;
		int count = 0;
		bool syncFlag = false;
		tmp.engine->monadGetInfo(high, &id, &count, &syncFlag);
		tmp.engine->monadJoin(low, id);
		tmp.engine->monadSetParamShared(high, 0, true);
		// Raw writes simulate inconsistent/hand-edited saved params. Only param 0
		// is shared; param 1 must remain per-instance independent after load.
		high->params[0].setValue(7.f);
		low->params[0].setValue(2.f);
		high->params[1].setValue(7.f);
		low->params[1].setValue(3.f);

		json_t* inconsistentRoot = json_object();
		json_t* inconsistentModules = json_array();
		json_array_append_new(inconsistentModules, tmp.engine->moduleToJson(high));
		json_array_append_new(inconsistentModules, tmp.engine->moduleToJson(low));
		json_object_set_new(inconsistentRoot, "modules", inconsistentModules);
		json_object_set_new(inconsistentRoot, "cables", json_array());

		TestEnv inconsistentEnv;
		inconsistentEnv.engine->fromJson(inconsistentRoot);
		json_decref(inconsistentRoot);
		TestModule* loadedHigh = dynamic_cast<TestModule*>(inconsistentEnv.engine->getModule(200));
		TestModule* loadedLow = dynamic_cast<TestModule*>(inconsistentEnv.engine->getModule(100));
		check(loadedHigh && loadedLow, "inconsistent patch loads both members");
		check(loadedHigh && loadedLow && loadedHigh->params[0].getValue() == 2.f && loadedLow->params[0].getValue() == 2.f,
		      "batch load snaps shared param to lowest module ID leader value");
		check(loadedHigh && loadedLow && loadedHigh->params[1].getValue() == 7.f && loadedLow->params[1].getValue() == 3.f,
		      "batch load leaves unshared params per-instance");
		std::vector<int> inconsistentShared = loadedHigh ? inconsistentEnv.engine->monadGetSharedParamIds(loadedHigh) : std::vector<int>();
		check(inconsistentShared.size() == 1 && inconsistentShared[0] == 0, "batch load restores lowest-ID leader shared mask");
		check(loadedHigh && loadedLow && inconsistentEnv.engine->monadIsLinked(loadedHigh) && inconsistentEnv.engine->monadIsLinked(loadedLow),
		      "inconsistent patch restores monad membership");
	}
}


static void testOutputSynchronization() {
	TestEnv env;
	TestModule* a = addModule(env.engine, testModel, 100);
	TestModule* b = addModule(env.engine, testModel, 200);
	env.engine->monadCreate(a);
	std::string monadId;
	int count = 0;
	bool sync = false;
	env.engine->monadGetInfo(a, &monadId, &count, &sync);
	env.engine->monadJoin(b, monadId);
	check(env.engine->monadSetParamShared(a, 0, true), "share param 0 for output test");
	env.engine->setParamValue(a, 0, 2.f);

	// Configure differing channel counts / states.
	a->counter = 1;
	b->counter = 50;
	a->outputs[0].channels = 2;
	a->outputs[0].setVoltage(1.f, 0);
	a->outputs[0].setVoltage(2.f, 1);
	b->outputs[0].channels = 1;
	b->outputs[0].setVoltage(-5.f, 0);
	a->outputs[1].channels = 1;
	b->outputs[1].channels = 0;

	env.engine->stepBlock(1);
	check(a->outputs[0].getVoltage(0) != b->outputs[0].getVoltage(0), "outputs diverge when sync disabled");
	check(b->outputs[0].channels == 1, "disconnected/channel state untouched while sync disabled");

	check(env.engine->monadSetSyncOutputs(a, true), "enable output sync");
	env.engine->monadGetInfo(b, &monadId, &count, &sync);
	check(sync, "sync flag visible from follower");
	a->counter = 10;
	b->counter = 90;
	// Restore leader channel setup modified only by initial test step.
	a->outputs[0].channels = 2;
	b->outputs[0].channels = 1;
	a->outputs[1].channels = 1;
	b->outputs[1].channels = 0;
	env.engine->stepBlock(1);

	check(b->outputs[0].getVoltage(0) == a->outputs[0].getVoltage(0), "sync copies output 0 channel 0 leader->follower");
	check(b->outputs[0].getVoltage(1) == a->outputs[0].getVoltage(1), "sync copies output 0 channel 1 leader->follower");
	check(b->outputs[0].channels == a->outputs[0].channels, "sync mirrors channel count to connected follower");
	check(b->outputs[1].channels == 0 && b->outputs[1].getVoltage(0) == 0.f, "disconnected follower stays 0 channels and 0V");

	// Leader output disconnected while follower is connected: skip per-port
	// sync so the follower keeps its own valid computed output.
	a->outputs[1].channels = 0;
	b->outputs[1].channels = 1;
	a->counter = 10;
	b->counter = 50;
	float expectedFollower = 50.f + a->params[0].getValue() + 1.f;
	float expectedLeader = 10.f + a->params[0].getValue() + 1.f;
	env.engine->stepBlock(1);
	check(b->outputs[1].getVoltage(0) == expectedFollower && expectedFollower != expectedLeader,
	      "leader-disconnected port does not overwrite connected follower output");
	check(b->outputs[1].channels == 1, "leader-disconnected port keeps follower channels");
	// Restore the leader-connected setup for subsequent assertions.
	a->outputs[1].channels = 1;
	b->outputs[1].channels = 0;

	// Poly -> mono transition clears follower channels above the new count.
	a->outputs[0].channels = 2;
	b->outputs[0].channels = 2;
	a->outputs[0].setVoltage(1.f, 0);
	a->outputs[0].setVoltage(2.f, 1);
	a->outputs[0].setVoltage(99.f, 2);
	env.engine->stepBlock(1);
	check(b->outputs[0].channels == 2, "poly sync precedes transition check");
	a->outputs[0].channels = 1;
	b->outputs[0].channels = 2;
	env.engine->stepBlock(1);
	check(b->outputs[0].channels == 1, "sync mirrors mono channel count");
	check(b->outputs[0].getVoltage(0) == a->outputs[0].getVoltage(0), "sync copies channel 0 on transition");
	check(b->outputs[0].getVoltage(1) == 0.f && b->outputs[0].getVoltage(2) == 0.f, "sync zeroes channels above channel count");

	// Multi-threaded Engine stepping still synchronizes outputs after the worker barrier.
	int oldThreadCount = settings::threadCount;
	settings::threadCount = 2;
	a->counter = 4;
	b->counter = 80;
	a->outputs[0].channels = 2;
	b->outputs[0].channels = 1;
	env.engine->stepBlock(2);
	check(b->outputs[0].getVoltage(0) == a->outputs[0].getVoltage(0), "multi-threaded stepping syncs output channel 0");
	check(b->outputs[0].channels == 2, "multi-threaded stepping syncs output channels");
	settings::threadCount = oldThreadCount;

	// Disabling sync allows outputs to diverge again on the next frame.
	check(env.engine->monadSetSyncOutputs(b, false), "disable output sync from follower");
	a->counter = 10;
	b->counter = 90;
	env.engine->stepBlock(1);
	check(a->outputs[0].getVoltage(0) != b->outputs[0].getVoltage(0), "outputs diverge after sync disabled");

	// Lower-ID joining member becomes deterministic leader; its params snap first.
	env.engine->monadSetSyncOutputs(a, true);
	env.engine->setParamValue(a, 0, 3.f);
	TestModule* c = addModule(env.engine, testModel, 50);
	c->getParamQuantity(0)->setImmediateValue(8.f);
	check(env.engine->monadJoin(c, monadId), "lower-ID module joins group");
	check(c->params[0].getValue() == 3.f, "lower-ID joiner snaps to group params before becoming leader");
	a->counter = 0;
	b->counter = 0;
	c->counter = 77;
	a->outputs[0].channels = 1;
	b->outputs[0].channels = 1;
	c->outputs[0].channels = 2;
	env.engine->stepBlock(1);
	check(a->outputs[0].getVoltage(0) == c->outputs[0].getVoltage(0), "lowest module ID is output sync leader (A mirrors C)");
	check(b->outputs[0].getVoltage(0) == c->outputs[0].getVoltage(0), "lowest module ID is output sync leader (B mirrors C)");
	check(a->outputs[0].channels == 2 && b->outputs[0].channels == 2, "channels mirror leader channel count");
}


static void testSmoothing() {
	TestEnv env;
	TestModule* a = addModule(env.engine, testModel, 100);
	TestModule* b = addModule(env.engine, testModel, 200);
	env.engine->monadCreate(a);
	std::string monadId;
	int count = 0;
	bool sync = false;
	env.engine->monadGetInfo(a, &monadId, &count, &sync);
	env.engine->monadJoin(b, monadId);
	check(env.engine->monadSetParamShared(a, 0, true), "share param 0 for smoothing test");
	env.engine->setParamValue(a, 0, 0.f);

	// Param 0 has smoothEnabled = true, so ParamQuantity::setValue starts smoothing.
	a->getParamQuantity(0)->setValue(8.f);
	check(env.engine->getParamSmoothValue(a, 0) == 8.f, "smooth target set on A");
	check(env.engine->getParamSmoothValue(b, 0) == 8.f, "smooth target visible from monad peer B");
	check(a->params[0].getValue() == b->params[0].getValue(), "members start smoothing from equal value");

	for (int i = 0; i < 50; i++)
		env.engine->stepBlock(1);
	check(a->params[0].getValue() == b->params[0].getValue(), "members stay equal during smoothing");
	check(a->params[0].getValue() > 0.f && a->params[0].getValue() < 8.f, "smoothing moves gradually");

	// Retarget by dragging another member: continues from shared current value.
	float current = a->params[0].getValue();
	b->getParamQuantity(0)->setValue(9.f);
	check(env.engine->getParamSmoothValue(a, 0) == 9.f, "retarget visible from A");
	check(env.engine->getParamSmoothValue(b, 0) == 9.f, "retarget visible from B");
	check(a->params[0].getValue() == b->params[0].getValue(), "retarget keeps members equal");
	check(b->params[0].getValue() == current, "retarget does not jump to old/new target");

	for (int i = 0; i < 30; i++) {
		env.engine->stepBlock(1024);
		check(a->params[0].getValue() == b->params[0].getValue(), "members remain equal across smoothing blocks");
	}
	check(a->params[0].getValue() == 9.f && b->params[0].getValue() == 9.f, "smoothing finishes at target on all members");

	// Snap + smoothing on a shared parameter: intermediate ramp values stay
	// fractional and identical on every member instead of followers rounding.
	env.engine->setParamValue(a, 1, 0.f);
	check(env.engine->monadSetParamShared(a, 1, true), "share snapped param 1 for smoothing test");
	a->getParamQuantity(1)->smoothEnabled = true;
	a->getParamQuantity(1)->setValue(9.6f);
	check(env.engine->getParamSmoothValue(a, 1) == 10.f, "snapped smooth target is 10");
	env.engine->stepBlock(1);
	check(a->params[1].getValue() == b->params[1].getValue(), "snap+smooth members stay identical during ramp");
	check(a->params[1].getValue() > 0.f && a->params[1].getValue() < 10.f, "snap+smooth ramp is fractional on source and peers");
	a->getParamQuantity(1)->smoothEnabled = false;
	env.engine->setParamValue(a, 1, 0.f);
	env.engine->monadSetParamShared(a, 1, false);

	// Direct set during smoothing cancels smoothing for the whole group.
	a->getParamQuantity(0)->setValue(2.f);
	for (int i = 0; i < 100; i++)
		env.engine->stepBlock(1);
	env.engine->setParamValue(b, 0, 1.f);
	check(a->params[0].getValue() == 1.f && b->params[0].getValue() == 1.f, "direct set cancels smoothing and propagates");
	env.engine->stepBlock(128);
	check(a->params[0].getValue() == 1.f && b->params[0].getValue() == 1.f, "cancelled smoothing does not overwrite group value");
}


static void testDeterministicBatchAndFailedReload() {
	// Same monad ID across different models is rejected deterministically,
	// independent of module array order (all modules unlinked).
	for (int order = 0; order < 2; order++) {
		TestEnv env;
		TestModule* a = addModule(env.engine, testModel, 100);
		TestModule* o = addModule(env.engine, otherModel, 200);
		json_t* aJ = env.engine->moduleToJson(a);
		json_t* oJ = env.engine->moduleToJson(o);
		json_t* aMonad = json_object();
		json_object_set_new(aMonad, "id", json_string("mixed-model-monad"));
		json_object_set_new(aJ, "monad", aMonad);
		json_t* oMonad = json_object();
		json_object_set_new(oMonad, "id", json_string("mixed-model-monad"));
		json_t* shared = json_array();
		json_array_append_new(shared, json_integer(0));
		json_object_set_new(oMonad, "sharedParams", shared);
		json_object_set_new(oJ, "monad", oMonad);
		json_t* rootJ = json_object();
		json_t* modulesJ = json_array();
		if (order == 0) {
			json_array_append_new(modulesJ, aJ);
			json_array_append_new(modulesJ, oJ);
		}
		else {
			json_array_append_new(modulesJ, oJ);
			json_array_append_new(modulesJ, aJ);
		}
		json_object_set_new(rootJ, "modules", modulesJ);
		json_object_set_new(rootJ, "cables", json_array());
		TestEnv loaded;
		loaded.engine->fromJson(rootJ);
		json_decref(rootJ);
		TestModule* la = (TestModule*) loaded.engine->getModule(100);
		TestModule* lo = (TestModule*) loaded.engine->getModule(200);
		check(la && lo, "mixed-model patch loads both modules");
		check(la && lo && !loaded.engine->monadIsLinked(la) && !loaded.engine->monadIsLinked(lo),
		      "mixed-model monad ID unlinks all modules deterministically");
		check(loaded.engine->monadGetGroupIds(NULL).empty(), "mixed-model monad group is not created");
	}

	// Failed moduleFromJson (model mismatch) must restore the previous monad
	// membership/mask/sync instead of leaving the module detached.
	TestEnv env;
	TestModule* a = addModule(env.engine, testModel, 100);
	TestModule* b = addModule(env.engine, testModel, 200);
	env.engine->monadCreate(a);
	std::string id;
	int count = 0;
	bool sync = false;
	env.engine->monadGetInfo(a, &id, &count, &sync);
	env.engine->monadJoin(b, id);
	env.engine->monadSetParamShared(a, 0, true);
	env.engine->monadSetSyncOutputs(a, true);
	TestModule* other = addModule(env.engine, otherModel, 300);
	json_t* otherJ = env.engine->moduleToJson(other);
	env.engine->removeModule(other);
	delete other;
	bool threw = false;
	try {
		env.engine->moduleFromJson(b, otherJ);
	}
	catch (Exception&) {
		threw = true;
	}
	json_decref(otherJ);
	check(threw, "moduleFromJson rejects a mismatched model");
	check(env.engine->monadIsLinked(b), "failed reload keeps module linked");
	env.engine->monadGetInfo(b, &id, &count, &sync);
	check(count == 2 && sync, "failed reload preserves member count and sync flag");
	std::vector<int> shared = env.engine->monadGetSharedParamIds(b);
	check(shared.size() == 1 && shared[0] == 0, "failed reload preserves shared mask");

	// Same failed reload on the sole member recreates its group with mask/sync.
	env.engine->monadUnlink(b);
	env.engine->monadUnlink(a);
	TestModule* c = addModule(env.engine, testModel, 400);
	env.engine->monadCreate(c);
	env.engine->monadGetInfo(c, &id, &count, &sync);
	env.engine->monadSetParamShared(c, 0, true);
	env.engine->monadSetSyncOutputs(c, true);
	std::string soleId = id;
	TestModule* other2 = addModule(env.engine, otherModel, 500);
	json_t* other2J = env.engine->moduleToJson(other2);
	env.engine->removeModule(other2);
	delete other2;
	threw = false;
	try {
		env.engine->moduleFromJson(c, other2J);
	}
	catch (Exception&) {
		threw = true;
	}
	json_decref(other2J);
	check(threw, "sole-member moduleFromJson rejects mismatched model");
	env.engine->monadGetInfo(c, &id, &count, &sync);
	check(env.engine->monadIsLinked(c) && id == soleId && count == 1 && sync,
	      "failed sole-member reload recreates group with same id/sync");
	shared = env.engine->monadGetSharedParamIds(c);
	check(shared.size() == 1 && shared[0] == 0, "failed sole-member reload preserves shared mask");
}


static void testIndependentEngines() {
	TestEnv envA;
	TestEnv envB;
	contextSet(envA.ctx);
	TestModule* a1 = addModule(envA.engine, testModel, 100);
	TestModule* b1 = addModule(envA.engine, testModel, 200);
	contextSet(envB.ctx);
	TestModule* a2 = addModule(envB.engine, testModel, 100);
	TestModule* b2 = addModule(envB.engine, testModel, 200);

	contextSet(envA.ctx);
	envA.engine->monadCreate(a1);
	std::string idA;
	int countA = 0;
	bool syncA = false;
	envA.engine->monadGetInfo(a1, &idA, &countA, &syncA);
	envA.engine->monadJoin(b1, idA);
	envA.engine->monadSetParamShared(a1, 0, true);

	contextSet(envB.ctx);
	envB.engine->monadCreate(a2);
	std::string idB;
	int countB = 0;
	bool syncB = false;
	envB.engine->monadGetInfo(a2, &idB, &countB, &syncB);
	envB.engine->monadJoin(b2, idB);
	envB.engine->monadSetParamShared(a2, 0, true);

	check(idA != idB, "independent engines generate separate monad IDs");
	check(envA.engine->monadGetGroupIds(testModel).size() == 1, "engine A has one group");
	check(envB.engine->monadGetGroupIds(testModel).size() == 1, "engine B has one group");

	envA.engine->setParamValue(a1, 0, 3.25f);
	check(b1->params[0].getValue() == 3.25f, "engine A propagates within A");
	check(a2->params[0].getValue() == 0.f && b2->params[0].getValue() == 0.f, "engine A param change does not leak to B");
	envB.engine->setParamValue(b2, 0, 7.75f);
	check(a2->params[0].getValue() == 7.75f, "engine B propagates within B");
	check(a1->params[0].getValue() == 3.25f && b1->params[0].getValue() == 3.25f, "engine B param change does not leak to A");

	// Cross-engine join by ID must fail.
	contextSet(envA.ctx);
	check(!envA.engine->monadJoin(a1, idB), "cannot join another engine's monad ID");

	// Same monad ID text in two engines is still isolated (e.g., same patch loaded twice).
	TestEnv envC;
	TestEnv envD;
	TestModule* c = addModule(envC.engine, testModel, 100);
	TestModule* d = addModule(envC.engine, testModel, 200);
	envC.engine->monadCreate(c);
	std::string idC;
	int countC = 0;
	bool syncC = false;
	envC.engine->monadGetInfo(c, &idC, &countC, &syncC);
	envC.engine->monadJoin(d, idC);
	envC.engine->monadSetParamShared(c, 0, true);
	envC.engine->setParamValue(c, 0, 5.f);
	json_t* patchJ = envC.engine->toJson();
	envD.engine->fromJson(patchJ);
	json_decref(patchJ);
	TestModule* c2 = dynamic_cast<TestModule*>(envD.engine->getModule(100));
	TestModule* d2 = dynamic_cast<TestModule*>(envD.engine->getModule(200));
	check(c2 && d2 && envD.engine->monadIsLinked(c2) && envD.engine->monadIsLinked(d2), "same patch loaded into second engine restores its own group");
	std::vector<int> loadedSharedD = c2 ? envD.engine->monadGetSharedParamIds(c2) : std::vector<int>();
	check(loadedSharedD.size() == 1 && loadedSharedD[0] == 0, "loaded duplicate engine restores shared mask");
	envC.engine->setParamValue(c, 0, 8.f);
	check(c2 && d2 && c2->params[0].getValue() == 5.f && d2->params[0].getValue() == 5.f, "loaded duplicate engine does not cross-talk");
	// Foreign module pointers passed to another Engine never read or mutate
	// the owning Engine's monad group.
	contextSet(envA.ctx);
	check(!envA.engine->monadIsLinked(a2), "engine A reports foreign linked module unlinked");
	std::string foreignId;
	int foreignCount = 0;
	bool foreignSync = false;
	check(!envA.engine->monadGetInfo(a2, &foreignId, &foreignCount, &foreignSync), "engine A has no monad info for foreign module");
	check(!envA.engine->monadIsParamShared(a2, 0), "engine A sees foreign shared param as unshared");
	check(envA.engine->monadGetSharedParamIds(a2).empty(), "engine A sees empty mask for foreign module");
	float oldB = b2 ? b2->params[0].getValue() : 0.f;
	envA.engine->setParamValue(a2, 0, 9.5f);
	check(b2 && b2->params[0].getValue() == oldB, "foreign Engine setParamValue does not propagate into owning monad");
	envB.engine->setParamValue(a2, 0, oldB);

	envD.engine->removeModule(c2);
	envD.engine->removeModule(d2);
	delete c2;
	delete d2;
	check(envC.engine->monadIsLinked(c), "clearing loaded duplicate engine does not affect source engine");
}


int main() {
	testInitPluginRegistry();

	testCreateDuplicateAndParams();
	testNaming();
	testMultiModuleHistory();
	testJsonPersistenceAndLegacy();
	testDeterministicBatchAndFailedReload();
	testOutputSynchronization();
	testSmoothing();
	testIndependentEngines();

	// Cleanup test temp user dir.
	std::string userDir = asset::userDir;
	if (!userDir.empty())
		system::removeRecursively(userDir);

	if (failures) {
		std::fprintf(stderr, "%d monad test(s) failed\n", failures);
		return 1;
	}
	std::printf("monad tests passed\n");
	return 0;
}
