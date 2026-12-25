import { renderInlineDocument } from "./inline.js";

const INITIAL_DOCUMENT = `Field notes, early morning

A working page for shaping a Hazar document. Surround a phrase with *asterisks* and it turns bold in place, while the source stays plain text underneath.

The sheet to the right is a *frozen demonstration* of the presentation surface. Language awareness, live preview, and document indexing arrive in later passes.

Keep what is useful here, and replace the rest.`;

const app = document.getElementById("app");
const rail = document.getElementById("rail");
const railToggle = document.getElementById("rail-toggle");
const workspace = document.getElementById("workspace");
const splitter = document.getElementById("splitter");
const editor = document.getElementById("editor");
const gutter = document.getElementById("gutter");
const backdrop = document.getElementById("backdrop");
const cursorPosition = document.getElementById("cursor-position");
const documentStats = document.getElementById("document-stats");
const diagnostics = document.getElementById("diagnostics");
const diagnosticsToggle = document.getElementById("diagnostics-toggle");
const diagnosticsClose = document.getElementById("diagnostics-close");

let renderedLineCount = 0;
let activeLineNumber = -1;
let splitRatio = 0.5;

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

function renderBackdrop() {
  backdrop.innerHTML = renderInlineDocument(editor.value);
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
  diagnostics.classList.toggle("is-open", open);
  diagnostics.toggleAttribute("inert", !open);
  diagnostics.setAttribute("aria-hidden", String(!open));
  diagnosticsToggle.setAttribute("aria-expanded", String(open));
}

editor.value = INITIAL_DOCUMENT;
editor.setSelectionRange(0, 0);
rebuildGutter();
renderBackdrop();
updateDocumentMetrics();
updateCursorPosition();
syncEditorScroll();
applySplit(0.5);

editor.addEventListener("input", () => {
  rebuildGutter();
  renderBackdrop();
  updateDocumentMetrics();
  updateCursorPosition();
  syncEditorScroll();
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
  setDiagnosticsOpen(!diagnostics.classList.contains("is-open"));
});

diagnosticsClose.addEventListener("click", () => {
  setDiagnosticsOpen(false);
  diagnosticsToggle.focus();
});

document.addEventListener("keydown", (event) => {
  if (event.key === "Escape" && diagnostics.classList.contains("is-open")) {
    setDiagnosticsOpen(false);
    diagnosticsToggle.focus();
  }
});
