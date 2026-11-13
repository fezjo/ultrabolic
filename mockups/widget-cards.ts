type State = "running" | "ok" | "fail";
type CardSize = "large" | "small";
type ProgressMode = "none" | "percent" | "ratio";
type Shell = "fish" | "zsh" | "bash";

interface Progress {
  text: string;
  fraction: number;
}

interface Base {
  accent: string;
  label: string;
  glyph: string;
  time: string;
  id: string;
}

interface Model extends Base {
  process: string;
  detail: string;
  progress: Progress | null;
}

interface Variant {
  id: string;
  name: string;
  note: string;
  baseline?: boolean;
  body: (model: Model) => string;
}

interface ShellInfo {
  accent: string;
  glyph: string;
  label: string;
}

interface ShellModel extends ShellInfo {
  symbol: string;
  big: string;
  bigPath: string;
  path: string;
  pathFull: string;
  pathFirst: boolean;
  full: string;
  branch: string;
  branchColor: string;
  hasRepo: boolean;
  dirty: boolean;
}

interface ShellVariant {
  id: string;
  name: string;
  note: string;
  body: (model: ShellModel) => string;
}

const BASE: Record<State, Base> = {
  running: { accent: "#fbbf24", label: "RUNNING", glyph: "●", time: "12:47", id: "pid 4821" },
  ok: { accent: "#4ade80", label: "EXIT 0", glyph: "✓", time: "04:07", id: "pid 4243" },
  fail: { accent: "#f87171", label: "EXIT 101", glyph: "✕", time: "03:13", id: "pid 4244" },
};

const PROGRESS: Record<ProgressMode, Progress | null> = {
  none: null,
  percent: { text: "83%", fraction: 0.83 },
  ratio: { text: "120/163", fraction: 120 / 163 },
};

const PRESETS = ["cargo", "rust-analyzer", "webpack-dev-server", "python3 feature_engine", "systemd-analyze"];
const PATHS = [
  "/home/fezjo/src/ultrabolic",
  "/home/fezjo/src/ultrabolic/ports/umbriel",
  "/home/fezjo/src/ultrabolic/ports/umbriel/src/layout",
  "/home/fezjo/.config/umbriel",
  "/home/fezjo/src/some-very-long-project-name/components/feature",
];
const HOME = "/home/fezjo";
const REPOS = ["/home/fezjo/src/ultrabolic", "/home/fezjo/src/some-very-long-project-name"];

const SHELLS: Record<Shell, ShellInfo> = {
  // Shell colours stay out of the process-state palette (amber/green/red).
  fish: { accent: "#38bdf8", glyph: "❯", label: "fish" },
  zsh: { accent: "#a78bfa", glyph: "%", label: "zsh" },
  bash: { accent: "#94a3b8", glyph: "$", label: "bash" },
};

function branchHash(name: string): number {
  let hash = 2166136261;
  for (let i = 0; i < name.length; i += 1) {
    hash ^= name.charCodeAt(i);
    hash = Math.imul(hash, 16777619);
  }
  return hash >>> 0;
}

function branchColor(name: string): string {
  const hue = branchHash(name) % 360;
  return `hsl(${hue} 72% 70%)`;
}

function shellSymbol(shell: Shell): string {
  if (shell === "fish") {
    return `<svg viewBox="0 0 120 80" fill="none" aria-hidden="true">
      <path d="M8 40C28 10 74 10 96 32L114 16L106 40L114 64L96 48C74 70 28 70 8 40Z" fill="currentColor"/>
      <circle cx="34" cy="34" r="4" fill="rgba(0,0,0,0.45)"/>
    </svg>`;
  }
  const prompt = shell === "zsh" ? "%" : "$";
  return `<svg viewBox="0 0 120 90" fill="none" aria-hidden="true">
    <rect x="8" y="10" width="104" height="70" rx="12" stroke="currentColor" stroke-width="6"/>
    <path d="M26 34L44 45L26 56" stroke="currentColor" stroke-width="6" stroke-linecap="round" stroke-linejoin="round"/>
    <text x="60" y="60" font-family="ui-monospace, monospace" font-size="34" font-weight="700" fill="currentColor">${prompt}</text>
  </svg>`;
}

