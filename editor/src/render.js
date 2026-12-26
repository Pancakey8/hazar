import {
  escapeHtml,
  isSyntaxContext,
  leafTokenClass,
  renderGapTokens,
} from "./highlight.js";

export { escapeHtml };

export const structureHandlers = {
  bold: {
    authoring: { tag: "b" },
  },
  italic: {
    authoring: { tag: "i" },
  },
  heading1: {
    authoring: { tag: "b", className: "editor__heading" },
  },
  heading2: {
    authoring: { tag: "b", className: "editor__heading" },
  },
  heading3: {
    authoring: { tag: "b", className: "editor__heading" },
  },
};

const DIAGNOSTIC_FLAG = 1 << 5;

function clamp(value, minimum, maximum) {
  const numeric = Number.isFinite(value) ? value : 0;
  return Math.min(maximum, Math.max(minimum, numeric));
}

function positiveChildren(node) {
  if (!node || !Array.isArray(node.children)) {
    return [];
  }
  return node.children.filter(
    (child) =>
      child &&
      Number.isFinite(child.start) &&
      Number.isFinite(child.end) &&
      child.end > child.start,
  );
}

function childrenFitRange(source, children, start, end) {
  let cursor = start;
  for (const child of children) {
    const childStart = clamp(child.start, 0, source.length);
    const childEnd = clamp(child.end, childStart, source.length);
    if (childStart < cursor || childEnd > end) {
      return false;
    }
    cursor = childEnd;
  }
  return true;
}

function markerSpan(marker) {
  return `<span class="inline-marker token--marker">${escapeHtml(marker)}</span>`;
}

function wrapAuthoringTag(entry, content) {
  if (!entry || !entry.tag) {
    return content;
  }
  const className = entry.className
    ? ` class="${escapeHtml(entry.className)}"`
    : "";
  return `<${entry.tag}${className}>${content}</${entry.tag}>`;
}

function markerForNode(node, source, wrapping) {
  const marker = typeof node.text === "string" ? node.text : "";
  if (marker.length === 0) {
    return null;
  }
  if (!source.startsWith(marker, node.start)) {
    return null;
  }
  if (wrapping) {
    if (node.end - marker.length < node.start + marker.length) {
      return null;
    }
    if (!source.startsWith(marker, node.end - marker.length)) {
      return null;
    }
  }
  return marker;
}

function hasDiagnosticFlag(node) {
  return Boolean(node && (node.flags & DIAGNOSTIC_FLAG));
}

function withDiagnosticWrapper(node, html) {
  if (!hasDiagnosticFlag(node)) {
    return html;
  }
  return `<span class="editor__diagnostic token--diagnostic">${html}</span>`;
}

function renderPlainRange(source, start, end, children, context) {
  const rangeStart = clamp(start, 0, source.length);
  const rangeEnd = clamp(end, rangeStart, source.length);
  const positive = positiveChildren({ children });
  if (!childrenFitRange(source, positive, rangeStart, rangeEnd)) {
    return escapeHtml(source.slice(rangeStart, rangeEnd));
  }

  let html = "";
  let cursor = rangeStart;
  for (const child of positive) {
    const childStart = clamp(child.start, 0, source.length);
    const childEnd = clamp(child.end, childStart, source.length);
    if (childStart > cursor) {
      html += escapeHtml(source.slice(cursor, childStart));
    }
    html += renderNodeAuthoring(child, source, context);
    cursor = childEnd;
  }
  if (cursor < rangeEnd) {
    html += escapeHtml(source.slice(cursor, rangeEnd));
  }
  return html;
}

function renderSyntaxRange(source, start, end, node, positive, context) {
  const rangeStart = clamp(start, 0, source.length);
  const rangeEnd = clamp(end, rangeStart, source.length);
  if (!childrenFitRange(source, positive, rangeStart, rangeEnd)) {
    return escapeHtml(source.slice(rangeStart, rangeEnd));
  }

  const state = { seenIdentifier: false };
  let html = "";
  let cursor = rangeStart;
  for (const child of positive) {
    const childStart = clamp(child.start, 0, source.length);
    const childEnd = clamp(child.end, childStart, source.length);
    if (childStart > cursor) {
      html += renderGapTokens(
        source.slice(cursor, childStart),
        node.kind,
        node,
        state,
      );
    }
    html += renderNodeAuthoring(child, source, context);
    cursor = childEnd;
  }
  if (cursor < rangeEnd) {
    html += renderGapTokens(
      source.slice(cursor, rangeEnd),
      node.kind,
      node,
      state,
    );
  }
  return html;
}

