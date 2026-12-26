import { buildByteOffsetMap, mapOffset } from "./cst.js";
import { escapeHtml } from "./highlight.js";

const textEncoder = new TextEncoder();

function invalidResult(message) {
  return new Error(`Invalid run result: ${message}`);
}

function sanitizeRecords(rawValues, byteMap, sourceLength) {
  const records = [];

  for (let index = 0; index < rawValues.length; index += 1) {
    const raw =
      rawValues[index] &&
      typeof rawValues[index] === "object" &&
      !Array.isArray(rawValues[index])
        ? rawValues[index]
        : {};
    const type = typeof raw.type === "string" ? raw.type : "unknown";
    const constructor =
      typeof raw.constructor === "string" ? raw.constructor : "";
    const pretty = typeof raw.pretty === "string" ? raw.pretty : "";
    const text = typeof raw.text === "string" ? raw.text : "";
    let hasSource = raw.has_source === true;
    let start = 0;
    let end = 0;

    if (hasSource) {
      const rawStart = Number(raw.source_start);
      const rawEnd = Number(raw.source_end);
      if (Number.isFinite(rawStart) && Number.isFinite(rawEnd)) {
        const byteStart = Math.max(0, Math.trunc(rawStart));
        const byteEnd = Math.max(0, Math.trunc(rawEnd));
        start = mapOffset(byteMap, byteStart, sourceLength);
        end = mapOffset(byteMap, byteEnd, sourceLength);
        if (end < start) {
          const swap = start;
          start = end;
          end = swap;
        }
      } else {
        hasSource = false;
        start = 0;
        end = 0;
      }
    }

    const children = [];
    const seenChildren = new Set();
    const rawChildren = Array.isArray(raw.children) ? raw.children : [];
    for (const child of rawChildren) {
      if (
        Number.isInteger(child) &&
        child >= 0 &&
        child < rawValues.length &&
        !seenChildren.has(child)
      ) {
        seenChildren.add(child);
        children.push(child);
      }
    }

    const parent =
      Number.isInteger(raw.parent) &&
      raw.parent >= 0 &&
      raw.parent < rawValues.length
        ? raw.parent
        : null;

    records.push({
      index,
      parent,
      type,
      constructor,
      pretty,
      text,
      hasSource,
      start,
      end,
      children,
      diagnosticSeverity: null,
    });
  }

  return records;
}

function collectReachable(records, roots) {
  const reachable = new Set();
  const stack = [];

  for (let index = roots.length - 1; index >= 0; index -= 1) {
    stack.push(roots[index]);
  }

  while (stack.length > 0) {
    const id = stack.pop();
    if (
      !Number.isInteger(id) ||
      id < 0 ||
      id >= records.length ||
      reachable.has(id)
    ) {
      continue;
    }
    reachable.add(id);
    const children = records[id].children;
    for (let index = children.length - 1; index >= 0; index -= 1) {
      stack.push(children[index]);
    }
  }

  for (let index = 0; index < records.length; index += 1) {
    if (reachable.has(index)) {
      continue;
    }
    const orphanStack = [index];
    while (orphanStack.length > 0) {
      const id = orphanStack.pop();
      if (
        !Number.isInteger(id) ||
        id < 0 ||
        id >= records.length ||
        reachable.has(id)
      ) {
        continue;
      }
      reachable.add(id);
      const children = records[id].children;
      for (let childIndex = children.length - 1; childIndex >= 0; childIndex -= 1) {
        orphanStack.push(children[childIndex]);
      }
    }
  }

  return reachable;
}

function extractRunDiagnostics(records, reachable) {
  const diagnostics = [];

  for (let index = 0; index < records.length; index += 1) {
    if (!reachable.has(index)) {
      continue;
    }
    const record = records[index];
    if (
      record.type !== "object" ||
      (record.constructor !== "error" && record.constructor !== "warn")
    ) {
      continue;
    }

    const severity = record.constructor === "warn" ? "warning" : "error";
    record.diagnosticSeverity = severity;
    const firstChildId =
      record.children.length > 0 ? record.children[0] : null;
    const firstChild =
      firstChildId !== null ? records[firstChildId] : null;
    let message = record.pretty;
    if (firstChild && firstChild.type === "string") {
      message = firstChild.text;
    } else if (firstChild && firstChild.pretty) {
      message = firstChild.pretty;
    }

    const start = record.hasSource ? record.start : 0;
    const end = record.hasSource ? record.end : start;
    diagnostics.push({
      severity,
      start,
      end,
      message,
      recordIndex: index,
      origin: "run",
    });
  }

  return diagnostics;
}