let state: State = "running";
let size: CardSize = "large";
let program = "webpack-dev-server";
let progressMode: ProgressMode = "percent";
let shell: Shell = "fish";
let cwd = "/home/fezjo/src/ultrabolic/ports/umbriel";
let branch = "feat/widget-dark-band";
let dirty = true;

function model(): Model {
  return {
    ...BASE[state],
    process: program,
    detail: `${program} --all`,
    progress: PROGRESS[progressMode],
  };
}

function max(large: number, small: number): number {
  return size === "large" ? large : small;
}

const VARIANTS: Variant[] = [
  {
    id: "flood1",
    name: "Flood · one line",
    note: "Maximum single-line size. A long name shrinks to fit; the timer stays huge.",
    body: (m) => `
      <div class="flood-head"><span class="dot"></span><span class="status">${m.label}</span><span class="ghost-glyph">${m.glyph}</span></div>
      <div class="fit-wrap process-wrap">
        <div class="fit process" data-fit="nowrap" data-max="${max(116, 78)}" data-min="30">${m.process}</div>
      </div>
      <div class="timer-wrap">
        <div class="fit time" data-order="0" data-fit="width" data-max="${max(112, 70)}" data-min="30">${m.time}</div>
      </div>`,
  },
  {
    id: "flood2",
    name: "Flood · two lines",
    note: "Spends a second line on the process. Long names keep more size than the one-line study.",
    body: (m) => `
      <div class="flood-head"><span class="dot"></span><span class="status">${m.label}</span><span class="ghost-glyph">${m.glyph}</span></div>
      <div class="fit-wrap process-wrap">
        <div class="fit process" data-fit="wrap" data-max="${max(112, 80)}" data-min="28">${m.process}</div>
      </div>
      <div class="timer-wrap">
        <div class="fit time" data-order="0" data-fit="width" data-max="${max(92, 62)}" data-min="28">${m.time}</div>
      </div>`,
  },
  {
    id: "flood3",
    name: "Flood · timer hero",
    note: "Maximizes the timer. The process gets two lines at the bottom; state is a small row.",
    body: (m) => `
      <div class="flood-head"><span class="dot"></span><span class="status">${m.label}</span><span class="ghost-glyph">${m.glyph}</span></div>
      <div class="fit-wrap timer-hero">
        <div class="fit time" data-order="0" data-fit="nowrap" data-max="${max(140, 96)}" data-min="36">${m.time}</div>
      </div>
      <div class="fit-wrap process-wrap hero-proc">
        <div class="fit process" data-fit="wrap" data-max="${max(64, 44)}" data-min="24">${m.process}</div>
      </div>`,
  },
  {
    id: "flood4",
    name: "Flood · dark band",
    note: "The chosen card: process at the top, then one band row with the status symbol, progress bar, percentage/ratio as the hero, and elapsed as secondary. No duplicate value, no status text, no PID.",
    body: (m) => `
      <div class="ghost-glyph">${m.glyph}</div>
      <div class="fit-wrap process-wrap">
        <div class="fit process" data-fit="wrap" data-max="${max(100, 68)}" data-min="24">${m.process}</div>
      </div>
      <div class="dark-band">
        <div class="band-main">
          <span class="band-status">${m.glyph}</span>
          ${m.progress ? `
          <div class="progress-track"><span style="width:${(m.progress.fraction * 100).toFixed(1)}%"></span></div>
          <div class="band-time">
            <div class="fit time" data-order="0" data-fit="width" data-max="${max(72, 48)}" data-min="24">${m.progress.text}</div>
          </div>
          <span class="band-timer">${m.time}</span>` : `
          <div class="band-time">
            <div class="fit time" data-order="0" data-fit="width" data-max="${max(88, 56)}" data-min="26">${m.time}</div>
          </div>`}
        </div>
      </div>`,
  },
  {
    id: "flood6",
    name: "Flood · progress hero",
    note: "The extracted percentage or ratio becomes the hero. The process gets two lines and the bar closes the card.",
    body: (m) => `
      <div class="flood-head"><span class="dot"></span><span class="status">${m.label}</span><span class="ghost-glyph">${m.glyph}</span></div>
      <div class="fit-wrap progress-hero">
        <div class="fit progress-big" data-order="0" data-fit="nowrap" data-max="${max(150, 96)}" data-min="36">${m.progress ? m.progress.text : m.time}</div>
      </div>
      <div class="fit-wrap process-wrap hero-proc">
        <div class="fit process" data-fit="wrap" data-max="${max(60, 42)}" data-min="22">${m.process}</div>
      </div>
      ${m.progress ? `<div class="progress-track progress-track-bottom"><span style="width:${(m.progress.fraction * 100).toFixed(1)}%"></span></div>` : ""}`,
  },
  {
    id: "baseline",
    name: "Current card",
    note: "The current design: status, id, process, command, timer and footer. Six items at 9–36 px become unreadable at the edge.",
    baseline: true,
    body: (m) => `
      <div class="head">
        <span class="dot"></span>
        <span class="status" style="color:${m.accent}">${m.label}</span>
        <span class="id">${m.id}</span>
      </div>
      <div class="process">${m.process}</div>
      <div class="cmd">${m.detail}</div>
      <div class="time">${m.time}</div>
      <div class="foot"><span>${m.glyph}</span><span>${m.label.toLowerCase()}</span><span class="grow"></span><span>${m.id}</span></div>`,
  },
];

