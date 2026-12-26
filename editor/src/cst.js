const MODULE_URL = "./generated/hazar-cst.js";

let modulePromise = null;

function errorMessage(error) {
  if (error instanceof Error && error.message) {
    return error.message;
  }
  return String(error);
}

async function loadModule() {
  if (modulePromise === null) {
    modulePromise = import(MODULE_URL)
      .then(({ default: createHazarCstModule }) => createHazarCstModule())
      .catch((error) => {
        modulePromise = null;
        throw error;
      });
  }
  return modulePromise;
}

export function buildByteOffsetMap(source, byteLength) {
  const map = new Uint32Array(byteLength + 1);
  let byte = 0;

  for (let index = 0; index < source.length; ) {
    const codePoint = source.codePointAt(index);
    let units = 1;
    let scalar = codePoint;

    if (codePoint > 0xffff) {
      units = 2;
    } else if (codePoint >= 0xd800 && codePoint <= 0xdfff) {
      scalar = 0xfffd;
    }

    const length =
      scalar <= 0x7f ? 1 : scalar <= 0x7ff ? 2 : scalar <= 0xffff ? 3 : 4;
    const limit = Math.min(byte + length, byteLength);

    for (let offset = byte; offset < limit; offset += 1) {
      map[offset] = index;
    }

    byte += length;
    index += units;
  }

  for (let offset = Math.min(byte, byteLength); offset <= byteLength; offset += 1) {
    map[offset] = source.length;
  }
  map[byteLength] = source.length;
  return map;
}

export function mapOffset(map, byteOffset, sourceLength) {
  const index = Math.min(Math.max(0, Math.trunc(byteOffset)), map.length - 1);
  return Math.min(map[index], sourceLength);
}

function fallbackResult(source, message) {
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

function materialize(module, source) {
  const bytes = new TextEncoder().encode(source);
  const map = buildByteOffsetMap(source, bytes.length);
  const pointer = bytes.length === 0 ? 0 : module._malloc(bytes.length);
  const get = (name, argCount = 0) =>
    module.cwrap(
      name,
      "number",
      Array.from({ length: argCount }, () => "number"),
    );

  const api = {
    root: get("hazar_cst_root"),
    nodeCount: get("hazar_cst_node_count"),
    kindName: module.cwrap("hazar_cst_node_kind_name", "string", ["number"]),
    spanStart: get("hazar_cst_node_span_start", 1),
    spanEnd: get("hazar_cst_node_span_end", 1),
    namePointer: get("hazar_cst_node_name", 1),
    nameLength: get("hazar_cst_node_name_length", 1),
    textPointer: get("hazar_cst_node_text", 1),
    textLength: get("hazar_cst_node_text_length", 1),
    flags: get("hazar_cst_node_flags", 1),
    childCount: get("hazar_cst_node_child_count", 1),
    child: get("hazar_cst_node_child", 2),
    diagnosticCount: get("hazar_cst_diagnostic_count"),
    diagnosticStart: get("hazar_cst_diagnostic_span_start", 1),
    diagnosticEnd: get("hazar_cst_diagnostic_span_end", 1),
    diagnosticSeverity: get("hazar_cst_diagnostic_severity", 1),
    diagnosticMessagePointer: get("hazar_cst_diagnostic_message", 1),
    diagnosticMessageLength: get("hazar_cst_diagnostic_message_length", 1),
  };

  try {
    if (bytes.length > 0) {
      module.HEAPU8.set(bytes, pointer);
    }
    const parsed = module.ccall(
      "hazar_cst_parse",
      "number",
      ["number", "number"],
      [pointer, bytes.length],
    );
    if (parsed !== 1) {
      throw new Error("CST parser rejected the document");
    }

    const nodeCount = api.nodeCount() >>> 0;
    const rootId = api.root() >>> 0;
    if (rootId === 0xffffffff || rootId >= nodeCount) {
      throw new Error("CST parser returned no root node");
    }

    const buildNode = (id) => {
      const nameLength = api.nameLength(id) >>> 0;
      const textLength = api.textLength(id) >>> 0;
      const name =
        nameLength === 0
          ? ""
          : module.UTF8ToString(api.namePointer(id) >>> 0, nameLength);
      const text =
        textLength === 0
          ? ""
          : module.UTF8ToString(api.textPointer(id) >>> 0, textLength);
      const childCount = api.childCount(id) >>> 0;
      const children = [];

      for (let index = 0; index < childCount; index += 1) {
        const childId = api.child(id, index) >>> 0;
        if (childId === 0xffffffff || childId >= nodeCount) {
          throw new Error("CST parser returned an invalid child node");
        }
        children.push(buildNode(childId));
      }

      return {
        kind: api.kindName(id),
        start: mapOffset(map, api.spanStart(id) >>> 0, source.length),
        end: mapOffset(map, api.spanEnd(id) >>> 0, source.length),
        name,
        text,
        flags: api.flags(id) >>> 0,
        children,
      };
    };

    const root = buildNode(rootId);
    const diagnostics = [];
    const diagnosticCount = api.diagnosticCount() >>> 0;

    for (let index = 0; index < diagnosticCount; index += 1) {
      const messageLength = api.diagnosticMessageLength(index) >>> 0;
      const message =
        messageLength === 0
          ? ""
          : module.UTF8ToString(
              api.diagnosticMessagePointer(index) >>> 0,
              messageLength,
            );
      diagnostics.push({
        severity:
          (api.diagnosticSeverity(index) >>> 0) === 1 ? "error" : "warning",
        start: mapOffset(map, api.diagnosticStart(index) >>> 0, source.length),
        end: mapOffset(map, api.diagnosticEnd(index) >>> 0, source.length),
        message,
      });
    }

    root.diagnostics = diagnostics;
    return {
      ok: true,
      source,
      root,
      diagnostics,
      nodeCount,
      error: null,
    };
  } finally {
    if (pointer !== 0) {
      module._free(pointer);
    }
  }
}

export async function initializeCst() {
  try {
    await loadModule();
    return { ok: true, error: null };
  } catch (error) {
    return { ok: false, error: errorMessage(error) };
  }
}

export async function parseDocument(input) {
  const source = typeof input === "string" ? input : String(input ?? "");

  try {
    const module = await loadModule();
    return materialize(module, source);
  } catch (error) {
    return fallbackResult(
      source,
      `CST parser unavailable: ${errorMessage(error)}`,
    );
  }
}
