#include "airside/browser/input/page_scripts.h"

#include <string_view>

namespace airframe::page_scripts {

namespace {

// `text` as a JavaScript string literal.
std::string Quote(std::string_view text) {
  std::string out = "\"";
  for (const char c : text) {
    switch (c) {
      case '"':
        out += "\\\"";
        break;
      case '\\':
        out += "\\\\";
        break;
      case '\n':
        out += "\\n";
        break;
      case '\r':
        out += "\\r";
        break;
      case '\t':
        out += "\\t";
        break;
      default:
        if (static_cast<unsigned char>(c) < 0x20) {
          static constexpr char kHex[] = "0123456789abcdef";
          out += "\\u00";
          out += kHex[(c >> 4) & 0xf];
          out += kHex[c & 0xf];
        } else {
          out += c;
        }
    }
  }
  // U+2028 and U+2029 end lines in old engines' string literals; not in
  // V8's, so they can stay.
  return out + "\"";
}

bool IsSpace(char c) {
  return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\f' ||
         c == '\v';
}

bool IsWordChar(char c) {
  return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
         (c >= '0' && c <= '9') || c == '_' || c == '$' ||
         static_cast<unsigned char>(c) >= 0x80;
}

std::string Trim(std::string_view text) {
  while (!text.empty() && (IsSpace(text.front()))) {
    text.remove_prefix(1);
  }
  while (!text.empty() && (IsSpace(text.back()) || text.back() == ';')) {
    text.remove_suffix(1);
  }
  return std::string(text);
}

// What a rough look at a script finds: whether it uses `await` outside
// strings and comments, and where its top-level statements may end (after
// a `;`, or a line break that doesn't continue an expression). Regular
// expressions are told from division by what comes before; a wrong guess
// only costs a form that doesn't compile.
struct Shape {
  bool await = false;
  std::vector<size_t> ends;  // offsets just past a statement's end
};

Shape Look(std::string_view s) {
  Shape shape;
  // Open brackets; '`' for a template literal, '$' for a ${} inside one.
  std::string stack;
  char last = 0;  // the last significant character outside strings
  auto in_template = [&] { return !stack.empty() && stack.back() == '`'; };
  for (size_t i = 0; i < s.size(); ++i) {
    const char c = s[i];
    if (in_template()) {
      if (c == '\\') {
        ++i;
      } else if (c == '`') {
        stack.pop_back();
        last = '`';
      } else if (c == '$' && i + 1 < s.size() && s[i + 1] == '{') {
        stack.push_back('$');
        ++i;
        last = '{';
      }
      continue;
    }
    if (c == '\'' || c == '"') {
      for (++i; i < s.size() && s[i] != c && s[i] != '\n'; ++i) {
        if (s[i] == '\\') {
          ++i;
        }
      }
      last = c;
      continue;
    }
    if (c == '`') {
      stack.push_back('`');
      continue;
    }
    if (c == '/' && i + 1 < s.size() && s[i + 1] == '/') {
      while (i < s.size() && s[i] != '\n') {
        ++i;
      }
      --i;  // the line break counts
      continue;
    }
    if (c == '/' && i + 1 < s.size() && s[i + 1] == '*') {
      const size_t end = s.find("*/", i + 2);
      i = end == std::string_view::npos ? s.size() : end + 1;
      continue;
    }
    if (c == '/' &&
        (last == 0 || std::string_view("(,=:[!&|?{};+-*%<>~^").find(last) !=
                          std::string_view::npos)) {
      // A regular expression.
      bool in_class = false;
      for (++i; i < s.size() && s[i] != '\n'; ++i) {
        if (s[i] == '\\') {
          ++i;
        } else if (s[i] == '[') {
          in_class = true;
        } else if (s[i] == ']') {
          in_class = false;
        } else if (s[i] == '/' && !in_class) {
          break;
        }
      }
      last = 'r';
      continue;
    }
    if (IsWordChar(c)) {
      const size_t start = i;
      while (i + 1 < s.size() && IsWordChar(s[i + 1])) {
        ++i;
      }
      if (s.substr(start, i + 1 - start) == "await" &&
          (start == 0 || s[start - 1] != '.')) {
        shape.await = true;
      }
      last = 'w';
      continue;
    }
    if (c == '(' || c == '[' || c == '{') {
      stack.push_back(c);
    } else if (c == ')' || c == ']' || c == '}') {
      if (!stack.empty()) {
        const bool closes_template_part = stack.back() == '$';
        stack.pop_back();
        if (closes_template_part) {
          continue;  // back in the template literal
        }
      }
    }
    if (stack.empty()) {
      if (c == ';') {
        shape.ends.push_back(i + 1);
      } else if (c == '\n' && last != 0 &&
                 std::string_view(",([{=+-*/%&|?:.!<>~^").find(last) ==
                     std::string_view::npos) {
        // A line break ends the statement unless the next line goes on
        // with it.
        size_t next = i + 1;
        while (next < s.size() && IsSpace(s[next])) {
          ++next;
        }
        if (next < s.size() &&
            std::string_view(".)]},?:+-*/%&|=<>").find(s[next]) ==
                std::string_view::npos) {
          shape.ends.push_back(i + 1);
        }
      }
    }
    if (!IsSpace(c)) {
      last = c;
    }
  }
  return shape;
}

// Whether `statement` can't be returned (a declaration or a statement that
// isn't an expression).
bool IsStatement(std::string_view statement) {
  if (statement.starts_with("{")) {
    return true;
  }
  static constexpr std::string_view kKeywords[] = {
      "const",   "let",    "var",    "if",     "for",      "while",
      "do",      "switch", "try",    "return", "throw",    "function",
      "class",   "import", "export", "break",  "continue", "async function",
      "debugger"};
  for (std::string_view keyword : kKeywords) {
    if (statement.starts_with(keyword) &&
        (statement.size() == keyword.size() ||
         !IsWordChar(statement[keyword.size()]))) {
      return true;
    }
  }
  return false;
}

// Runs `expression` (JavaScript source) and answers as EvalFormsFor says.
std::string Settle(const std::string& expression) {
  return "(() => { const A = (globalThis.__airside ||= {});\n"
         "const why = (e) => e instanceof Error ? e.name + ': ' + e.message "
         ": 'Uncaught ' + String(e);\n"
         "try { const v = " +
         expression +
         ";\n"
         "if (v === null || (typeof v !== 'object' && typeof v !== "
         "'function') || typeof v.then !== 'function') return {done: true, "
         "value: v};\n"
         "const evals = (A.evals ||= new Map()); const id = (A.next = "
         "(A.next || 0) + 1);\n"
         "evals.set(id, {pending: true});\n"
         "Promise.resolve(v).then((value) => evals.set(id, {done: true, "
         "value}), (e) => evals.set(id, {done: true, error: why(e)}));\n"
         "return {airside_eval: id};\n"
         "} catch (e) { return {done: true, error: why(e)}; } })()";
}

}  // namespace

EvalForms EvalFormsFor(const std::string& script) {
  EvalForms result;
  const Shape shape = Look(script);
  const std::string async = shape.await ? "async " : "";
  // The last statement with something in it: its value is the answer.
  std::string head, last;
  for (auto it = shape.ends.rbegin(); it != shape.ends.rend(); ++it) {
    const std::string rest = Trim(std::string_view(script).substr(*it));
    if (!rest.empty()) {
      head = script.substr(0, *it);
      last = rest;
      break;
    }
  }
  if (last.empty()) {
    // One statement: an expression, most likely.
    result.forms.push_back(
        Settle("(" + async + "() => (\n" + Trim(script) + "\n))()"));
  } else if (!IsStatement(last)) {
    result.forms.push_back(Settle("(" + async + "() => {\n" + head +
                                  "\nreturn (\n" + last + "\n);\n})()"));
  }
  if (shape.await) {
    // Statements without a value to give (or one they return).
    result.forms.push_back(Settle("(async () => {\n" + script + "\n})()"));
  } else {
    // As the page's console would: the script as it is, once it's known
    // to compile (else its null would hide the syntax error).
    result.check = static_cast<int>(result.forms.size());
    result.forms.push_back("(() => { const f = async () => {\n" + script +
                           "\n}; return {compiled: true}; })()");
    result.forms.push_back(script);
    result.raw_last = true;
  }
  return result;
}

std::string EvalPoll(int id) {
  return "(() => { const A = globalThis.__airside; const r = A && A.evals "
         "&& A.evals.get(" +
         std::to_string(id) +
         "); if (!r) return {gone: true}; if (r.done) A.evals.delete(" +
         std::to_string(id) + "); return r; })()";
}

bool IsElementTarget(const std::string& target) {
  return target.starts_with("css=") || (target.size() > 1 && target[0] == '@');
}

std::string FindTarget(const std::string& target) {
  const bool ref = target[0] == '@';
  const std::string spec = ref ? target.substr(1) : target.substr(4);
  return std::string(R"JS(((spec, ref) => {
  let el = null;
  if (ref) {
    const A = globalThis.__airside;
    const w = A && A.refs && A.refs[Number(spec) - 1];
    el = w && w.deref();
    if (!el || !el.isConnected)
      return {error: "no element @" + spec + " on the page now (read it again)"};
  } else {
    const find = (root) => {
      const e = root.querySelector(spec);
      if (e) return e;
      for (const n of root.querySelectorAll("*")) {
        if (n.shadowRoot) { const f = find(n.shadowRoot); if (f) return f; }
      }
      return null;
    };
    el = find(document);
    if (!el) return {error: "no element matches " + spec};
  }
  const r = el.getBoundingClientRect();
  const field = el.isContentEditable || el.localName === "textarea" ||
      (el.localName === "input" && !["button", "submit", "reset", "image",
        "checkbox", "radio", "file", "hidden", "color", "range"].includes(
        (el.getAttribute("type") || "text").toLowerCase()));
  return {x: r.left, y: r.top, w: r.width, h: r.height,
          vw: innerWidth, vh: innerHeight, field,
          draggable: !!(el.closest && el.closest('[draggable="true"]'))};
}))JS") + "(" +
         Quote(spec) + ", " + (ref ? "true" : "false") + ")";
}