const SHELL_VARIANTS: ShellVariant[] = [
  {
    id: "shell1",
    name: "Shell · path band",
    note: "Big repo (or directory) name, shell as a vector symbol, path and branch in the dark band. No shell badge.",
    body: (m) => `
      <div class="fit-wrap shell-name-wrap">
        <div class="fit shell-name" data-fit="wrap" data-max="${max(112, 76)}" data-min="28">${m.big}</div>
      </div>
      <div class="shell-band">
        <div class="shell-path-wrap">
          <div class="fit shell-path" data-order="0" data-fit="width" data-max="${max(42, 28)}" data-min="16">${m.path}</div>
        </div>
        ${m.branch ? `<span class="shell-branch" style="color:${m.branchColor}"><span class="branch-dot"></span>⑂ ${m.branch}</span>` : ""}
      </div>
      <div class="shell-symbol">${m.symbol}</div>`,
  },
  {
    id: "shell2",
    name: "Shell · path stack",
    note: "The preferred layout: no shell badge, the symbol identifies the shell, the big name and the full path share the surface, and the thin band keeps the whole branch.",
    body: (m) => `
      ${m.pathFirst
        ? `<div class="shell-path-stack"><div class="fit shell-path" data-order="0" data-fit="wrap" data-max="${max(48, 32)}" data-min="18">${m.pathFull}</div></div>
           <div class="fit-wrap shell-name-wrap"><div class="fit shell-name" data-fit="wrap" data-max="${max(104, 70)}" data-min="26">${m.bigPath}</div></div>`
        : `<div class="fit-wrap shell-name-wrap"><div class="fit shell-name" data-fit="wrap" data-max="${max(104, 70)}" data-min="26">${m.bigPath}</div></div>
           <div class="shell-path-stack"><div class="fit shell-path" data-order="0" data-fit="wrap" data-max="${max(48, 32)}" data-min="18">${m.pathFull}</div></div>`}
      <div class="shell-band shell-band-thin">
        ${m.branch ? `<span class="shell-branch" style="color:${m.branchColor}"><span class="branch-dot"></span>⑂ ${m.branch}</span>` : `<span class="shell-hint">local</span>`}
      </div>
      <div class="shell-symbol">${m.symbol}</div>`,
  },
  {
    id: "shell3",
    name: "Shell · split",
    note: "A dark side panel holds the shell symbol and branch; the accent side keeps the repo name and path. No shell badge.",
    body: (m) => `
      <div class="shell-split">
        <div class="shell-side">
          <div class="shell-symbol shell-symbol-side">${m.symbol}</div>
          ${m.branch ? `<span class="shell-branch" style="color:${m.branchColor}"><span class="branch-dot"></span>⑂ ${m.branch}</span>` : `<span class="shell-hint">local</span>`}
        </div>
        <div class="shell-main">
          <div class="fit-wrap shell-name-wrap">
            <div class="fit shell-name" data-fit="wrap" data-max="${max(104, 70)}" data-min="26">${m.big}</div>
          </div>
          <div class="fit-wrap shell-path-wrap">
            <div class="fit shell-path" data-order="0" data-fit="width" data-max="${max(44, 30)}" data-min="16">${m.path}</div>
          </div>
        </div>
      </div>`,
  },
];

