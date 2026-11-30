import fs from "node:fs";
import path from "node:path";
import { parse, renderHTML, type CodeBlock, type Code } from "@djot/djot";
import matter from "gray-matter";
import {
  createHighlighter,
  type Highlighter,
  type BundledLanguage,
  type LanguageRegistration,
  type ThemeRegistrationRaw,
} from "shiki";

const flexokiLight = JSON.parse(
  fs.readFileSync(path.resolve("./src/flexoki-light.json"), "utf-8"),
) as ThemeRegistrationRaw;

const flexokiDark = JSON.parse(
  fs.readFileSync(path.resolve("./src/flexoki-dark.json"), "utf-8"),
) as ThemeRegistrationRaw;

const kuraGrammar = JSON.parse(
  fs.readFileSync(path.resolve("./src/kura.tmLanguage.json"), "utf-8"),
) as LanguageRegistration;

const themes = {
  light: flexokiLight,
  dark: flexokiDark,
};

let highlighterPromise: Promise<Highlighter> | null = null;

export function getDjotHighlighter(): Promise<Highlighter> {
  if (!highlighterPromise) {
    highlighterPromise = createHighlighter({
      themes: [themes.light, themes.dark],
      langs: [
        "cpp",
        "typescript",
        "javascript",
        "bash",
        "json",
        "lua",
        kuraGrammar,
      ],
    });
  }
  return highlighterPromise;
}

export function resetDjotHighlighter(): void {
  highlighterPromise?.then((hl) => hl.dispose()).catch(() => {});
  highlighterPromise = null;
}

function extractInlineLang(node: Code, fallback?: string): string | undefined {
  if (node.attributes?.lang) return node.attributes.lang;
  if (node.attributes?.class) {
    const classes = node.attributes.class.split(/\s+/);
    const langClass = classes.find((c) => c.startsWith("language-"));
    if (langClass) return langClass.replace(/^language-/, "");
    if (classes) return classes;
  }
  return fallback;
}

export async function compileDjot(
  rawSource: string,
  defaultInlineLang?: string,
): Promise<{ html: string; frontmatter: Record<string, any> }> {
  const highlighter = await getDjotHighlighter();
  const { content, data: frontmatter } = matter(rawSource);
  const ast = parse(content);

  const loadedLangs = highlighter.getLoadedLanguages();
  const walk = async (node: any): Promise<void> => {
    const lang =
      node.tag === "code_block"
        ? node.lang
        : node.tag === "code"
          ? extractInlineLang(node, defaultInlineLang)
          : undefined;

    if (lang && !loadedLangs.includes(lang)) {
      try {
        await highlighter.loadLanguage(lang as BundledLanguage);
      } catch {
        // Fallback to plaintext
      }
    }
    if (Array.isArray(node.children)) {
      await Promise.all(node.children.map(walk));
    }
  };
  await walk(ast);

  const html = renderHTML(ast, {
    overrides: {
      code_block(node: CodeBlock) {
        const lang = node.lang || "text";
        const validLang = highlighter.getLoadedLanguages().includes(lang)
          ? lang
          : "text";

        return highlighter.codeToHtml(node.text, {
          lang: validLang,
          themes,
          defaultColor: false,
        });
      },
      code(node: Code) {
        const lang = extractInlineLang(node, defaultInlineLang);
        if (!lang || !highlighter.getLoadedLanguages().includes(lang)) {
          const escaped = node.text
            .replace(/&/g, "&amp;")
            .replace(/</g, "&lt;")
            .replace(/>/g, "&gt;");
          return `<code>${escaped}</code>`;
        }

        return highlighter.codeToHtml(node.text, {
          lang,
          themes,
          defaultColor: false,
          structure: "inline",
        });
      },
    },
  });

  return { html, frontmatter };
}
