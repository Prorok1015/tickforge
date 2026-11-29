self.onmessage = async ({ data: { mode, recording, config, researchConfig, holdout } }) => {
  try {
    const { default: createEngine } = await import("./tickforge-research.mjs");
    const engine = await createEngine();
    engine.FS.writeFile("/recording.csv", new Uint8Array(await recording.arrayBuffer()));
    engine.FS.writeFile("/strategy.toml", config);
    const files = ["/recording.csv", "/strategy.toml"];
    if (mode !== "replay") {
      engine.FS.writeFile("/research.toml", researchConfig);
      files.push("/research.toml");
    }
    if (mode === "optimize") {
      engine.FS.writeFile("/test.csv", new Uint8Array(await holdout.arrayBuffer()));
      files.splice(1, 0, "/test.csv");
    }
    const json = engine.ccall(`tickforge_${mode}`, "string", files.map(() => "string"), files);
    self.postMessage(JSON.parse(json));
  } catch (error) {
    self.postMessage({ error: error.message || String(error) });
  }
};