function edgeScale(): number {
  return size === "large" ? 0.31 : 0.287;
}

function dimensions(variant: Variant | ShellVariant): [number, number] {
  if ("baseline" in variant && variant.baseline) return [320, 200];
  return size === "large" ? [480, 300] : [320, 200];
}

function renderCard(variant: Variant, m: Model, scale: number): string {
  const [w, h] = dimensions(variant);
  const sizeClass = variant.baseline ? "" : `size-${size}`;
  return `
    <div class="stage" style="width:${w * scale}px;height:${h * scale}px">
      <div class="card v-${variant.id} ${sizeClass}"
           style="width:${w}px;height:${h}px;transform:scale(${scale});--accent:${m.accent}">
        ${variant.body(m)}
      </div>
    </div>`;
}

function renderShellCard(variant: ShellVariant, m: ShellModel, scale: number): string {
  const [w, h] = dimensions(variant);
  return `
    <div class="stage" style="width:${w * scale}px;height:${h * scale}px">
      <div class="card v-${variant.id} size-${size}"
           style="width:${w}px;height:${h}px;transform:scale(${scale});--accent:${m.accent}">
        ${variant.body(m)}
      </div>
    </div>`;
}

function fitAll(): void {
  const elements = [...document.querySelectorAll<HTMLElement>(".fit[data-fit]")];
  // Timers and band paths determine the remaining height; fit them first.
  const order = (el: HTMLElement): number => {
    if (el.dataset.order !== undefined) return Number(el.dataset.order);
    return el.classList.contains("time") ? 0 : 1;
  };
  elements.sort((a, b) => order(a) - order(b));
  elements.forEach((element) => {
    const wrap = element.parentElement;
    if (!wrap) return;
    const mode = element.dataset.fit;
    const maximum = Number(element.dataset.max ?? 100);
    const minimum = Number(element.dataset.min ?? 24);
    let sizePx = maximum;
    const fits = (): boolean => {
      if (element.scrollWidth > wrap.clientWidth + 1) return false;
      if (mode === "width") return true;
      if (element.scrollHeight > wrap.clientHeight + 1) return false;
      return true;
    };
    element.style.fontSize = `${sizePx}px`;
    while (sizePx > minimum && !fits()) {
      sizePx -= 2;
      element.style.fontSize = `${sizePx}px`;
    }
  });
}

function renderEdge(): void {
  const m = model();
  const scale = edgeScale();
  const host = document.querySelector<HTMLDivElement>("#edge-strip")!;
  host.innerHTML = VARIANTS.map((variant) => {
    const [w, h] = dimensions(variant);
    return `
      <div class="edge-item">
        ${renderCard(variant, m, scale)}
        <div class="caption"><b>${variant.name}</b> · ${w}×${h} @ ${(scale * 100).toFixed(0)}%</div>
      </div>`;
  }).join("");
  document.querySelector<HTMLElement>("#edge-scale-label")!.textContent =
    `${(scale * 100).toFixed(1)}% · ${program} · ${m.progress ? m.progress.text : m.time}`;
}

