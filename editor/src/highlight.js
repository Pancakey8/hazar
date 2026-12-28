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

export const CONTEXT_KINDS = new Set([
  "STATEMENT_BLOCK",
  "BLOCK",
  "ARG_BLOCK",
  "BLOCK_EXPRESSION",
  "LET_STATEMENT",
  "FUNCTION_DECLARATION",
  "MACRO_DECLARATION",
  "TYPE_DECLARATION",
  "ASSIGNMENT_STATEMENT",
  "EMIT_STATEMENT",
  "THROW_STATEMENT",
  "EXIT_STATEMENT",
  "LABEL_STATEMENT",
  "EXPRESSION_STATEMENT",
  "PARAMETER_LIST",
  "PARAMETER",
  "TYPE_FIELD_LIST",
  "TYPE_FIELD",
  "TRAILING_BODY",
  "MATCH_EXPRESSION",
  "MATCH_BRANCH",
  "GROUPED_EXPRESSION",
  "QUOTE_EXPRESSION",
  "UNQUOTE_EXPRESSION",
  "SPLICE_EXPRESSION",
  "CALL_EXPRESSION",
  "VARIABLE_EXPRESSION",
  "MEMBER_EXPRESSION",
  "INDEX_EXPRESSION",
  "UNARY_EXPRESSION",
  "OR_EXPRESSION",
  "AND_EXPRESSION",
  "EQUALITY_EXPRESSION",
  "COMPARISON_EXPRESSION",
  "ADDITIVE_EXPRESSION",
  "MULTIPLICATIVE_EXPRESSION",
  "PIPE_EXPRESSION",
  "BIND_PATTERN",
  "LITERAL_PATTERN",
  "CONSTRUCTOR_PATTERN",
  "REST_PATTERN",
]);

const LEAF_CLASSES = {
  INT_LITERAL: "token--number",
  FLOAT_LITERAL: "token--number",
  INT_VALUE: "token--number",
  FLOAT_VALUE: "token--number",
  STRING_LITERAL: "token--string",
  STRING_VALUE: "token--string",
  CHAR_LITERAL: "token--string",
  CHAR_VALUE: "token--string",
  BOOL_VALUE: "token--atom",
  NIL_VALUE: "token--atom",
  SYMBOL_VALUE: "token--identifier",
  LITERAL_BACKSLASH: "token--escape",
  BIND_PATTERN: "token--declaration",
  LET_BINDING: "token--declaration",
};

const LEADING_KEYWORDS = {
  LET_STATEMENT: "let",
  FUNCTION_DECLARATION: "fun",
  MACRO_DECLARATION: "macro",
  TYPE_DECLARATION: "type",
  EMIT_STATEMENT: "emit",
  THROW_STATEMENT: "throw",
  EXIT_STATEMENT: "exit",
  MATCH_EXPRESSION: "match",
  OR_EXPRESSION: "or",
  AND_EXPRESSION: "and",
};

const DECLARATION_CONTEXTS = new Set([
  "LET_STATEMENT",
  "FUNCTION_DECLARATION",
  "MACRO_DECLARATION",
  "TYPE_DECLARATION",
  "ASSIGNMENT_STATEMENT",
  "LABEL_STATEMENT",
  "PARAMETER",
  "TYPE_FIELD",
  "BIND_PATTERN",
  "REST_PATTERN",
]);

const CALLEE_CONTEXTS = new Set(["CALL_EXPRESSION", "CONSTRUCTOR_PATTERN"]);

const TWO_CHARACTER_OPERATORS = new Set([
  "==",
  "!=",
  "<=",
  ">=",
  "->",
  "..",
  "|>",
  "<|",
]);

const SINGLE_OPERATORS = new Set([
  "+",
  "-",
  "*",
  "/",
  "%",
  "<",
  ">",
  "=",
  "!",
  "?",
  ":",
]);

const PUNCTUATION = new Set(["(", ")", "{", "}", "[", "]", ",", ".", ";"]);

export function isSyntaxContext(kind) {
  return CONTEXT_KINDS.has(kind);
}

export function leafTokenClass(kind) {
  return LEAF_CLASSES[kind] || null;
}

function isWhitespace(character) {
  return (
    character === " " ||
    character === "\t" ||
    character === "\n" ||
    character === "\r" ||
    character === "\f" ||
    character === "\v"
  );
}

function isDigit(character) {
  const code = character.charCodeAt(0);
  return code >= 48 && code <= 57;
}

const { ID_START, ID_CONTINUE } = (() => {
  try {
    return {
      ID_START: new RegExp("^\\p{ID_Start}$", "u"),
      ID_CONTINUE: new RegExp("^\\p{ID_Continue}$", "u"),
    };
  } catch {
    return {
      ID_START: /^[A-Za-z_]$/,
      ID_CONTINUE: /^[A-Za-z0-9_]$/,
    };
  }
})();

function codePointString(text, index) {
  return String.fromCodePoint(text.codePointAt(index));
}

function isIdentifierStart(character) {
  return character === "_" || ID_START.test(character);
}

function isIdentifierContinue(character) {
  return ID_CONTINUE.test(character);
}

