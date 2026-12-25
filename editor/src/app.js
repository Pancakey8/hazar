import { initializeCst, parseDocument } from "./cst.js";
import { renderAuthoring, renderDocument } from "./render.js";

const INITIAL_DOCUMENT = `Field notes, early morning

A live *CST-backed* page with /italic/ emphasis and unicode — café ✓.

= Session notes
Plain text stays plain. Surround a phrase with *asterisks* or /slashes/ and the source stays aligned underneath.

== Headings
Heading lines start with =, ==, or === at the beginning of a line. Malformed marks fall back to safe source text.

Keep what is useful here, and replace the rest.`;

const app = document.getElementById("app");
const rail = document.getElementById("rail");
const railToggle = document.getElementById("rail-toggle");
const workspace = document.getElementById("workspace");
const splitter = document.getElementById("splitter");
const editor = document.getElementById("editor");
const gutter = document.getElementById("gutter");
const backdrop = document.getElementById("backdrop");
const sheet = document.getElementById("sheet");
const parserChip = document.getElementById("parser-chip");
const parserState = document.getElementById("parser-state");
const parserStatus = document.getElementById("parser-status");
const cursorPosition = document.getElementById("cursor-position");
const documentStats = document.getElementById("document-stats");
const diagnosticsPanel = document.getElementById("diagnostics");
const diagnosticsToggle = document.getElementById("diagnostics-toggle");
const diagnosticsClose = document.getElementById("diagnostics-close");
const diagnosticsLabel = document.getElementById("diagnostics-label");
const diagnosticsBody = document.getElementById("diagnostics-body");

let renderedLineCount = 0;
let activeLineNumber = -1;
let splitRatio = 0.5;
let parseRevision = 0;

function rebuildGutter() {
  const lineCount = editor.value.split("\n").length;

  if (lineCount === renderedLineCount) {
    return;
  }

  renderedLineCount = lineCount;
  activeLineNumber = -1;
  const fragment = document.createDocumentFragment();

  for (let index = 0; index < lineCount; index += 1) {
    const lineNumber = document.createElement("div");
    lineNumber.className = "line-number";
    lineNumber.textContent = String(index + 1);
    fragment.append(lineNumber);
  }

  gutter.replaceChildren(fragment);
}

function updateDocumentMetrics() {
  const lines = editor.value.split("\n").length;
  const words = editor.value.trim() ? editor.value.trim().split(/\s+/).length : 0;
  const lineLabel = lines === 1 ? "line" : "lines";
  const wordLabel = words === 1 ? "word" : "words";
  documentStats.textContent = `${lines} ${lineLabel} · ${words} ${wordLabel}`;
}

function updateCursorPosition() {
  const beforeCursor = editor.value.slice(0, editor.selectionStart);
  const precedingLines = beforeCursor.split("\n");
  const line = precedingLines.length;
  const column = precedingLines[precedingLines.length - 1].length + 1;

  cursorPosition.textContent = `Ln ${line}, Col ${column}`;

  if (activeLineNumber === line) {
    return;
  }

  const previous = gutter.children[activeLineNumber - 1];
  if (previous) {
    previous.classList.remove("is-active");
  }

  const current = gutter.children[line - 1];
  if (current) {
    current.classList.add("is-active");
  }

  activeLineNumber = line;
}

function syncEditorScroll() {
  backdrop.style.transform = `translate(${-editor.scrollLeft}px, ${-editor.scrollTop}px)`;
  gutter.scrollTop = editor.scrollTop;
}

function applySplit(ratio) {
  splitRatio = Math.min(0.72, Math.max(0.28, ratio));
  workspace.style.setProperty("--split-left", `${splitRatio}fr`);
  workspace.style.setProperty("--split-right", `${1 - splitRatio}fr`);
  splitter.setAttribute("aria-valuenow", String(Math.round(splitRatio * 100)));
}

function splitFromPointer(event) {
  const bounds = workspace.getBoundingClientRect();
  if (bounds.width === 0) {
    return;
  }
  applySplit((event.clientX - bounds.left) / bounds.width);
}

