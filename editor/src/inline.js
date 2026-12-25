const HTML_ESCAPES = {
  "&": "&amp;",
  "<": "&lt;",
  ">": "&gt;",
  '"': "&quot;",
  "'": "&#39;",
};

export function escapeHtml(text) {
  return text.replace(/[&<>"']/g, (character) => HTML_ESCAPES[character]);
}

export function renderInlineLine(line) {
  const pattern = /\*([^*\n]+)\*/g;
  let html = "";
  let cursor = 0;

  for (const match of line.matchAll(pattern)) {
    html += escapeHtml(line.slice(cursor, match.index));
    html += `<span class="inline-marker">*</span><b>${escapeHtml(match[1])}</b><span class="inline-marker">*</span>`;
    cursor = match.index + match[0].length;
  }

  html += escapeHtml(line.slice(cursor));
  return html;
}

export function renderInlineDocument(source) {
  return source
    .split("\n")
    .map((line) => `<div class="editor__backdrop-line">${renderInlineLine(line)}</div>`)
    .join("");
}
