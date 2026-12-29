# LoopRigger Architecture

LoopRigger is built as a component-oriented C++ product. Each component owns
its public component API, implementation, tests, and local documentation.
The top-level `include/loop_rigger` directory is reserved for a future SDK
facade, not for component internals.

Component boundaries are mandatory product architecture, not directory
conventions. Components may communicate only through narrow public APIs.

The FL Studio reference system and native replacement target are recorded in
`docs/fl-studio-system-analysis.md`.

## Component Layout

```text
components/<component>/
  api/              public API consumed by other components
  src/              component implementation
  tests/
    unit_tests/     focused tests for internal algorithms
    component_tests/ tests through the component API
  docs/             ownership notes and contracts
```

Every product capability that owns state or behavior must belong to one
component. New substantial capabilities must not be implemented directly in an
application entry point or in a generic shared helper directory.

## Component Boundary Contract

The following rules apply to every component:

- Only headers below `components/<component>/api/` are public. A component may
  include another component only through that directory.
- Files below `src/` are private, even if they contain reusable-looking classes.
  Another component must not include them, compile them into its own target, or
  depend on their concrete types.
- Each component is represented by its own CMake target. Cross-component
  dependencies must be declared with `target_link_libraries`; adding another
  component's `src/` directory to include paths is forbidden.
- Public APIs should expose commands, immutable snapshots, value types, events,
  and small capability interfaces. They should not expose implementation
  containers, JUCE widgets, plugin instances, threads, locks, or mutable global
  state.
- APIs must be narrow and capability-oriented. Do not add a broad context,
  service locator, or `getEverything()` facade to avoid designing a contract.
- Dependency cycles are forbidden. If two components appear to require each
  other, extract the shared contract into the lower-level owner or introduce a
  small dedicated component.
- Generic `common`, `utils`, and `helpers` components are forbidden. Code moves
  to the component that owns the concept. A genuinely shared stable concept
  receives a named component and a documented API.
- Threading and realtime guarantees are part of the API contract. Every method
  callable from the audio thread must be explicitly documented as realtime-safe
  and must not allocate, lock, perform I/O, or call scripting/UI code.
- Ownership crosses a boundary through values, handles, commands, or events;
  raw ownership pointers and mutable references to another component's state do
  not cross component boundaries.
- External frameworks stay at adapters. Core musical behavior must not depend
  on JUCE, Python, a MIDI backend, a file format, or a specific VST host API.

Each component keeps its own documentation and tests:

- `docs/README.md` defines responsibility, non-responsibility, public API,
  dependencies, threading model, and important invariants.
- `tests/unit_tests/` may test private algorithms within the component target.
- `tests/component_tests/` exercise behavior only through the public API and
  are the executable contract for other components.

Applications under `apps/` are composition roots. They may construct components,
connect APIs, translate platform callbacks, and render state. They must not own
musical domain logic, loop tape algorithms, routing policy, latency compensation,
or controller behavior. In particular, the current tape/audio logic in the JUCE
application is prototype code that must move into the `audio` component as that
engine matures.

Current components:

- `core`: engine state, commands, loopers, and performance state transitions.
- `control`: controller widgets, MIDI/widget events, controller profiles, and
  event-to-command mapping.
- `profile_io`: JSON loading for controller profiles and control-surface
  layouts.
- `scripting`: Python control-adapter host for FL Studio-style device scripts.
- `virtual_devices`: device descriptors, virtual surfaces, and pseudo-device
  events independent of a concrete renderer.
- `plugin_host`: plugin metadata catalog and scanner API, with optional JUCE
  scanner implementation.
- `audio`: SDK-independent offline audio processing helpers, with realtime
  engine, loop buffers, transport, and routing planned next.

Reserved components:

- `midi`: physical MIDI input/output ports, device matching, and MIDI learn.
- `ui_model`: product state snapshots prepared for UI renderers.
- `juce_app`: JUCE standalone product window and pseudo-device renderer.

## Dependency Direction

The intended dependency graph is one-way:

```text
core
  <- control
  <- profile_io
  <- scripting
  <- virtual_devices
  <- midi
  <- audio
  <- plugin_host
  <- ui_model
  <- juce_app
```

More specifically:

- `core` must not depend on JUCE, Python, MIDI backends, plugin hosting, or
  file formats.
- `control` may depend on `core` command types and produces `core` commands.
- `profile_io` may depend on `control` and `core` data types, but not on JUCE.
- `scripting` is a control adapter. It may translate MIDI/widget events into
  actions, but it must not run inside realtime audio callbacks.
- `juce_app` may consume all API components, but no component should depend on
  `juce_app`.

## Python Device Scripting

Python scripting is the official adapter layer for custom controllers and
virtual devices. It follows the same role as FL Studio MIDI scripts: fast
iteration on mappings, modes, pages, modifiers, and feedback without rebuilding
the C++ product.

Python scripts are allowed to:

- describe a device and its logical controls;
- translate physical MIDI events into control actions;
- translate pseudo-device widget events into control actions;
- keep per-device mode/page/modifier state;
- drive MIDI LED or pseudo-device feedback from engine state.

Python scripts are not allowed to:

- process audio buffers;
- host or process plugins;
- run inside the audio callback;
- own timing-critical loop state.

The future event flow should be:

```text
physical MIDI event -> midi -> scripting -> control command -> core
pseudo widget event -> virtual_devices -> scripting -> control command -> core
engine state change -> scripting -> MIDI/pseudo feedback
```

The first scripting implementation is an optional embedded Python target behind
the narrow C++ `ScriptHost` API. Dynamic C++ device plugins are intentionally
deferred because a cross-platform C++ DLL/SO ABI would add packaging and
compatibility cost early.

## Data Ownership

Shared data currently lives under:

```text
data/controller_profiles/
data/control_surfaces/
```

Longer term, device-owned data should move toward device packages:

```text
devices/<device-id>/
  device.json
  layout.json
  script.py
```

The C++ product should continue to support declarative-only devices where no
`script.py` is present.

The initial package manifest may reference shared files while the schemas
stabilize:

```json
{
  "id": "yaeltex.livelooping",
  "displayName": "Yaeltex LiveLooping",
  "controllerProfile": "../../data/controller_profiles/yaeltex_livelooping.json",
  "controlSurface": "../../data/control_surfaces/yaeltex_livelooping.json",
  "script": "script.py"
}
```