function setRailCollapsed(collapsed) {
  app.classList.toggle("is-rail-collapsed", collapsed);
  rail.toggleAttribute("inert", collapsed);
  rail.setAttribute("aria-hidden", String(collapsed));
  railToggle.setAttribute("aria-expanded", String(!collapsed));
  const label = collapsed ? "Show left rail" : "Hide left rail";
  railToggle.setAttribute("aria-label", label);
  railToggle.title = label;
}

function setDiagnosticsOpen(open) {
  diagnosticsPanel.classList.toggle("is-open", open);
  diagnosticsPanel.toggleAttribute("inert", !open);
  diagnosticsPanel.setAttribute("aria-hidden", String(!open));
  diagnosticsToggle.setAttribute("aria-expanded", String(open));
}

function failureResult(source, message) {
  return {
    ok: false,
    source,
    root: null,
    diagnostics: [
      {
        severity: "error",
        start: 0,
        end: source.length,
        message,
      },
    ],
    nodeCount: 0,
    error: message,
  };
}

function sourceLocation(source, index) {
  const bounded = Math.min(Math.max(0, Number.isFinite(index) ? index : 0), source.length);
  const preceding = source.slice(0, bounded).split("\n");
  return {
    line: preceding.length,
    column: preceding[preceding.length - 1].length + 1,
  };
}

function renderDiagnostics(result, source) {
  const entries =
    result && Array.isArray(result.diagnostics) ? result.diagnostics : [];

  diagnosticsLabel.textContent =
    entries.length > 0 ? `Diagnostics (${entries.length})` : "Diagnostics";
  diagnosticsBody.replaceChildren();

  if (entries.length === 0) {
    const empty = document.createElement("p");
    empty.textContent =
      result && result.ok ? "No diagnostics." : "CST parser unavailable.";
    diagnosticsBody.append(empty);
    return;
  }

  const list = document.createElement("ul");
  list.className = "diagnostic-list";

  for (const entry of entries) {
    const severity = entry.severity === "warning" ? "warning" : "error";
    const location = sourceLocation(source, entry.start);
    const item = document.createElement("li");
    item.className = `diagnostic diagnostic--${severity}`;

    const position = document.createElement("span");
    position.className = "diagnostic__location";
    position.textContent = `Ln ${location.line}, Col ${location.column}`;

    const label = document.createElement("span");
    label.className = "diagnostic__severity";
    label.textContent = severity === "warning" ? "Warning" : "Error";

    const message = document.createElement("span");
    message.className = "diagnostic__message";
    message.textContent = String(entry.message ?? "");

    item.append(position, label, message);
    list.append(item);
  }

  diagnosticsBody.append(list);
}

function setParserState(state, detail, tone = "ok") {
  parserState.textContent = state;
  parserStatus.textContent = detail;
  parserChip.classList.toggle("is-error", tone === "error");
  parserChip.classList.toggle("is-warning", tone === "warning");
  parserChip.title = detail;
}

function applyParserResult(result) {
  const source =
    result && typeof result.source === "string" ? result.source : editor.value;
  const diagnosticsList =
    result && Array.isArray(result.diagnostics) ? result.diagnostics : [];

  try {
    backdrop.innerHTML = renderAuthoring(result);
  } catch {
    backdrop.textContent = source;
  }

  try {
    sheet.innerHTML = renderDocument(result);
  } catch {
    sheet.innerHTML = renderDocument(failureResult(source, "Render failed"));
  }

  if (result && result.ok) {
    const errors = diagnosticsList.filter(
      (entry) => entry.severity !== "warning",
    ).length;
    const warnings = diagnosticsList.length - errors;
    if (errors > 0) {
      setParserState(
        "Errors",
        `Parsed · ${result.nodeCount} nodes · ${errors} error${errors === 1 ? "" : "s"}`,
        "error",
      );
    } else if (warnings > 0) {
      setParserState(
        "Warnings",
        `Parsed · ${result.nodeCount} nodes · ${warnings} warning${warnings === 1 ? "" : "s"}`,
        "warning",
      );
    } else {
      setParserState(
        "Ready",
        `Parsed · ${result.nodeCount} nodes · no diagnostics`,
      );
    }
  } else {
    const message =
      result && typeof result.error === "string" && result.error.length > 0
        ? result.error
        : "CST parser unavailable";
    setParserState("Fallback", `Fallback: ${message}`, "error");
  }

  renderDiagnostics(result, source);
}

