import type { Plugin } from 'vite';
import {
  parse,
  renderHTML,
  type HTMLRenderOptions,
  type CodeBlock,
} from '@djot/djot';
import matter from 'gray-matter';
import {
  createHighlighter,
  type Highlighter,
  type BundledLanguage,
  type BundledTheme,
} from 'shiki';

export interface DjotPluginOptions {
  theme?: BundledTheme;
  langs?: (BundledLanguage | LanguageRegistration)[]
  renderOptions?: HTMLRenderOptions;
}

let highlighterPromise: Promise<Highlighter> | null = null;

function getShikiHighlighter(
  theme: BundledTheme,
  langs: BundledLanguage[]
): Promise<Highlighter> {
  if (!highlighterPromise) {
    highlighterPromise = createHighlighter({
      themes: [theme],
      langs,
    });
  }
  return highlighterPromise;
}

export function vitePluginDjot(options: DjotPluginOptions = {}): Plugin {
  const theme = options.theme ?? 'github-dark';
  const defaultLangs: BundledLanguage[] = options.langs ?? [
    'typescript',
    'javascript',
    'cpp',
    'rust',
    'bash',
    'json',
    'html',
    'css',
    'lua',
  ];

  return {
    name: 'vite-plugin-djot',
    enforce: 'pre',

    async transform(code: string, id: string) {
      if (!id.endsWith('.dj')) return null;

      const highlighter = await getShikiHighlighter(theme, defaultLangs);
      const { content, data: frontmatter } = matter(code);
      const ast = parse(content);

      // Load any language used in the document that wasn't preloaded
      const loadedLangs = highlighter.getLoadedLanguages();
      const walk = (node: any) => {
        if (node.tag === 'code_block' && node.lang) {
          if (!loadedLangs.includes(node.lang)) {
            try {
              // Dynamically load missing bundled languages on demand
              return highlighter.loadLanguage(node.lang as BundledLanguage);
            } catch {
              // Fallback to plaintext if language is unknown to Shiki
            }
          }
        }
        if (Array.isArray(node.children)) {
          return Promise.all(node.children.map(walk));
        }
      };
      await walk(ast);

      const html = renderHTML(ast, {
        ...options.renderOptions,
        overrides: {
          ...options.renderOptions?.overrides,
          code_block(node: CodeBlock) {
            const lang = node.lang || 'text';
            const validLang = highlighter.getLoadedLanguages().includes(lang)
              ? lang
              : 'text';

            return highlighter.codeToHtml(node.text, {
              lang: validLang,
              theme,
            });
          },
        },
      });

      return {
        code: `
          export const html = ${JSON.stringify(html)};
          export const frontmatter = ${JSON.stringify(frontmatter)};
          export default html;
        `,
        map: null,
      };
    },

    handleHotUpdate({ file, server }) {
      if (file.endsWith('.dj')) {
        server.ws.send({ type: 'full-reload' });
        return [];
      }
    },
  };
}