std::string Read(int limit) {
  // Text in reading order, one line per block, with the elements a person
  // acts on numbered in place: [12 link: Osaka], [7 email: Email = ""].
  // Numbers stay with their elements while the document lives.
  return std::string(R"JS(((limit) => {
  const A = (globalThis.__airside ||= {});
  const refs = (A.refs ||= []);
  const ids = (A.ids ||= new WeakMap());
  const refOf = (el) => {
    let n = ids.get(el);
    if (!n) { refs.push(new WeakRef(el)); n = refs.length; ids.set(el, n); }
    return n;
  };
  const SKIP = new Set(["script", "style", "noscript", "template", "head",
    "svg", "canvas", "video", "audio", "iframe", "object", "embed", "map",
    "datalist"]);
  const BLOCK = new Set(["p", "div", "section", "article", "header",
    "footer", "nav", "main", "aside", "ul", "ol", "li", "dl", "dt", "dd",
    "table", "tr", "form", "fieldset", "figure", "figcaption", "blockquote",
    "pre", "h1", "h2", "h3", "h4", "h5", "h6", "hr", "br", "address",
    "details", "summary", "legend", "caption", "center", "menu", "dialog",
    "label", "option"]);
  const ROLES = new Set(["button", "link", "checkbox", "radio", "tab",
    "menuitem", "menuitemcheckbox", "menuitemradio", "option", "switch",
    "combobox", "textbox", "searchbox", "slider", "spinbutton", "treeitem"]);
  const clean = (s, max) => {
    s = (s || "").replace(/\s+/g, " ").trim();
    return max && s.length > max ? s.slice(0, max - 1) + "…" : s;
  };
  const labelOf = (el) => {
    const aria = el.getAttribute("aria-label");
    if (aria && clean(aria)) return clean(aria, 80);
    const by = el.getAttribute("aria-labelledby");
    if (by) {
      const t = by.split(/\s+/).map((id) => {
        const e = document.getElementById(id); return e ? e.textContent : "";
      }).join(" ");
      if (clean(t)) return clean(t, 80);
    }
    if (el.labels && el.labels.length) {
      let t = "";
      for (const n of el.labels[0].childNodes) {
        if (n.nodeType === 3 || !(n.matches &&
            n.matches("input,select,textarea,button"))) t += n.textContent;
      }
      if (clean(t)) return clean(t, 80);
    }
    return clean(el.getAttribute("placeholder") || el.getAttribute("title") ||
                 el.getAttribute("name") || "", 80);
  };
  const nameOf = (el) => {
    const aria = el.getAttribute("aria-label");
    if (aria && clean(aria)) return clean(aria, 80);
    let t = clean(el.textContent, 80);
    if (!t) {
      const img = el.querySelector("img[alt]");
      if (img) t = clean(img.alt, 80);
    }
    return t || clean(el.getAttribute("title") || el.value || "", 80);
  };
  const kindOf = (el, tag) => {
    if (tag === "a") return el.hasAttribute("href") ? "link" : null;
    if (tag === "button" || tag === "summary") return "button";
    if (tag === "input") {
      const type = (el.getAttribute("type") || "text").toLowerCase();
      if (type === "hidden") return null;
      return ["submit", "button", "reset", "image"].includes(type)
          ? "button" : type;
    }
    if (tag === "select" || tag === "textarea") return tag;
    if (tag === "label" && el.control?.type === "file" &&
        !el.control.checkVisibility({visibilityProperty: true})) return "upload";
    const role = el.getAttribute("role");
    if (role && ROLES.has(role)) return role;
    if (el.isContentEditable && !(el.parentElement &&
        el.parentElement.isContentEditable)) return "editable";
    return null;
  };
  const token = (el, kind) => {
    const n = refOf(el);
    let s;
    const value = (v) => JSON.stringify(clean(v, 120));
    if (kind === "link") {
      const name = nameOf(el);
      s = "link: " + (name || "(no text) " + clean(el.getAttribute("href"), 80));
    } else if (kind === "button") {
      s = "button: " + nameOf(el);
    } else if (kind === "checkbox" || kind === "radio") {
      s = kind + ": " + labelOf(el) + " = " + (el.checked ? "on" : "off");
    } else if (kind === "file" || kind === "upload") {
      const input = kind === "file" ? el : el.control;
      s = "file: " + (kind === "file" ? labelOf(el) : nameOf(el)) +
          (input.multiple ? " (multiple)" : "") +
          (input.accept ? " (" + clean(input.accept, 80) + ")" : "") +
          (input.files.length ? " = " + value(Array.from(input.files,
              f => f.name).join(", ")) : "");
    } else if (kind === "select") {
      const opts = [...el.options].slice(0, 12).map((o) => clean(o.text, 30));
      const chosen = el.selectedOptions[0];
      s = "select: " + labelOf(el) + " = " +
          value(chosen ? chosen.text : "") + " (" + opts.join(" | ") +
          (el.options.length > 12 ? " | …" : "") + ")";
    } else if (el.localName === "input" || kind === "textarea") {
      s = kind + ": " + labelOf(el) + " = " + (kind === "password"
          ? "(" + el.value.length + " characters)" : value(el.value));
    } else if (kind === "editable" || kind === "textbox" ||
               kind === "searchbox") {
      s = kind + ": " + labelOf(el) + " = " + value(el.textContent);
    } else {
      s = kind + ": " + nameOf(el);
      const checked = el.getAttribute("aria-checked") ||
                      el.getAttribute("aria-selected");
      if (checked) s += " = " + (checked === "true" ? "on" : "off");
      const expanded = el.getAttribute("aria-expanded");
      if (expanded) s += expanded === "true" ? " (open)" : " (closed)";
    }
    if (el.disabled || el.getAttribute("aria-disabled") === "true") {
      s += " (disabled)";
    }
    return "[" + n + " " + s + "]";
  };
  let out = "", line = "", cut = false;
  const flush = () => {
    const t = line.replace(/[ \t\n\r\f]+/g, " ").trim();
    if (t) out += t + "\n";
    line = "";
    if (limit && out.length > limit) cut = true;
  };
  const walk = (node) => {
    for (let n = node.firstChild; n && !cut; n = n.nextSibling) visit(n);
  };
  const visit = (n) => {
    if (n.nodeType === 3) { line += n.data; return; }
    if (n.nodeType !== 1) return;
    const tag = n.localName;
    if (SKIP.has(tag)) return;
    if (tag === "slot") {
      const assigned = n.assignedNodes({flatten: true});
      if (assigned.length) {
        for (const a of assigned) if (!cut) visit(a);
        return;
      }
    }
    if (!n.checkVisibility({visibilityProperty: true}) &&
        getComputedStyle(n).display !== "contents") return;
    const block = BLOCK.has(tag);
    if (block) flush();
    const kind = kindOf(n, tag);
    if (!kind && (n.hasAttribute("ondrop") || n.draggable === true)) {
      line += " [" + refOf(n) + (n.hasAttribute("ondrop") ? " drop" : " drag") + "] ";
    }
    if (kind) {
      line += " " + token(n, kind) + " ";
    } else {
      if (tag.length === 2 && tag[0] === "h" && tag[1] >= "1" &&
          tag[1] <= "6") line += "#".repeat(Number(tag[1])) + " ";
      else if (tag === "li") line += "- ";
      else if (tag === "td" || tag === "th") line += " | ";
      else if (tag === "img" && n.alt && n.width >= 48)
        line += " [image: " + clean(n.alt, 80) + "] ";
      if (tag === "label" && n.control) {
        // Its words name its field already.
        for (let c = n.firstChild; c && !cut; c = c.nextSibling) {
          if (c.nodeType === 1) visit(c);
        }
      } else {
        walk(n.shadowRoot || n);
      }
    }
    if (block) flush();
  };
  if (document.body) walk(document.body);
  flush();
  const root = document.scrollingElement || document.documentElement;
  return {
    title: document.title, url: location.href, text: out, cut,
    refs: refs.length,
    scroll: {y: Math.round(root.scrollTop), height: root.scrollHeight},
    viewport: {width: innerWidth, height: innerHeight},
  };
}))JS") + "(" +
         std::to_string(limit) + ")";
}

}  // namespace airframe::page_scripts
