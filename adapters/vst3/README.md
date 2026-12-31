# Rack VST3 adapter

Adaptateur VST3 pour Rack (branche `v2`), dans un projet séparé qui ne modifie
que le minimum du cœur de Rack.

Le code de l'adaptateur vit dans `adapters/vst3/` et est compilé par son propre
`CMakeLists.txt` en C++17 (le SDK VST3 3.8.1 demande C++17, Rack reste en
C++11). Il est lié à `libRack` et le bundle `.vst3` embarque `libRack` et les
ressources de Rack (`res/`, `Core.json`, `template.vcv`, `cacert.pem`,
`translations/`, éventuellement `Fundamental-*.vcvplugin`).

## Prérequis

- Rack compilé (`libRack.dylib` / `libRack.so` / `libRack.dll`) :
  ```sh
  make dep
  make -j libRack.dylib
  ```
- SDK VST3 **3.8.1 ou plus récent**, avec ses sous-modules `base`, `cmake`,
  `pluginterfaces`, `public.sdk` :
  ```sh
  git clone --recurse-submodules --depth 1 --branch v3.8.1_build_84 \
      https://github.com/steinbergmedia/vst3sdk.git dep/vst3sdk
  ```
  (ou pointer `VST3SDK_DIR` vers une copie existante).

## Compilation

Depuis la racine du dépôt Rack :

```sh
make vst3 VST3SDK_DIR=/chemin/vers/vst3sdk
# ou :
cmake -S adapters/vst3 -B adapters/vst3/build \
      -DRACK_DIR="$PWD" \
      -DRACK_LIB="$PWD/libRack.dylib" \
      -DRACK_RESOURCES_DIR="$PWD" \
      -DVST3SDK_DIR="$PWD/dep/vst3sdk"
cmake --build adapters/vst3/build --target RackVST3 -j
```

Le bundle est produit dans `adapters/vst3/build/VST3/Release/RackVST3.vst3`.
Sur macOS, copiez-le dans `~/Library/Audio/Plug-Ins/VST3/`.

Pour que le patch `template.vcv` par défaut charge aussi les modules
Fundamental, placez un paquet `Fundamental-*.vcvplugin` dans la racine Rack
(ou pointez `RACK_RESOURCES_DIR` vers le dossier `Contents/Resources` d'une
installation Rack existante). Sans ce paquet, le template démarre avec les
seuls modules Core.

Pour un test rapide avec une installation Rack existante, `RACK_LIB` et
`RACK_RESOURCES_DIR` peuvent pointer vers
`/Applications/VCV Rack 2 Free.app/Contents/Resources` (ou
`/Volumes/T7/Applications/...`), à condition que `libRack` contienne les ajouts
de l'adaptateur (constructeur `Window::Backend`, presse-papiers).

## Multi-instance dans un DAW

L'adaptateur gère déjà un `rack::Context` par instance (moteur, patch, scène,
automation, éditeur, état `RKV3`), mais `libRack`, le registre de plugins, le
navigateur, les réglages, le clavier MIDI et le mutex UI restent des services
process-global. La proposition d'architecture (audit, options, proxy VST3 +
process helper par instance, IPC audio/paramètres/éditeur, plan de migration
et critères d'acceptation) est dans
[`MULTIINSTANCE.md`](MULTIINSTANCE.md).

## Architecture

- `src/runtime.cpp` : services **process-level** de Rack, initialisés une seule
  fois et paresseusement à la création du premier composant (jamais au scan) :
  chemins d'assets du bundle VST3, settings, logger, registre de plugins,
  drivers audio/MIDI virtuels, thème. `network::init()` est appelé une fois,
  mais `library::init()` (thread de mise à jour détaché) n'est pas lancé.
  `settings::autosaveInterval = 0`, `settings::sampleRate = 0`,
  `settings::threadCount = 1`, `settings::headless = true` et
  `settings::isPlugin = true` sont forcés pour le mode plugin.
- `src/instance.cpp` : un `Context` Rack par instance VST3 (engine, scène,
  patch manager, historique, MIDI loopback), avec un dossier d'autosave
  temporaire par instance. L'état VST3 (version 2) contient l'archive du patch
  (`patch::Manager::saveAutosave()` + `system::archiveDirectory`), la table des
  slots d'automation (module/paramètre par slot) et un en-tête `RKV3`.
- `src/audio_driver.cpp` : driver audio virtuel Rack (`ID -13`, device `VST3`)
  par `Context`. Le device expose 18 entrées (16 canaux principaux + 2 canaux
  sidechain) et 16 sorties. Les modules `VCV Audio` du patch sont
  automatiquement réécrits vers ce driver au chargement du patch/état.
- `src/midi_driver.cpp` : driver MIDI virtuel Rack (`ID -13`, device `VST3`)
  par `Context`. Les événements VST3 (notes, poly pressure, SysEx, et
  CC/pitch bend/aftertouch via `IMidiMapping`) sont injectés dans les modules
  MIDI Rack ; les sorties MIDI Rack sont renvoyées dans l'event bus de sortie
  VST3.
