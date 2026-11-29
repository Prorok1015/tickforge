# Browser-only research workspace

The web client uses the existing C++ replay and simulation engine, compiled to
WebAssembly. A Web Worker reads selected Tickforge CSV recordings and editable
TOML configuration. The workspace runs replay, scenario comparison, and parameter
search. Reports can be opened or exported as JSON. Scenario and eligible search
candidate configurations can be loaded into replay or downloaded as TOML.
User recordings and configurations stay in browser memory.
The browser application lives in the top-level `web/` directory and uses the
shared C++ libraries from `src/`: `web/engine/` is the C++ bridge compiled to
`tickforge-research.mjs`/`.wasm`, and `web/ui/` is the TypeScript interface built with
Vite.

## Build and run

Activate an Emscripten SDK with a C++20 standard library that supports
`std::format`, and install Node.js 20 or newer. From the repository root, build the
engine; CMake writes it and the sample inputs to `out/build/web/web/public`:

```sh
emcmake cmake -S . -B out/build/web -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build out/build/web
```

Then build and serve the interface. Vite uses the engine directory as its public
assets; set `TICKFORGE_ENGINE_DIR` if the engine was built elsewhere:

```sh
cd web/ui
npm ci
npm run dev        # development server with reload, http://localhost:5173
npm run build      # type check and production build into web/ui/dist
npm run preview    # serve the production build, http://localhost:4173
```

Open the workspace, choose **Load sample**, and
select **Run replay**. The sample should produce four market events, two fills,
an ending equity of `100.00179800 USDT`, and P&L of `+0.00179800 USDT`.
The HTTP server only serves static assets.

Switch to **Compare scenarios** to compare the three fee assumptions against
the standard-fee baseline. In **Parameter search**, the sample supplies a separate
held-out recording. Candidates are ranked on the training data. Test metrics
are displayed separately. The workspace rejects identical files and overlapping
recording ranges when timestamps are available.

The browser accepts built-in strategy policies configured through TOML. To
verify the research bridge on the native toolchain, configure a native build with
`-DTICKFORGE_BUILD_WEB_REPLAY_CHECK=ON` and run `ctest -R web_ --output-on-failure`.
To test the interface in a real browser, build the engine and the interface, then
run the Playwright suite (`npx playwright install chromium` once):

```sh
cd web/ui
npm run build
npm run e2e
```

## Roadmap

The [platform plan](platform-plan.md) describes the path from this prototype to
the main web workspace: browser live paper trading and recording, charts, a native
server, testnet, and real latency measurements.

Future work also includes local authoring and sandboxed execution of custom strategy
code. The compiled engine and the user strategy will be separate WebAssembly
modules; the browser runs the strategy module with its own WebAssembly engine, so
an instrumentation pass (gas metering) must keep the instruction budget of native
runs.

Future server phases can consume versioned strategy packages for Paper, Testnet,
and explicitly approved production execution. Those phases are outside this web
client milestone, along with exchange credentials, order submission, and server
compilation. Native strategy builds and Linux performance work are independent
follow-ups driven by measurements.