export function prepareRunResult(payload, source) {
  if (!payload || typeof payload !== "object" || Array.isArray(payload)) {
    throw invalidResult("expected an object");
  }
  if (typeof payload.html !== "string") {
    throw invalidResult("missing html output");
  }
  if (!Array.isArray(payload.values)) {
    throw invalidResult("missing values list");
  }
  if (!Array.isArray(payload.roots)) {
    throw invalidResult("missing roots list");
  }

  const bytes = textEncoder.encode(source);
  const byteMap = buildByteOffsetMap(source, bytes.length);
  const records = sanitizeRecords(payload.values, byteMap, source.length);
  const roots = [];
  const seenRoots = new Set();
  for (const root of payload.roots) {
    if (
      Number.isInteger(root) &&
      root >= 0 &&
      root < records.length &&
      !seenRoots.has(root)
    ) {
      seenRoots.add(root);
      roots.push(root);
    }
  }
  const reachable = collectReachable(records, roots);
  const diagnostics = extractRunDiagnostics(records, reachable);
  return { html: payload.html, records, roots, diagnostics };
}

export function mergeDiagnostics(parserDiagnostics, runDiagnostics) {
  const merged = [];
  const seen = new Set();
  const append = (entry) => {
    if (!entry || typeof entry !== "object") {
      return;
    }
    const severity = entry.severity === "warning" ? "warning" : "error";
    const start = Number.isFinite(entry.start)
      ? Math.max(0, Math.trunc(entry.start))
      : 0;
    const end = Number.isFinite(entry.end)
      ? Math.max(start, Math.trunc(entry.end))
      : start;
    const message = String(entry.message ?? "");
    const key = `${severity}|${start}|${end}|${message}`;
    if (seen.has(key)) {
      return;
    }
    seen.add(key);
    merged.push({ ...entry, severity, start, end, message });
  };

  if (Array.isArray(parserDiagnostics)) {
    for (const entry of parserDiagnostics) {
      append(entry);
    }
  }
  if (Array.isArray(runDiagnostics)) {
    for (const entry of runDiagnostics) {
      append(entry);
    }
  }
  return merged;
}

function collectCstNodes(root) {
  const nodes = [];
  const visit = (node, depth) => {
    if (!node || typeof node !== "object") {
      return;
    }
    const start = Number(node.start);
    const end = Number(node.end);
    if (
      node.kind !== "DOCUMENT" &&
      Number.isFinite(start) &&
      Number.isFinite(end) &&
      end > start
    ) {
      nodes.push({
        node,
        start,
        end,
        depth,
        order: nodes.length,
      });
    }
    if (Array.isArray(node.children)) {
      for (const child of node.children) {
        visit(child, depth + 1);
      }
    }
  };
  visit(root, 0);
  return nodes;
}

function isMoreSpecific(candidate, current) {
  if (!current) {
    return true;
  }
  if (candidate.depth !== current.depth) {
    return candidate.depth > current.depth;
  }
  const candidateLength = candidate.end - candidate.start;
  const currentLength = current.end - current.start;
  if (candidateLength !== currentLength) {
    return candidateLength < currentLength;
  }
  return candidate.order < current.order;
}

function findTargetNode(nodes, start, end) {
  if (end > start) {
    let exact = null;
    for (const node of nodes) {
      if (node.start === start && node.end === end) {
        if (isMoreSpecific(node, exact)) {
          exact = node;
        }
      }
    }
    if (exact) {
      return exact;
    }

    let container = null;
    for (const node of nodes) {
      if (node.start <= start && node.end >= end) {
        if (isMoreSpecific(node, container)) {
          container = node;
        }
      }
    }
    if (container) {
      return container;
    }
  }

  let sameStart = null;
  let containingStart = null;
  for (const node of nodes) {
    if (node.start <= start && start <= node.end) {
      if (isMoreSpecific(node, containingStart)) {
        containingStart = node;
      }
      if (node.start === start && isMoreSpecific(node, sameStart)) {
        sameStart = node;
      }
    }
  }
  return sameStart || containingStart;
}