function renderDesigns(): void {
  const m = model();
  const host = document.querySelector<HTMLDivElement>("#design-grid")!;
  host.innerHTML = VARIANTS.map((variant) => `
    <section class="design">
      <h3>${variant.name}</h3>
      <p class="note">${variant.note}</p>
      <div class="canvas">${renderCard(variant, m, 1)}</div>
    </section>`).join("");
}

function repoFor(path: string): string | null {
  return REPOS.find((root) => path === root || path.startsWith(`${root}/`)) ?? null;
}

function shortenParts(parts: string[], keep: number): string {
  if (parts.length <= keep + 1) return parts.join("/");
  return `${parts[0]}/…/${parts.slice(-keep).join("/")}`;
}

function shellModel(): ShellModel {
  const info = SHELLS[shell];
  const repo = repoFor(cwd);
  let big = "";
  let bigPath = "";
  let path = "";
  let pathFull = "";
  let pathFirst = false;
  let full = "";
  let branchLabel = "";
  let branchTint = "";
  if (repo) {
    const name = repo.split("/").pop() ?? repo;
    const relative = cwd === repo ? "" : cwd.slice(repo.length + 1);
    big = name;
    if (relative) {
      const parts = relative.split("/").filter(Boolean);
      const short = parts.length > 2 ? `…/${parts.slice(-2).join("/")}` : parts.join("/");
      path = short;
      pathFull = relative;
      bigPath = `${name}/`;
      pathFirst = false;
      full = `${name}/${short}`;
    } else {
      const parent = repo.slice(0, repo.lastIndexOf("/"));
      const parentPath = parent.startsWith(HOME) ? `~${parent.slice(HOME.length)}` : parent;
      path = parentPath;
      pathFull = parentPath;
      bigPath = `/${name}`;
      pathFirst = true;
      full = name;
    }
    branchLabel = branch ? `${branch}${dirty ? "*" : ""}` : "";
    branchTint = branch ? branchColor(branch) : "";
  } else {
    const homePath = cwd.startsWith(HOME) ? `~${cwd.slice(HOME.length)}` : cwd;
    const parts = homePath.split("/").filter(Boolean);
    big = parts[parts.length - 1] ?? "~";
    const parent = parts.slice(0, -1);
    path = parent.length ? shortenParts(parent, 2) : "~";
    pathFull = parent.length ? parent.join("/") : "~";
    bigPath = `/${big}`;
    pathFirst = true;
    full = homePath;
  }
  return {
    ...info,
    symbol: shellSymbol(shell),
    big,
    bigPath,
    path,
    pathFull,
    pathFirst,
    full,
    branch: branchLabel,
    branchColor: branchTint,
    hasRepo: repo !== null,
    dirty,
  };
}

const shellPriority = (id: string): number => (id === "shell2" ? 0 : id === "shell1" ? 1 : 2);
const orderedShellVariants = [...SHELL_VARIANTS].sort((a, b) => shellPriority(a.id) - shellPriority(b.id));

function renderShellEdge(): void {
  const m = shellModel();
  const scale = edgeScale();
  const host = document.querySelector<HTMLDivElement>("#shell-edge-strip")!;
  host.innerHTML = orderedShellVariants.map((variant) => {
    const [w, h] = dimensions(variant);
    return `
      <div class="edge-item">
        ${renderShellCard(variant, m, scale)}
        <div class="caption"><b>${variant.name}</b> · ${w}×${h} @ ${(scale * 100).toFixed(0)}%</div>
      </div>`;
  }).join("");
}

function renderShellDesigns(): void {
  const m = shellModel();
  const host = document.querySelector<HTMLDivElement>("#shell-design-grid")!;
  host.innerHTML = orderedShellVariants.map((variant) => `
    <section class="design">
      <h3>${variant.name}</h3>
      <p class="note">${variant.note}</p>
      <div class="canvas">${renderShellCard(variant, m, 1)}</div>
    </section>`).join("");
}

function renderAllCards(): void {
  renderEdge();
  renderDesigns();
  renderShellEdge();
  renderShellDesigns();
  fitAll();
  requestAnimationFrame(fitAll);
}