function renderNodeAuthoring(node, source, context) {
  if (!node || typeof node !== "object") {
    return "";
  }
  const start = clamp(node.start, 0, source.length);
  const end = clamp(node.end, start, source.length);
  const slice = source.slice(start, end);
  const kind = node.kind;

  if (kind === "PLAIN_TEXT") {
    return escapeHtml(slice);
  }

  if (kind === "COMMENT") {
    return `<span class="editor__comment token--comment">${escapeHtml(slice)}</span>`;
  }

  if (kind === "ERROR") {
    return `<span class="editor__diagnostic token--diagnostic">${escapeHtml(slice)}</span>`;
  }

  if (kind === "STATEMENT_MARKER") {
    const inner = renderPlainRange(
      source,
      start,
      end,
      positiveChildren(node),
      context,
    );
    return `<span class="editor__marker token--marker">${inner}</span>`;
  }

  if (kind === "STATEMENT_FLAG") {
    const diagnostic = hasDiagnosticFlag(node)
      ? " editor__diagnostic token--diagnostic"
      : "";
    return `<span class="token--flag${diagnostic}">${escapeHtml(slice)}</span>`;
  }

  if (
    kind === "WRAPPING_ESCAPE" ||
    kind === "INLINE_READER_ESCAPE" ||
    kind === "BLOCK_READER_ESCAPE"
  ) {
    const wrapping = kind === "WRAPPING_ESCAPE";
    const marker = markerForNode(node, source, wrapping);
    if (marker === null) {
      return escapeHtml(slice);
    }
    const contentStart = start + marker.length;
    const contentEnd = wrapping ? end - marker.length : end;
    const entry = structureHandlers[node.name];
    const entryAuthoring = entry && entry.authoring;

    if (entryAuthoring) {
      const inner = renderPlainRange(
        source,
        contentStart,
        contentEnd,
        positiveChildren(node),
        context,
      );
      const styled = wrapAuthoringTag(entryAuthoring, inner);
      return wrapping
        ? `${markerSpan(marker)}${styled}${markerSpan(marker)}`
        : `${markerSpan(marker)}${styled}`;
    }

    const inner = escapeHtml(source.slice(contentStart, contentEnd));
    return wrapping
      ? `${markerSpan(marker)}${inner}${markerSpan(marker)}`
      : `${markerSpan(marker)}${inner}`;
  }

  if (kind === "EXPRESSION_ESCAPE") {
    const positive = positiveChildren(node);
    return renderSyntaxRange(source, start, end, node, positive, context);
  }

  if (kind === "VARIABLE_EXPRESSION") {
    let className = "token--identifier";
    if (slice === "true" || slice === "false" || slice === "nil") {
      className = "token--atom";
    } else if (
      slice === "and" ||
      slice === "or" ||
      slice === "match"
    ) {
      className = "token--keyword";
    }
    const diagnostic = hasDiagnosticFlag(node)
      ? " editor__diagnostic token--diagnostic"
      : "";
    return `<span class="${className}${diagnostic}">${escapeHtml(slice)}</span>`;
  }

  const leafClass = leafTokenClass(kind);
  if (leafClass) {
    const diagnostic = hasDiagnosticFlag(node)
      ? " editor__diagnostic token--diagnostic"
      : "";
    return `<span class="${leafClass}${diagnostic}">${escapeHtml(slice)}</span>`;
  }

  const positive = positiveChildren(node);

  if (isSyntaxContext(kind)) {
    const html =
      positive.length === 0
        ? renderGapTokens(slice, kind, node, { seenIdentifier: false })
        : renderSyntaxRange(source, start, end, node, positive, context);
    return withDiagnosticWrapper(node, html);
  }

  if (positive.length > 0) {
    return withDiagnosticWrapper(
      node,
      renderPlainRange(source, start, end, positive, context),
    );
  }

  return withDiagnosticWrapper(node, escapeHtml(slice));
}

export function renderAuthoring(result) {
  const source =
    result && typeof result.source === "string" ? result.source : "";
  try {
    if (!result || !result.ok || !result.root) {
      return escapeHtml(source);
    }
    return renderNodeAuthoring(result.root, source, {});
  } catch {
    return escapeHtml(source);
  }
}