- `src/parameter_surface.cpp` : surface d'automation **de tous les paramètres
  de tous les modules**, façon Rack Pro. Un pool fixe de 1024 slots VST3
  (ParamIDs `0..1023`) est exposé ; chaque paramètre borné d'un module reçoit
  un slot libre. Les slots des modules supprimés sont libérés puis réutilisés
  par les nouveaux modules : un clip d'automation du DAW reste attaché au
  ParamID et devient inactif, puis peut piloter arbitrairement un nouveau
  paramètre si le slot est réutilisé (même comportement et même avertissement
  que Rack Pro). Les changements de modules/paramètres déclenchent
  `restartComponent(kParamTitlesChanged | kParamValuesChanged)`. L'éditeur
  surveille les valeurs Rack et envoie `beginEdit`/`performEdit`/`endEdit` au
  DAW pour l'enregistrement d'automation et le MIDI learn du DAW ; le
  processeur applique les changements de paramètres VST3 aux paramètres Rack.
- `src/plugin.cpp` : `SingleComponentEffect` (processeur + contrôleur dans un
  seul objet, compatible avec le mode « single component » de VST3). Deux
  classes sont enregistrées dans la factory : `Rack VST3` (`Fx`) et
  `Rack VST3 Instrument` (`Instrument|Synth`). Bus : entrée principale
  multicanal (7.1 par défaut, arrangements 1..16 canaux négociables), entrée
  auxiliaire sidechain stéréo (`kAux`), sortie principale multicanal, entrée
  et sortie MIDI 16 canaux.
- `src/editor_mac.mm` : éditeur `IPlugView` natif macOS (`NSOpenGLView` +
  NanoVG de Rack). Il ne passe pas par GLFW : le contexte OpenGL est possédé
  par la vue, les événements souris/clavier sont traduits vers `EventState` de
  Rack, et une `NSTimer` pilote `Window::step()` sur le run loop principal.
  Les autres plateformes compilent `editor_other.cpp` (pas d'éditeur pour
  l'instant).
- `include/window/Window.hpp` / `src/window/Window.cpp` : ajout d'un backend
  optionnel `Window::Backend` et de méthodes presse-papiers pour que Rack
  puisse dessiner dans une vue hôte sans GLFW. `widget/event.cpp` évite les
  appels GLFW de noms de touches en mode plugin.

## Sidechain et multicanal

Le device audio virtuel expose les canaux `0..15` en entrée principale et
`16..17` en sidechain. Dans un module `VCV Audio 2`, choisissez l'offset
d'entrée `16` (menu du device) pour recevoir le sidechain. Un module
`VCV Audio 16` peut aussi être utilisé pour le bus principal (16 canaux).
Les entrées/sorties hors bus actifs sont silencieuses.

## MIDI

- Notes, note off, poly pressure et SysEx entrent par l'event bus VST3.
- Les CC, pitch bend et channel aftertouch passent par `IMidiMapping`
  (16 canaux × 128 CC + aftertouch + pitch bend). Cela nécessite un banc de
  2080 paramètres internes marqués `kIsHidden` (IDs à partir de `0x10000`),
  qui ne font pas partie des 1024 slots d'automation des modules.
- Pour le MIDI learn du DAW (mapping d'un contrôle MIDI physique vers un
  paramètre de module), il suffit d'activer l'apprentissage MIDI du DAW puis de
  bouger/cliquer le paramètre dans la fenêtre Rack : le changement est notifié
  au host via `performEdit` sur le slot correspondant.
- Les sorties MIDI Rack utilisent les événements VST3 (`NoteOn/Off`,
  `PolyPressure`, `LegacyMIDICCOutEvent` pour CC/pitch bend/aftertouch).

## Limites connues

- Isolation **in-process** uniquement : un crash d'un module ou plugin Rack tue
  le DAW ; les variables globales des plugins Rack tiers restent partagées
  entre instances. Une isolation process réelle demanderait un proxy VST3 +
  process helper et un protocole UI/IPC dédié ; voir
  [`MULTIINSTANCE.md`](MULTIINSTANCE.md) pour la solution proposée et son plan
  par phases.
- Une seule copie de `libRack` et une seule version de Rack par process. Les
  plugins `.vcvplugin` existants qui référencent `/tmp/Rack2/libRack.*` sont
  chargés via le mécanisme Rack existant ; le bundle doit contenir `libRack`
  dans `Contents/Resources`.
- Les drivers audio/MIDI matériels de Rack (RtAudio/RtMidi) ne sont pas
  enregistrés dans le mode plugin ; seuls le driver VST3, le loopback MIDI et
  le clavier QWERTY sont disponibles. Le sidechain et le multicanal passent
  par les bus VST3.
- `settings::threadCount` est forcé à 1 (pas de workers Rack créés depuis le
  callback audio du DAW).
- Latence déclarée : 0 (les modules Rack n'exposent pas de latence).
- Éditeur natif macOS seulement dans cette première version.
- Les paramètres sont exposés par pool de 1024 slots ; au-delà, les paramètres
  des modules ajoutés ensuite ne sont pas automatisables tant qu'un slot n'est
  pas libéré (comme Rack Pro). Les noms/assignations de slots sont rafraîchis
  depuis l'éditeur ; sans éditeur ouvert, ils sont relus au chargement d'état.