function updatePresetButtons(): void {
  document.querySelectorAll<HTMLButtonElement>("#presets button").forEach((button) => {
    button.classList.toggle("on", button.dataset.value === program);
  });
  document.querySelectorAll<HTMLButtonElement>("#path-presets button").forEach((button) => {
    button.classList.toggle("on", button.dataset.value === cwd);
  });
}

function renderControls(): void {
  const hosts = ["#state-group", "#size-group", "#progress-group", "#shell-group", "#dirty-group"]
    .map((selector) => document.querySelector<HTMLDivElement>(selector)!);
  hosts.forEach((host) => host.querySelectorAll("button").forEach((button) => button.remove()));

  ([
    ["running", "Running"],
    ["ok", "EXIT 0"],
    ["fail", "EXIT 101"],
  ] as [State, string][]).forEach(([value, label]) => {
    const button = document.createElement("button");
    button.textContent = label;
    button.className = value === state ? "on" : "";
    button.addEventListener("click", () => { state = value; render(); });
    hosts[0].append(button);
  });

  ([
    ["large", "480×300"],
    ["small", "320×200"],
  ] as [CardSize, string][]).forEach(([value, label]) => {
    const button = document.createElement("button");
    button.textContent = label;
    button.className = value === size ? "on" : "";
    button.addEventListener("click", () => { size = value; render(); });
    hosts[1].append(button);
  });

  ([
    ["none", "None"],
    ["percent", "83%"],
    ["ratio", "120/163"],
  ] as [ProgressMode, string][]).forEach(([value, label]) => {
    const button = document.createElement("button");
    button.textContent = label;
    button.className = value === progressMode ? "on" : "";
    button.addEventListener("click", () => { progressMode = value; render(); });
    hosts[2].append(button);
  });

  (Object.keys(SHELLS) as Shell[]).forEach((value) => {
    const button = document.createElement("button");
    button.textContent = value;
    button.className = value === shell ? "on" : "";
    button.addEventListener("click", () => { shell = value; render(); });
    hosts[3].append(button);
  });

  const dirtyButton = document.createElement("button");
  dirtyButton.textContent = "dirty";
  dirtyButton.className = dirty ? "on" : "";
  dirtyButton.addEventListener("click", () => { dirty = !dirty; render(); });
  hosts[4].append(dirtyButton);
}

function bindStaticControls(): void {
  const input = document.querySelector<HTMLInputElement>("#program-input")!;
  input.value = program;
  input.addEventListener("input", () => {
    program = input.value || "…";
    renderAllCards();
    updatePresetButtons();
  });

  const presets = document.querySelector<HTMLDivElement>("#presets")!;
  PRESETS.forEach((value) => {
    const button = document.createElement("button");
    button.textContent = value;
    button.dataset.value = value;
    button.addEventListener("click", () => {
      program = value;
      input.value = value;
      renderAllCards();
      updatePresetButtons();
    });
    presets.append(button);
  });

  const pathInput = document.querySelector<HTMLInputElement>("#path-input")!;
  pathInput.value = cwd;
  pathInput.addEventListener("input", () => {
    cwd = pathInput.value || "/";
    renderAllCards();
    updatePresetButtons();
  });

  const branchInput = document.querySelector<HTMLInputElement>("#branch-input")!;
  branchInput.value = branch;
  branchInput.addEventListener("input", () => {
    branch = branchInput.value;
    renderAllCards();
  });

  const pathPresets = document.querySelector<HTMLDivElement>("#path-presets")!;
  PATHS.forEach((value) => {
    const button = document.createElement("button");
    button.textContent = value;
    button.dataset.value = value;
    button.addEventListener("click", () => {
      cwd = value;
      pathInput.value = value;
      renderAllCards();
      updatePresetButtons();
    });
    pathPresets.append(button);
  });
}

function render(): void {
  renderControls();
  renderAllCards();
  updatePresetButtons();
}

bindStaticControls();
render();