export function mapValuesToNodes(cstRoot, records) {
  const nodes = collectCstNodes(cstRoot);
  const nodeValues = new Map();
  const nodeInfo = new Map();

  if (Array.isArray(records)) {
    for (let index = 0; index < records.length; index += 1) {
      const record = records[index];
      if (
        !record ||
        !record.hasSource ||
        !Number.isFinite(record.start) ||
        !Number.isFinite(record.end)
      ) {
        continue;
      }
      const target = findTargetNode(nodes, record.start, record.end);
      if (!target) {
        continue;
      }
      let entries = nodeValues.get(target.node);
      if (!entries) {
        entries = [];
        nodeValues.set(target.node, entries);
        nodeInfo.set(target.node, target);
      }
      entries.push({
        recordIndex: index,
        record,
        severity: record.diagnosticSeverity || null,
      });
    }
  }

  const mappedNodes = [];
  let created = 0;
  for (const [node, entries] of nodeValues.entries()) {
    const info = nodeInfo.get(node);
    const hasError = entries.some((entry) => entry.severity === "error");
    const hasWarning = entries.some((entry) => entry.severity === "warning");
    const severity = hasError ? "error" : hasWarning ? "warning" : null;
    mappedNodes.push({
      id: 0,
      node,
      start: info.start,
      end: info.end,
      depth: info.depth,
      order: entries.length > 0 ? entries[0].recordIndex : created,
      entries,
      severity,
    });
    created += 1;
  }

  mappedNodes.sort(
    (left, right) =>
      left.start - right.start ||
      right.end - left.end ||
      left.depth - right.depth ||
      left.order - right.order,
  );
  for (let index = 0; index < mappedNodes.length; index += 1) {
    mappedNodes[index].id = index;
  }

  return { nodeValues, mappedNodes };
}

export function findMappedNodeAtOffset(mappedNodes, offset) {
  if (!Array.isArray(mappedNodes) || !Number.isFinite(offset)) {
    return null;
  }
  let best = null;
  let bestLength = Infinity;

  for (const mapped of mappedNodes) {
    if (offset < mapped.start || offset >= mapped.end) {
      continue;
    }
    const length = mapped.end - mapped.start;
    if (
      best === null ||
      length < bestLength ||
      (length === bestLength &&
        (mapped.depth > best.depth ||
          (mapped.depth === best.depth && mapped.order < best.order)))
    ) {
      best = mapped;
      bestLength = length;
    }
  }
  return best;
}

export function renderValueHighlights(source, mappedNodes) {
  const ranges = [];
  if (Array.isArray(mappedNodes)) {
    for (const mapped of mappedNodes) {
      if (
        !mapped ||
        !Number.isFinite(mapped.start) ||
        !Number.isFinite(mapped.end)
      ) {
        continue;
      }
      const start = Math.min(
        source.length,
        Math.max(0, Math.trunc(mapped.start)),
      );
      const end = Math.min(
        source.length,
        Math.max(start, Math.trunc(mapped.end)),
      );
      if (end <= start) {
        continue;
      }
      ranges.push({
        id: mapped.id,
        start,
        end,
        depth: mapped.depth,
        length: end - start,
        order: mapped.order,
        severity: mapped.severity,
      });
    }
  }

  if (ranges.length === 0 || source.length === 0) {
    return escapeHtml(source);
  }

  const boundaries = new Set([0, source.length]);
  const startsAt = new Map();
  const endsAt = new Map();
  for (const range of ranges) {
    boundaries.add(range.start);
    boundaries.add(range.end);
    if (!startsAt.has(range.start)) {
      startsAt.set(range.start, []);
    }
    startsAt.get(range.start).push(range);
    if (!endsAt.has(range.end)) {
      endsAt.set(range.end, []);
    }
    endsAt.get(range.end).push(range);
  }

  const sortedBoundaries = Array.from(boundaries).sort(
    (left, right) => left - right,
  );
  let active = [];
  let html = "";

  for (let index = 0; index < sortedBoundaries.length - 1; index += 1) {
    const start = sortedBoundaries[index];
    const end = sortedBoundaries[index + 1];
    if (endsAt.has(start)) {
      const ending = new Set(endsAt.get(start));
      active = active.filter((range) => !ending.has(range));
    }
    if (startsAt.has(start)) {
      for (const range of startsAt.get(start)) {
        active.push(range);
      }
    }
    if (end <= start) {
      continue;
    }

    const text = escapeHtml(source.slice(start, end));
    if (active.length === 0) {
      html += text;
      continue;
    }

    const ordered = active.slice().sort(
      (left, right) =>
        left.depth - right.depth ||
        right.length - left.length ||
        left.order - right.order ||
        left.id - right.id,
    );
    let opening = "";
    for (const range of ordered) {
      const tone =
        range.severity === "error"
          ? " value-node--error"
          : range.severity === "warning"
            ? " value-node--warning"
            : "";
      opening += `<span class="value-node${tone}" data-value-node="${range.id}">`;
    }
    html += opening + text + "</span>".repeat(ordered.length);
  }

  return html;
}

export function valueTypeLabel(record) {
  if (!record) {
    return "";
  }
  const type =
    typeof record.type === "string" && record.type.length > 0
      ? record.type
      : "value";
  if (record.constructor) {
    return `${type} · ${record.constructor}`;
  }
  return type;
}