function renderPendingState() {
  const source = editor.value;
  const pending = failureResult(source, "Loading parser");
  pending.diagnostics = [];
  backdrop.innerHTML = renderAuthoring(pending);
  sheet.innerHTML = renderDocument(pending);
}

async function parseCurrentDocument() {
  const source = editor.value;
  const revision = ++parseRevision;
  let result = null;

  try {
    result = await parseDocument(source);
  } catch (error) {
    const message =
      error instanceof Error && error.message
        ? error.message
        : String(error ?? "unknown error");
    result = failureResult(source, `CST parser unavailable: ${message}`);
  }

  if (revision !== parseRevision) {
    return;
  }

  applyParserResult(result);
}

async function bootstrap() {
  renderPendingState();
  const initialization = await initializeCst();

  if (!initialization.ok) {
    if (parseRevision === 0) {
      applyParserResult(
        failureResult(
          editor.value,
          `CST parser unavailable: ${initialization.error ?? "load failed"}`,
        ),
      );
    }
    return;
  }

  if (parseRevision === 0) {
    await parseCurrentDocument();
  }
}

editor.value = INITIAL_DOCUMENT;
editor.setSelectionRange(0, 0);
rebuildGutter();
renderPendingState();
updateDocumentMetrics();
updateCursorPosition();
syncEditorScroll();
applySplit(0.5);

editor.addEventListener("input", () => {
  rebuildGutter();
  updateDocumentMetrics();
  updateCursorPosition();
  syncEditorScroll();
  void parseCurrentDocument();
});

editor.addEventListener("scroll", syncEditorScroll);

for (const eventName of ["click", "focus", "keyup", "select"]) {
  editor.addEventListener(eventName, updateCursorPosition);
}

document.addEventListener("selectionchange", () => {
  if (document.activeElement === editor) {
    updateCursorPosition();
  }
});

splitter.addEventListener("pointerdown", (event) => {
  if (event.pointerType === "mouse" && event.button !== 0) {
    return;
  }
  event.preventDefault();
  splitter.setPointerCapture(event.pointerId);
  document.body.classList.add("is-resizing");
  splitFromPointer(event);
});

splitter.addEventListener("pointermove", (event) => {
  if (!splitter.hasPointerCapture(event.pointerId)) {
    return;
  }
  splitFromPointer(event);
});

function stopSplit(event) {
  if (splitter.hasPointerCapture(event.pointerId)) {
    splitter.releasePointerCapture(event.pointerId);
  }
  document.body.classList.remove("is-resizing");
}

splitter.addEventListener("pointerup", stopSplit);
splitter.addEventListener("pointercancel", stopSplit);
splitter.addEventListener("dblclick", () => applySplit(0.5));

splitter.addEventListener("keydown", (event) => {
  const step = 0.02;

  if (event.key === "ArrowLeft") {
    event.preventDefault();
    applySplit(splitRatio - step);
  } else if (event.key === "ArrowRight") {
    event.preventDefault();
    applySplit(splitRatio + step);
  } else if (event.key === "Home") {
    event.preventDefault();
    applySplit(0.28);
  } else if (event.key === "End") {
    event.preventDefault();
    applySplit(0.72);
  } else if (event.key === "Enter") {
    event.preventDefault();
    applySplit(0.5);
  }
});

railToggle.addEventListener("click", () => {
  setRailCollapsed(!app.classList.contains("is-rail-collapsed"));
});

diagnosticsToggle.addEventListener("click", () => {
  setDiagnosticsOpen(!diagnosticsPanel.classList.contains("is-open"));
});

diagnosticsClose.addEventListener("click", () => {
  setDiagnosticsOpen(false);
  diagnosticsToggle.focus();
});

document.addEventListener("keydown", (event) => {
  if (event.key === "Escape" && diagnosticsPanel.classList.contains("is-open")) {
    setDiagnosticsOpen(false);
    diagnosticsToggle.focus();
  }
});

void bootstrap();
