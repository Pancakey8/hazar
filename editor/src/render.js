export const structureHandlers = {
  bold: {
    authoring: { tag: "b" },
    document: { tag: "strong" },
  },
  italic: {
    authoring: { tag: "i" },
    document: { tag: "em" },
  },
  heading1: {
    authoring: { tag: "b", className: "editor__heading" },
    document: { tag: "h1", inlineTag: "strong" },
  },
  heading2: {
    authoring: { tag: "b", className: "editor__heading" },
    document: { tag: "h2", inlineTag: "strong" },
  },
  heading3: {
    authoring: { tag: "b", className: "editor__heading" },
    document: { tag: "h3", inlineTag: "strong" },
  },
};

const HTML_ESCAPES = {
  "&": "&amp;",
  "<": "&lt;",
  ">": "&gt;",
  '"': "&quot;",
  "'": "&#39;",
};

export function escapeHtml(text) {
  return String(text ?? "").replace(
    /[&<>"']/g,
    (character) => HTML_ESCAPES[character],
  );
}

function clamp(value, minimum, maximum) {
  const numeric = Number.isFinite(value) ? value : 0;
  return Math.min(maximum, Math.max(minimum, numeric));
}

function sourceSlice(source, start, end) {
  const sliceStart = clamp(start, 0, source.length);
  const sliceEnd = clamp(end, sliceStart, source.length);
  return source.slice(sliceStart, sliceEnd);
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
  return `<span class="inline-marker">${escapeHtml(marker)}</span>`;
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

function wrapDocumentTag(tag, content) {
  if (!tag) {
    return content;
  }
  return `<${tag}>${content}</${tag}>`;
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

function renderRangeAuthoring(source, start, end, children, context) {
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

function renderNodeAuthoring(node, source, context) {
  if (!node || typeof node !== "object") {
    return "";
  }
  const start = clamp(node.start, 0, source.length);
  const end = clamp(node.end, start, source.length);

  if (node.kind === "COMMENT") {
    return `<span class="editor__comment">${escapeHtml(source.slice(start, end))}</span>`;
  }
  if (node.kind === "ERROR") {
    return `<span class="editor__diagnostic">${escapeHtml(source.slice(start, end))}</span>`;
  }

  if (
    node.kind === "WRAPPING_ESCAPE" ||
    node.kind === "INLINE_READER_ESCAPE" ||
    node.kind === "BLOCK_READER_ESCAPE"
  ) {
    const wrapping = node.kind === "WRAPPING_ESCAPE";
    const marker = markerForNode(node, source, wrapping);
    if (marker === null) {
      return escapeHtml(source.slice(start, end));
    }
    const contentStart = wrapping ? start + marker.length : start + marker.length;
    const contentEnd = wrapping ? end - marker.length : end;
    const entry = structureHandlers[node.name];
    const entryAuthoring = entry && entry.authoring;

    if (entryAuthoring) {
      const inner = renderRangeAuthoring(
        source,
        contentStart,
        contentEnd,
        node.children,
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

  const positive = positiveChildren(node);
  if (positive.length > 0) {
    return renderRangeAuthoring(source, start, end, positive, context);
  }
  return escapeHtml(source.slice(start, end));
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

function renderInlineRange(source, start, end, children) {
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
    html += renderInlineNode(child, source);
    cursor = childEnd;
  }
  if (cursor < rangeEnd) {
    html += escapeHtml(source.slice(cursor, rangeEnd));
  }
  return html;
}

function renderInlineNode(node, source) {
  if (!node || typeof node !== "object") {
    return "";
  }
  const start = clamp(node.start, 0, source.length);
  const end = clamp(node.end, start, source.length);

  if (node.kind === "PLAIN_TEXT") {
    return escapeHtml(source.slice(start, end));
  }
  if (node.kind === "LITERAL_BACKSLASH") {
    return escapeHtml(
      typeof node.text === "string" && node.text.length > 0
        ? node.text
        : source.slice(start, end),
    );
  }
  if (node.kind === "WRAPPING_ESCAPE") {
    const marker = markerForNode(node, source, true);
    const entry = structureHandlers[node.name];
    if (marker !== null && entry && entry.document && entry.document.tag) {
      const contentStart = start + marker.length;
      const contentEnd = end - marker.length;
      const inner = renderInlineRange(
        source,
        contentStart,
        contentEnd,
        node.children,
      );
      return wrapDocumentTag(entry.document.tag, inner);
    }
    return escapeHtml(source.slice(start, end));
  }
  if (node.kind === "INLINE_READER_ESCAPE" || node.kind === "BLOCK_READER_ESCAPE") {
    const marker = markerForNode(node, source, false);
    const entry = structureHandlers[node.name];
    if (marker !== null && entry && entry.document && entry.document.tag) {
      const inlineTag = entry.document.inlineTag || entry.document.tag;
      const positive = positiveChildren(node);
      const inner =
        positive.length > 0
          ? renderInlineRange(
              source,
              positive[0].start,
              positive[positive.length - 1].end,
              positive,
            )
          : escapeHtml(source.slice(start + marker.length, end));
      return wrapDocumentTag(inlineTag, inner);
    }
    return escapeHtml(source.slice(start, end));
  }
  if (node.kind === "COMMENT") {
    return escapeHtml(source.slice(start, end));
  }
  return escapeHtml(source.slice(start, end));
}

function headingEntry(node) {
  if (!node || node.kind !== "BLOCK_READER_ESCAPE") {
    return null;
  }
  const entry = structureHandlers[node.name];
  if (!entry || !entry.document || !entry.document.tag) {
    return null;
  }
  if (!/^h[1-6]$/.test(entry.document.tag)) {
    return null;
  }
  return entry;
}

function renderHeadingDocument(node, source, entry) {
  const marker = markerForNode(node, source, false);
  if (marker === null) {
    return null;
  }
  const positive = positiveChildren(node);
  if (positive.length === 0) {
    return null;
  }
  const inner = renderInlineRange(
    source,
    positive[0].start,
    positive[positive.length - 1].end,
    positive,
  );
  return wrapDocumentTag(entry.document.tag, inner);
}

function renderDocumentFallback(source) {
  return `<div class="sheet__document"><pre class="sheet__fallback">${escapeHtml(source)}</pre></div>`;
}

export function renderDocument(result) {
  const source =
    result && typeof result.source === "string" ? result.source : "";
  try {
    if (!result || !result.ok || !result.root) {
      return renderDocumentFallback(source);
    }

    const root = result.root;
    const start = clamp(root.start, 0, source.length);
    const end = clamp(root.end, start, source.length);
    const positive = positiveChildren(root);
    if (!childrenFitRange(source, positive, start, end)) {
      return renderDocumentFallback(source);
    }

    const lines = [];
    let currentLine = "";

    const pushLine = () => {
      lines.push({ type: "line", html: currentLine });
      currentLine = "";
    };

    const appendPlainText = (text) => {
      let segmentStart = 0;
      for (let index = 0; index < text.length; index += 1) {
        const character = text[index];
        if (character === "\n" || character === "\r") {
          currentLine += escapeHtml(text.slice(segmentStart, index));
          pushLine();
          if (character === "\r" && text[index + 1] === "\n") {
            index += 1;
          }
          segmentStart = index + 1;
        }
      }
      currentLine += escapeHtml(text.slice(segmentStart));
    };

    let cursor = start;
    for (const child of positive) {
      const childStart = clamp(child.start, 0, source.length);
      const childEnd = clamp(child.end, childStart, source.length);
      if (childStart > cursor) {
        appendPlainText(source.slice(cursor, childStart));
      }

      const entry = headingEntry(child);
      if (entry) {
        const headingHtml = renderHeadingDocument(child, source, entry);
        if (headingHtml !== null) {
          if (currentLine.length > 0) {
            pushLine();
          }
          lines.push({ type: "block", html: headingHtml });
          cursor = childEnd;
          continue;
        }
      }

      if (child.kind === "PLAIN_TEXT") {
        appendPlainText(source.slice(childStart, childEnd));
      } else if (
        child.kind === "WRAPPING_ESCAPE" ||
        child.kind === "LITERAL_BACKSLASH"
      ) {
        currentLine += renderInlineNode(child, source);
      } else if (
        child.kind === "INLINE_READER_ESCAPE" ||
        child.kind === "BLOCK_READER_ESCAPE"
      ) {
        const entryValue = structureHandlers[child.name];
        if (
          child.kind === "INLINE_READER_ESCAPE" &&
          entryValue &&
          entryValue.document &&
          entryValue.document.tag
        ) {
          currentLine += renderInlineNode(child, source);
        } else {
          appendPlainText(source.slice(childStart, childEnd));
        }
      } else {
        appendPlainText(source.slice(childStart, childEnd));
      }
      cursor = childEnd;
    }

    if (cursor < end) {
      appendPlainText(source.slice(cursor, end));
    }
    if (currentLine.length > 0) {
      pushLine();
    }

    let html = "";
    let paragraph = [];
    const flushParagraph = () => {
      if (paragraph.length === 0) {
        return;
      }
      html += `<p>${paragraph.join("<br>")}</p>`;
      paragraph = [];
    };

    for (const line of lines) {
      if (line.type === "block") {
        flushParagraph();
        html += line.html;
        continue;
      }
      if (line.html.trim().length === 0) {
        flushParagraph();
        continue;
      }
      paragraph.push(line.html);
    }
    flushParagraph();

    if (html.length === 0) {
      html = '<p class="sheet__empty">Start writing to shape the document.</p>';
    }
    return `<div class="sheet__document">${html}</div>`;
  } catch {
    return renderDocumentFallback(source);
  }
}
