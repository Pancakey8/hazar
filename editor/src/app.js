import { initializeCst, parseDocument } from "./cst.js";
import { renderAuthoring } from "./render.js";
import {
  findMappedNodeAtOffset,
  mapValuesToNodes,
  mergeDiagnostics,
  prepareRunResult,
  renderValueHighlights,
  valueTypeLabel,
} from "./values.js";

const INITIAL_DOCUMENT = `Field notes, early morning

A live *CST-backed* page with /italic/ emphasis and unicode — café ✓.

= Session notes
Plain text stays plain. Surround a phrase with *asterisks* or /slashes/ and the source stays aligned underneath.

== Headings
Heading lines start with =, ==, or === at the beginning of a line. Malformed marks fall back to safe source text.

Keep what is useful here, and replace the rest.`;

const HOVER_TOOLTIP_DELAY = 250;
const HOVER_PIN_DELAY = 900;
const TOOLTIP_VALUE_LIMIT = 3;

const app = document.getElementById("app");
const rail = document.getElementById("rail");
const railToggle = document.getElementById("rail-toggle");
const workspace = document.getElementById("workspace");
const splitter = document.getElementById("splitter");
const authoringPane = document.getElementById("authoring-pane");
const editorStage = document.getElementById("editor-stage");
const editor = document.getElementById("editor");
const gutter = document.getElementById("gutter");
const backdrop = document.getElementById("backdrop");
const editorMirror = document.getElementById("editor-mirror");
const valueHighlight = document.getElementById("value-highlight");
const valueTooltip = document.getElementById("value-tooltip");
const valuePanel = document.getElementById("value-panel");
const valuePanelMeta = document.getElementById("value-panel-meta");
const valuePanelList = document.getElementById("value-panel-list");
const valuePanelClose = document.getElementById("value-panel-close");
const sheet = document.getElementById("sheet");
const presentationMeta = document.getElementById("presentation-meta");
const runButton = document.getElementById("run-button");
const runButtonLabel = document.getElementById("run-button-label");
const parserChip = document.getElementById("parser-chip");
const parserState = document.getElementById("parser-state");
const parserStatus = document.getElementById("parser-status");
const runStatus = document.getElementById("run-status");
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
let lastParseResult = null;
let activeParseRequest = null;
let parserDiagnostics = [];
let parserOk = true;
let runDiagnostics = [];
let runPending = false;
let runRevision = 0;
let runAvailable = false;
let hasPresentedOutput = false;
let traceState = null;
let activeMapped = null;
let activeNodeId = null;
let pinnedNodeId = null;
let hoverTimer = 0;
let pinTimer = 0;
let pointerListenersAttached = false;
let lastPointer = { clientX: 0, clientY: 0 };

function resolveInvoke() {
  const core = window.__TAURI__ && window.__TAURI__.core;
  if (!core || typeof core.invoke !== "function") {
    return null;
  }
  return core.invoke.bind(core);
}

function setRunStatus(text, tone = "") {
  runStatus.textContent = text;
  runStatus.classList.toggle("is-error", tone === "error");
  runStatus.classList.toggle("is-warning", tone === "warning");
}

function configureRunAvailability() {
  runAvailable = Boolean(resolveInvoke());
  if (runAvailable) {
    runButton.removeAttribute("aria-disabled");
    runButton.title = "Run document (Ctrl+Enter)";
    runButton.disabled = runPending;
    return;
  }

  runButton.disabled = true;
  runButton.setAttribute("aria-disabled", "true");
  runButton.title = "Run unavailable outside the desktop app";
  if (!runPending && !hasPresentedOutput) {
    setRunStatus("Run unavailable outside the desktop app");
  }
}

function setRunBusy(busy) {
  runPending = busy;
  runButtonLabel.textContent = busy ? "Running…" : "Run";
  runButton.setAttribute("aria-busy", String(busy));
  runButton.classList.toggle("is-busy", busy);
  runButton.disabled = busy || !runAvailable;
}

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
  const transform = `translate(${-editor.scrollLeft}px, ${-editor.scrollTop}px)`;
  backdrop.style.transform = transform;
  valueHighlight.style.transform = transform;
  gutter.scrollTop = editor.scrollTop;
}

