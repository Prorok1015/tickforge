"use strict";

const repository = "Prorok1015/tickforge";
const releasesUrl = "https://github.com/" + repository + "/releases";
const platform = document.querySelector("#platform");
const architecture = document.querySelector("#architecture");
const x86Label = document.querySelector("#x86-label");
const armLabel = document.querySelector("#arm-label");
const button = document.querySelector("#download-button");
const status = document.querySelector("#release-status");
const replay = document.querySelector("#replay-command");
const installTitle = document.querySelector("#install-title");
const installDetail = document.querySelector("#install-detail");
const installCommand = document.querySelector("#install-command");
const installers = {
  linux: ["APT", "For Ubuntu and Debian, including WSL. Requires the Tickforge APT repository.", "sudo apt install tickforge"],
  macos: ["Homebrew", "For Apple silicon and Intel Macs. Requires a published Homebrew formula.", "brew install tickforge"],
  windows: ["WinGet", "For native Windows. Requires a published WinGet package under this ID.", "winget install --id Prorok1015.Tickforge --exact"],
};
let release;
let releaseError;

function renderDownload() {
  const os = platform.querySelector(":checked").value;
  const windows = os === "windows";
  architecture.hidden = windows;
  x86Label.textContent = os === "macos" ? "Intel" : "x86-64";
  armLabel.textContent = os === "macos" ? "Apple silicon" : "ARM64";
  const cpu = windows ? "x86_64" : architecture.querySelector(":checked").value;
  const target = os + "-" + cpu;
  const [manager, detail, command] = installers[os];
  installTitle.textContent = "Install with " + manager;
  installDetail.textContent = detail;
  installCommand.textContent = command;
  const extension = windows ? "zip" : "tar.gz";
  const suffix = "-" + target + "." + extension;
  const asset = release?.assets.find(item => item.name.startsWith("tickforge-") && item.name.endsWith(suffix));

  button.href = asset?.browser_download_url ?? releasesUrl;
  button.textContent = asset ? "Download archive ↓" : "Browse GitHub Releases ↗";
  status.textContent = asset?.name ?? releaseError ?? (release
    ? "The latest release has no portable archive for this platform."
    : "Looking up the latest release…");

  replay.textContent = (windows ? ".\\tickforge.exe" : "./tickforge")
    + " strategy examples/threshold-market.csv --config examples/python-strategy.toml";
}

async function getRelease() {
  try {
    const response = await fetch("https://api.github.com/repos/" + repository + "/releases/latest",
      { signal: AbortSignal.timeout(8000) });
    if (response.status === 404) {
      releaseError = "No published release was found. Check GitHub Releases for updates.";
    } else {
      if (!response.ok) throw new Error("Release request failed");
      release = await response.json();
    }
    renderDownload();
  } catch {
    releaseError = "Could not look up the latest release. Open GitHub Releases to check available downloads.";
    renderDownload();
  }
}

platform.addEventListener("change", renderDownload);
architecture.addEventListener("change", renderDownload);
renderDownload();
getRelease();

const guide = document.querySelector("#guide details");
const guideToc = document.querySelector("#guide-toc");
const guideHeadings = guide.querySelectorAll(".guide-content h2[id]");

for (const heading of guideHeadings) {
  const link = document.createElement("a");
  link.href = "#" + heading.id;
  link.textContent = heading.textContent;
  guideToc.append(link);
}
guideToc.hidden = !guideHeadings.length;

function openGuideFromLink() {
  const hash = location.hash.slice(1);
  const heading = Array.from(guideHeadings).find(item => item.id === hash);
  if (hash === "guide" || heading) {
    guide.open = true;
    heading?.scrollIntoView();
  }
}

window.addEventListener("hashchange", openGuideFromLink);
openGuideFromLink();
