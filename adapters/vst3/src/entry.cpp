#include "cids.h"
#include "plugin.h"

#include "public.sdk/source/main/pluginfactory.h"
#include "pluginterfaces/vst/ivstcomponent.h"
#include "pluginterfaces/vst/ivstaudioprocessor.h"

#define stringPluginName "Rack VST3"
#define stringPluginInstrumentName "Rack VST3 Instrument"
#define stringCompanyName "Rack"
#define stringCompanyWeb "https://vcvrack.com/"
#define stringCompanyEmail "support@vcvrack.com"
#define stringPluginVersion "2.6.6"

using namespace Steinberg::Vst;

BEGIN_FACTORY_DEF(stringCompanyName, stringCompanyWeb, stringCompanyEmail)

	DEF_CLASS2(INLINE_UID_FROM_FUID(rackvst3::kRackFxProcessorUID),
	           PClassInfo::kManyInstances,
	           kVstAudioEffectClass,
	           stringPluginName,
	           0,
	           "Fx",
	           stringPluginVersion,
	           kVstVersionString,
	           rackvst3::createFxInstance)

	DEF_CLASS2(INLINE_UID_FROM_FUID(rackvst3::kRackInstrumentProcessorUID),
	           PClassInfo::kManyInstances,
	           kVstAudioEffectClass,
	           stringPluginInstrumentName,
	           0,
	           "Instrument|Synth",
	           stringPluginVersion,
	           kVstVersionString,
	           rackvst3::createInstrumentInstance)

END_FACTORY
