import { defineConfig } from "vite";
import { fileURLToPath } from "node:url";

// The engine (tickforge-research.mjs/.wasm) and the sample inputs are built by CMake with
// Emscripten into out/build/web/web/public; Vite serves that directory as public assets.
// TICKFORGE_ENGINE_DIR points elsewhere when the build directory differs.
const engineDir = process.env.TICKFORGE_ENGINE_DIR ?? fileURLToPath(new URL("../../out/build/web/web/public", import.meta.url));

export default defineConfig({
  base: "./",
  publicDir: engineDir,
  build: { outDir: "dist", emptyOutDir: true, target: "es2022" },
  worker: { format: "es" },
});