function applySplit(ratio) {
  splitRatio = Math.min(0.72, Math.max(0.28, ratio));
  workspace.style.setProperty("--split-left", `${splitRatio}fr`);
  workspace.style.setProperty("--split-right", `${1 - splitRatio}fr`);
  splitter.setAttribute("aria-valuenow", String(Math.round(splitRatio * 100)));
  syncEditorScroll();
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
  rail.setAttribute("aria-hidden", String(!collapsed));
  railToggle.setAttribute("aria-expanded", String(!collapsed));
  const label = collapsed ? "Show left rail" : "Hide left rail";
  railToggle.setAttribute("aria-label", label);
  railToggle.title = label;
  syncEditorScroll();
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
  const bounded = Math.min(
    Math.max(0, Number.isFinite(index) ? index : 0),
    source.length,
  );
  const preceding = source.slice(0, bounded).split("\n");
  return {
    line: preceding.length,
    column: preceding[preceding.length - 1].length + 1,
  };
}

function renderDiagnosticsCombined(source) {
  const entries = mergeDiagnostics(parserDiagnostics, runDiagnostics);

  diagnosticsLabel.textContent =
    entries.length > 0 ? `Diagnostics (${entries.length})` : "Diagnostics";
  diagnosticsBody.replaceChildren();

  if (entries.length === 0) {
    const empty = document.createElement("p");
    empty.textContent = parserOk ? "No diagnostics." : "CST parser unavailable.";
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

function renderBackdrop(result, fallbackSource) {
  try {
    backdrop.innerHTML = renderAuthoring(result);
  } catch {
    backdrop.textContent = fallbackSource;
  }
}

function renderSheetPlaceholder(message) {
  sheet.classList.remove("is-stale");
  sheet.classList.remove("is-error");
  const documentNode = document.createElement("div");
  documentNode.className = "sheet__document";
  const empty = document.createElement("p");
  empty.className = "sheet__empty";
  empty.textContent = message;
  documentNode.append(empty);
  sheet.replaceChildren(documentNode);
}

function applyParserResult(result) {
  const source =
    result && typeof result.source === "string" ? result.source : editor.value;
  const diagnosticsList =
    result && Array.isArray(result.diagnostics) ? result.diagnostics : [];

  lastParseResult = result;
  parserDiagnostics = diagnosticsList.map((entry) => ({ ...entry }));
  parserOk = Boolean(result && result.ok);

  renderBackdrop(result, source);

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

  renderDiagnosticsCombined(source);
}

function renderPendingState() {
  const source = editor.value;
  const pending = failureResult(source, "Loading parser");
  pending.diagnostics = [];
  parserOk = true;
  renderBackdrop(pending, source);
}

async function parseSource(source) {
  try {
    return await parseDocument(source);
  } catch (error) {
    const message =
      error instanceof Error && error.message
        ? error.message
        : String(error ?? "unknown error");
    return failureResult(source, `CST parser unavailable: ${message}`);
  }
}

async function parseCurrentDocument() {
  const source = editor.value;
  const revision = ++parseRevision;
  const request = { source, revision, promise: parseSource(source) };
  activeParseRequest = request;
  const result = await request.promise;

  if (request.revision !== parseRevision) {
    return;
  }
  if (activeParseRequest === request) {
    activeParseRequest = null;
  }
  applyParserResult(result);
}

function parseForSource(source) {
  if (lastParseResult && lastParseResult.source === source) {
    return Promise.resolve(lastParseResult);
  }
  if (
    activeParseRequest &&
    activeParseRequest.source === source &&
    activeParseRequest.revision === parseRevision
  ) {
    return activeParseRequest.promise;
  }
  return parseSource(source);
}

function clearHoverTimers() {
  if (hoverTimer !== 0) {
    window.clearTimeout(hoverTimer);
    hoverTimer = 0;
  }
  if (pinTimer !== 0) {
    window.clearTimeout(pinTimer);
    pinTimer = 0;
  }
}

function hideTooltip() {
  valueTooltip.hidden = true;
  valueTooltip.replaceChildren();
}

function clearActiveHighlight() {
  activeMapped = null;
  activeNodeId = null;
  for (const element of valueHighlight.querySelectorAll(
    ".value-node.is-active",
  )) {
    element.classList.remove("is-active");
  }
}

function updateActiveHighlight(mapped) {
  activeMapped = mapped;
  activeNodeId = mapped ? mapped.id : null;
  for (const element of valueHighlight.querySelectorAll(
    ".value-node.is-active",
  )) {
    element.classList.remove("is-active");
  }
  if (activeNodeId === null) {
    return;
  }
  for (const element of valueHighlight.querySelectorAll(
    `[data-value-node="${activeNodeId}"]`,
  )) {
    element.classList.add("is-active");
  }
}

function closePinnedPanel(restoreFocus = true) {
  if (pinnedNodeId === null && valuePanel.hidden) {
    return;
  }
  pinnedNodeId = null;
  valuePanel.hidden = true;
  valuePanelList.replaceChildren();
  if (restoreFocus && valuePanel.contains(document.activeElement)) {
    editor.focus();
  }
}

function clearTraceState() {
  clearHoverTimers();
  hideTooltip();
  closePinnedPanel(false);
  clearActiveHighlight();
  if (pointerListenersAttached) {
    editor.removeEventListener("pointermove", handleEditorPointerMove);
    editor.removeEventListener("pointerleave", handleEditorPointerLeave);
    pointerListenersAttached = false;
  }
  traceState = null;
  valueHighlight.replaceChildren();
  editorMirror.textContent = "";
}

function createValueEntry(entry) {
  const record = entry.record;
  const severity = entry.severity || record.diagnosticSeverity;
  const row = document.createElement("div");
  row.className = "value-entry";
  if (severity === "error") {
    row.classList.add("value-entry--error");
  } else if (severity === "warning") {
    row.classList.add("value-entry--warning");
  }

  const text = document.createElement("div");
  text.className = "value-entry__value";
  const pretty = record.pretty || record.text || "";
  text.textContent = pretty.length > 0 ? pretty : "(empty)";

  const meta = document.createElement("div");
  meta.className = "value-entry__meta";
  meta.textContent = valueTypeLabel(record);

  row.append(text, meta);
  return row;
}

function nodeLocationLabel(mapped) {
  if (!traceState) {
    return "";
  }
  const location = sourceLocation(traceState.source, mapped.start);
  return `Ln ${location.line}, Col ${location.column}`;
}

function positionTooltip(mapped, pointer) {
  if (valueTooltip.hidden) {
    return;
  }
  const paneBounds = authoringPane.getBoundingClientRect();
  const tooltipBounds = valueTooltip.getBoundingClientRect();
  const margin = 10;
  let left = pointer.clientX - paneBounds.left + 14;
  let top = pointer.clientY - paneBounds.top + 18;
  if (left + tooltipBounds.width > paneBounds.width - margin) {
    left = pointer.clientX - paneBounds.left - tooltipBounds.width - 14;
  }
  if (top + tooltipBounds.height > paneBounds.height - margin) {
    top = pointer.clientY - paneBounds.top - tooltipBounds.height - 12;
  }
  left = Math.max(margin, Math.min(left, paneBounds.width - tooltipBounds.width - margin));
  top = Math.max(margin, Math.min(top, paneBounds.height - tooltipBounds.height - margin));
  valueTooltip.style.left = `${left}px`;
  valueTooltip.style.top = `${top}px`;
}

function showTooltip(mapped) {
  if (!traceState || !mapped || activeNodeId !== mapped.id) {
    return;
  }
  const entries = mapped.entries;
  valueTooltip.replaceChildren();

  const header = document.createElement("div");
  header.className = "value-tooltip__header";
  const headerLocation = nodeLocationLabel(mapped);
  header.textContent = `${headerLocation} · ${entries.length} value${entries.length === 1 ? "" : "s"}`;
  valueTooltip.append(header);

  const visible = Math.min(entries.length, TOOLTIP_VALUE_LIMIT);
  for (let index = 0; index < visible; index += 1) {
    valueTooltip.append(createValueEntry(entries[index]));
  }
  if (entries.length > visible) {
    const more = document.createElement("div");
    more.className = "value-tooltip__more";
    more.textContent = `+${entries.length - visible} more`;
    valueTooltip.append(more);
  }

  valueTooltip.hidden = false;
  positionTooltip(mapped, lastPointer);
}

function openPinnedPanel(mapped) {
  if (!traceState || !mapped) {
    return;
  }
  clearHoverTimers();
  hideTooltip();
  pinnedNodeId = mapped.id;
  const entries = mapped.entries;
  valuePanelMeta.textContent = `${nodeLocationLabel(mapped)} · ${entries.length} value${entries.length === 1 ? "" : "s"}`;
  valuePanelList.replaceChildren();
  for (const entry of entries) {
    valuePanelList.append(createValueEntry(entry));
  }
  valuePanelList.scrollTop = 0;
  valuePanel.hidden = false;
}

function activateHoverNode(mapped, pointer) {
  lastPointer = pointer;
  const nextId = mapped ? mapped.id : null;
  if (nextId === activeNodeId) {
    if (mapped && !valueTooltip.hidden) {
      positionTooltip(mapped, pointer);
    }
    return;
  }

  clearHoverTimers();
  hideTooltip();
  updateActiveHighlight(mapped);
  if (!mapped) {
    return;
  }

  const expectedId = mapped.id;
  hoverTimer = window.setTimeout(() => {
    hoverTimer = 0;
    if (activeNodeId === expectedId) {
      showTooltip(mapped);
    }
  }, HOVER_TOOLTIP_DELAY);
  pinTimer = window.setTimeout(() => {
    pinTimer = 0;
    if (activeNodeId === expectedId) {
      openPinnedPanel(mapped);
    }
  }, HOVER_PIN_DELAY);
}

function buildLineStarts(source) {
  const starts = [0];
  for (let index = 0; index < source.length; index += 1) {
    if (source.charCodeAt(index) === 10) {
      starts.push(index + 1);
    }
  }
  return starts;
}

function isHighSurrogate(code) {
  return code >= 0xd800 && code <= 0xdbff;
}

function isLowSurrogate(code) {
  return code >= 0xdc00 && code <= 0xdfff;
}

function insideSurrogatePair(source, index) {
  return (
    index > 0 &&
    index < source.length &&
    isHighSurrogate(source.charCodeAt(index - 1)) &&
    isLowSurrogate(source.charCodeAt(index))
  );
}

function boundaryBefore(source, index) {
  if (insideSurrogatePair(source, index)) {
    return index - 1;
  }
  return index;
}

function offsetFromPointer(event) {
  if (!traceState || traceState.mappedNodes.length === 0) {
    return null;
  }
  const textNode = editorMirror.firstChild;
  if (!textNode) {
    return null;
  }
  const style = window.getComputedStyle(editorMirror);
  const paddingTop = Number.parseFloat(style.paddingTop) || 0;
  const lineHeight = Number.parseFloat(style.lineHeight) || 28;
  const stageBounds = editorStage.getBoundingClientRect();
  const mirrorX = event.clientX - stageBounds.left + editor.scrollLeft;
  const mirrorY = event.clientY - stageBounds.top + editor.scrollTop;
  const lineIndex = Math.floor((mirrorY - paddingTop) / lineHeight);
  const lineStarts = traceState.lineStarts;
  if (lineIndex < 0 || lineIndex >= lineStarts.length) {
    return null;
  }

  const lineStart = lineStarts[lineIndex];
  const lineEnd =
    lineIndex + 1 < lineStarts.length
      ? lineStarts[lineIndex + 1] - 1
      : traceState.source.length;
  const range = document.createRange();
  let low = lineStart;
  let high = Math.max(lineStart, lineEnd);
  while (low < high) {
    let mid = Math.floor((low + high + 1) / 2);
    if (insideSurrogatePair(traceState.source, mid)) {
      mid += 1;
    }
    range.setStart(textNode, lineStart);
    range.setEnd(textNode, mid);
    const bounds = range.getBoundingClientRect();
    if (bounds.right - stageBounds.left <= mirrorX + 0.5) {
      low = mid;
    } else {
      high = boundaryBefore(traceState.source, mid - 1);
    }
  }
  return Math.min(low, traceState.source.length);
}

function handleEditorPointerMove(event) {
  if (!traceState) {
    return;
  }
  if (traceState.source !== editor.value) {
    clearTraceState();
    return;
  }
  const offset = offsetFromPointer(event);
  const mapped =
    offset === null
      ? null
      : findMappedNodeAtOffset(traceState.mappedNodes, offset);
  activateHoverNode(mapped, {
    clientX: event.clientX,
    clientY: event.clientY,
  });
}

function handleEditorPointerLeave() {
  clearHoverTimers();
  hideTooltip();
  clearActiveHighlight();
}

function applyValueTrace(source, mappedNodes) {
  clearTraceState();
  if (!Array.isArray(mappedNodes) || mappedNodes.length === 0) {
    return;
  }
  traceState = {
    source,
    mappedNodes,
    lineStarts: buildLineStarts(source),
  };
  valueHighlight.innerHTML = renderValueHighlights(source, mappedNodes);
  editorMirror.textContent = source;
  syncEditorScroll();
  editor.addEventListener("pointermove", handleEditorPointerMove);
  editor.addEventListener("pointerleave", handleEditorPointerLeave);
  pointerListenersAttached = true;
}

function runSummary(prepared) {
  const errors = prepared.diagnostics.filter(
    (entry) => entry.severity === "error",
  ).length;
  const warnings = prepared.diagnostics.length - errors;
  const values = prepared.records.length;
  const parts = [`Ran · ${values} value${values === 1 ? "" : "s"}`];
  if (errors > 0) {
    parts.push(`${errors} error${errors === 1 ? "" : "s"}`);
  }
  if (warnings > 0) {
    parts.push(`${warnings} warning${warnings === 1 ? "" : "s"}`);
  }
  if (errors === 0 && warnings === 0) {
    parts.push("no diagnostics");
  }
  return parts.join(" · ");
}

function applyRunSuccess(source, prepared) {
  runDiagnostics = prepared.diagnostics;
  sheet.classList.remove("is-stale");
  sheet.classList.remove("is-error");
  const output = document.createElement("div");
  output.className = "sheet__document sheet__document--html";
  output.innerHTML = prepared.html;
  sheet.replaceChildren(output);
  hasPresentedOutput = true;
  presentationMeta.textContent = "HTML backend · last run";
  setRunStatus(runSummary(prepared));
  renderDiagnosticsCombined(source);
}

function applyRunFailure(source, message) {
  clearTraceState();
  runDiagnostics = [
    {
      severity: "error",
      start: 0,
      end: source.length,
      message,
      origin: "run",
    },
  ];
  if (hasPresentedOutput) {
    sheet.classList.add("is-stale");
    sheet.classList.remove("is-error");
  } else {
    renderSheetPlaceholder(`Run failed: ${message}`);
    sheet.classList.add("is-error");
  }
  presentationMeta.textContent = "HTML backend · run failed";
  setRunStatus("Run failed", "error");
  renderDiagnosticsCombined(source);
}

function handleSourceEdited() {
  runDiagnostics = [];
  clearTraceState();
  if (hasPresentedOutput) {
    sheet.classList.add("is-stale");
    presentationMeta.textContent = "HTML backend · stale · press Run";
  } else {
    if (sheet.classList.contains("is-error")) {
      renderSheetPlaceholder("Run to render this document");
    }
    presentationMeta.textContent = "HTML backend · run to update";
  }
  if (!runAvailable) {
    setRunStatus("Run unavailable outside the desktop app");
  } else if (hasPresentedOutput) {
    setRunStatus("Stale · press Run");
  } else {
    setRunStatus("Not run");
  }
  renderDiagnosticsCombined(editor.value);
}

async function startRun() {
  if (runPending) {
    return;
  }
  const invoke = resolveInvoke();
  runAvailable = Boolean(invoke);
  configureRunAvailability();
  if (!invoke) {
    setRunStatus("Run unavailable outside the desktop app");
    return;
  }

  const source = editor.value;
  const revision = ++runRevision;
  let applied = false;
  setRunBusy(true);
  runDiagnostics = [];
  clearTraceState();
  presentationMeta.textContent = "HTML backend · running…";
  setRunStatus("Running…");
  renderDiagnosticsCombined(source);

  try {
    const response = await invoke("run_document", { source });
    if (revision !== runRevision || editor.value !== source) {
      return;
    }
    const payload = typeof response === "string" ? JSON.parse(response) : response;
    const prepared = prepareRunResult(payload, source);
    if (revision !== runRevision || editor.value !== source) {
      return;
    }
    applied = true;
    applyRunSuccess(source, prepared);

    try {
      const parseResult = await parseForSource(source);
      if (revision !== runRevision || editor.value !== source) {
        return;
      }
      if (parseResult && parseResult.ok && parseResult.root) {
        const mapping = mapValuesToNodes(parseResult.root, prepared.records);
        applyValueTrace(source, mapping.mappedNodes);
      }
    } catch {
      clearTraceState();
    }
  } catch (error) {
    if (revision !== runRevision || editor.value !== source) {
      return;
    }
    applied = true;
    const message =
      error instanceof Error && error.message
        ? error.message
        : String(error ?? "unknown error");
    applyRunFailure(source, message);
  } finally {
    if (revision === runRevision) {
      setRunBusy(false);
      if (!applied && editor.value !== source) {
        if (!runAvailable) {
          setRunStatus("Run unavailable outside the desktop app");
        } else if (hasPresentedOutput) {
          presentationMeta.textContent = "HTML backend · stale · press Run";
          setRunStatus("Stale · press Run");
        } else {
          presentationMeta.textContent = "HTML backend · run to update";
          setRunStatus("Not run");
        }
      }
    }
  }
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
configureRunAvailability();

editor.addEventListener("input", () => {
  rebuildGutter();
  updateDocumentMetrics();
  updateCursorPosition();
  syncEditorScroll();
  handleSourceEdited();
  void parseCurrentDocument();
});

editor.addEventListener("scroll", syncEditorScroll);

editor.addEventListener("keydown", (event) => {
  if (
    event.key === "Enter" &&
    (event.ctrlKey || event.metaKey) &&
    !event.isComposing
  ) {
    event.preventDefault();
    void startRun();
  }
});

runButton.addEventListener("click", () => {
  void startRun();
});

valuePanelClose.addEventListener("click", () => {
  closePinnedPanel();
});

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

document.addEventListener("pointerdown", (event) => {
  if (pinnedNodeId === null) {
    return;
  }
  const target = event.target;
  if (!(target instanceof Node)) {
    return;
  }
  if (valuePanel.contains(target) || editor.contains(target)) {
    return;
  }
  closePinnedPanel(false);
});

document.addEventListener("keydown", (event) => {
  if (event.key !== "Escape") {
    return;
  }
  if (pinnedNodeId !== null) {
    clearHoverTimers();
    hideTooltip();
    closePinnedPanel();
  }
  if (diagnosticsPanel.classList.contains("is-open")) {
    setDiagnosticsOpen(false);
    diagnosticsToggle.focus();
  }
});

window.addEventListener("resize", () => {
  syncEditorScroll();
  if (!valueTooltip.hidden && activeMapped) {
    positionTooltip(activeMapped, lastPointer);
  }
});

if (typeof ResizeObserver === "function") {
  const editorObserver = new ResizeObserver(() => {
    syncEditorScroll();
  });
  editorObserver.observe(editorStage);
}

void bootstrap();