function classifyIdentifier(raw, contextKind, node, state) {
  const plain =
    raw.length >= 2 && raw[0] === "`" && raw[raw.length - 1] === "`"
      ? raw.slice(1, -1)
      : raw;

  if (plain === "true" || plain === "false" || plain === "nil") {
    return "token--atom";
  }
  if (plain === "and" || plain === "or" || plain === "set") {
    return "token--keyword";
  }
  if (LEADING_KEYWORDS[contextKind] === plain) {
    return "token--keyword";
  }

  const name = node && typeof node.name === "string" ? node.name : "";
  const isName = name.length > 0 && plain === name;

  if (CALLEE_CONTEXTS.has(contextKind)) {
    if (isName) {
      state.seenIdentifier = true;
      return "token--callee";
    }
    if (!state.seenIdentifier) {
      state.seenIdentifier = true;
      return "token--callee";
    }
    return "token--identifier";
  }

  if (DECLARATION_CONTEXTS.has(contextKind)) {
    if (isName) {
      state.seenIdentifier = true;
      return "token--declaration";
    }
    if (!state.seenIdentifier) {
      state.seenIdentifier = true;
      return "token--declaration";
    }
    return "token--identifier";
  }

  return "token--identifier";
}

export function renderGapTokens(text, contextKind, node = null, state = null) {
  const contextState = state || { seenIdentifier: false };
  const chunks = [];
  let plain = "";

  const flush = () => {
    if (plain.length > 0) {
      chunks.push(escapeHtml(plain));
      plain = "";
    }
  };

  const span = (className, value) => {
    flush();
    chunks.push(`<span class="${className}">${escapeHtml(value)}</span>`);
  };

  let index = 0;
  while (index < text.length) {
    const character = text[index];

    if (isWhitespace(character)) {
      const start = index;
      index += 1;
      while (index < text.length && isWhitespace(text[index])) {
        index += 1;
      }
      plain += text.slice(start, index);
      continue;
    }

    if (character === "#") {
      const start = index;
      while (
        index < text.length &&
        text[index] !== "\n" &&
        text[index] !== "\r"
      ) {
        index += 1;
      }
      span("token--comment", text.slice(start, index));
      continue;
    }

    if (character === '"') {
      const start = index;
      index += 1;
      while (index < text.length) {
        const current = text[index];
        if (current === "\\") {
          index += Math.min(2, text.length - index);
          continue;
        }
        if (current === '"') {
          index += 1;
          break;
        }
        if (current === "\n" || current === "\r") {
          break;
        }
        index += 1;
      }
      span("token--string", text.slice(start, index));
      continue;
    }

    if (character === "`") {
      const start = index;
      index += 1;
      while (
        index < text.length &&
        text[index] !== "`" &&
        text[index] !== "\n" &&
        text[index] !== "\r"
      ) {
        index += 1;
      }
      if (index < text.length && text[index] === "`") {
        index += 1;
      }
      const raw = text.slice(start, index);
      span(classifyIdentifier(raw, contextKind, node, contextState), raw);
      continue;
    }

    if (isDigit(character)) {
      const start = index;
      index += 1;
      while (index < text.length && isDigit(text[index])) {
        index += 1;
      }
      if (
        index + 1 < text.length &&
        text[index] === "." &&
        isDigit(text[index + 1])
      ) {
        index += 1;
        while (index < text.length && isDigit(text[index])) {
          index += 1;
        }
      }
      span("token--number", text.slice(start, index));
      continue;
    }

    if (character === "'") {
      const start = index;
      index += 1;
      while (index < text.length) {
        const current = text[index];
        if (current === "\\") {
          index += Math.min(2, text.length - index);
          continue;
        }
        if (current === "'") {
          if (text[index + 1] === "'") {
            index += 2;
            continue;
          }
          index += 1;
          break;
        }
        if (current === "\n" || current === "\r") {
          break;
        }
        index += codePointString(text, index).length;
      }
      span("token--string", text.slice(start, index));
      continue;
    }

    if (isIdentifierStart(codePointString(text, index))) {
      const start = index;
      let codePoint = codePointString(text, index);
      index += codePoint.length;
      while (index < text.length) {
        codePoint = codePointString(text, index);
        if (!isIdentifierContinue(codePoint)) {
          break;
        }
        index += codePoint.length;
      }
      const raw = text.slice(start, index);
      span(classifyIdentifier(raw, contextKind, node, contextState), raw);
      continue;
    }

    const pair = text.slice(index, index + 2);
    if (pair.length === 2 && TWO_CHARACTER_OPERATORS.has(pair)) {
      span("token--operator", pair);
      index += 2;
      continue;
    }

    if (character === "\\") {
      span("inline-marker token--escape", character);
      index += 1;
      continue;
    }

    if (character === "@") {
      span("token--marker", character);
      index += 1;
      continue;
    }

    if (SINGLE_OPERATORS.has(character)) {
      span("token--operator", character);
      index += 1;
      continue;
    }

    if (PUNCTUATION.has(character)) {
      span("token--punctuation", character);
      index += 1;
      continue;
    }

    plain += character;
    index += 1;
  }

  flush();
  return chunks.join("");
}
