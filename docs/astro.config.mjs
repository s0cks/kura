// @ts-check
import { defineConfig } from "astro/config";
import starlight from "@astrojs/starlight";
import fs from "node:fs";
import mermaid from "astro-mermaid";
import starlightImageZoom from "starlight-image-zoom";
import { vitePluginDjot } from "./src/plugins/vite-plugin-djot";

import react from "@astrojs/react";

import tailwindcss from "@tailwindcss/vite";

const kura = JSON.parse(fs.readFileSync("./src/kura.tmLanguage.json", "utf-8"));

function nodeSlug(name, label = undefined) {
  return {
    label: label === undefined ? `#${name}` : label,
    slug: `reference/nodes/${name}`,
  };
}

const flexokiLight = JSON.parse(
  fs.readFileSync("./src/flexoki-light.json", "utf-8"),
);
const flexokiDark = JSON.parse(
  fs.readFileSync("./src/flexoki-dark.json", "utf-8"),
);

// https://astro.build/config
export default defineConfig({
  site: "https://s0cks.github.io",
  base: "/kura",
  integrations: [
    mermaid({
      theme: "default",
      autoTheme: true,
    }),
    starlight({
      title: "Kura",
      customCss: ["./src/styles/global.css"],
      expressiveCode: {
        themes: [flexokiDark, flexokiLight],
        shiki: {
          langs: [kura],
        },
      },
      components: {
        PageFrame: "./src/components/PageFrame.astro",
      },
      plugins: [starlightImageZoom()],
      social: [
        {
          icon: "github",
          label: "GitHub",
          href: "https://github.com/s0cks/kura",
        },
      ],
      sidebar: [
        {
          label: "Getting Started",
          collapsed: true,
          items: [
            { label: "Introduction", slug: "introduction" },
            { label: "Getting Started", slug: "getting-started" },
            { label: "Status", slug: "status" },
          ],
        },
        {
          label: "Guides",
          collapsed: true,
          items: [
            { label: "The MVU Model", slug: "guides/mvu" },
            { label: "UI Elements", slug: "guides/ui-elements" },
            { label: "Integration", slug: "integration" },
          ],
        },
        {
          label: "Reference",
          collapsed: true,
          items: [
            { label: "Syntax", slug: "reference/syntax" },
            {
              label: "Types",
              collapsed: true,
              items: [
                { label: "Overview", slug: "reference/types" },
                { label: "Functions", slug: "reference/types/functions" },
                { label: "Records", slug: "reference/types/records" },
                { label: "Strings", slug: "reference/types/strings" },
              ],
            },
            {
              label: "Primitives",
              collapsed: true,
              items: [
                { label: "Align", slug: "reference/types/align" },
                { label: "Color", slug: "reference/types/color" },
                { label: "Direction", slug: "reference/types/direction" },
                { label: "Justify", slug: "reference/types/justify" },
                { label: "Px", slug: "reference/types/px" },
                { label: "Rect", slug: "reference/types/rect" },
                { label: "Vec", slug: "reference/types/vec" },
              ],
            },
            {
              label: "Control Flow",
              collapsed: true,
              items: [
                { autogenerate: { directory: "reference/control-flow" } },
              ],
            },
            {
              label: "Concurrency",
              collapsed: true,
              items: [{ autogenerate: { directory: "reference/concurrency" } }],
            },
            {
              label: "Concepts",
              collapsed: true,
              items: [{ autogenerate: { directory: "reference/concepts" } }],
            },
            {
              label: "Contracts",
              collapsed: true,
              items: [{ autogenerate: { directory: "reference/contracts" } }],
            },
            {
              label: "Commands",
              collapsed: true,
              items: [{ autogenerate: { directory: "reference/commands" } }],
            },
            {
              label: "Tests & Benchmarks",
              collapsed: true,
              items: [
                {
                  autogenerate: { directory: "reference/tests-and-benchmarks" },
                },
              ],
            },
            {
              label: "UI Primitives",
              collapsed: true,
              items: [
                nodeSlug("box", "Box (Base)"),
                nodeSlug("container", "Container"),
                nodeSlug("fragment"),
                nodeSlug("block"),
                nodeSlug("text"),
                nodeSlug("image"),
                nodeSlug("list"),
                nodeSlug("button"),
                nodeSlug("input"),
                nodeSlug("progress"),
                nodeSlug("slider"),
                nodeSlug("select"),
                nodeSlug("toggle"),
                nodeSlug("scroll"),
                nodeSlug("clip"),
                nodeSlug("stack"),
                nodeSlug("h"),
                nodeSlug("v"),
                nodeSlug("surface"),
                nodeSlug("line"),
                nodeSlug("spacer"),
                { label: "Overview", slug: "reference/ui-primitives" },
              ],
            },
            {
              label: "Language Features",
              collapsed: true,
              items: [
                { label: "Casting", slug: "reference/language/casting" },
                {
                  label: "Distinct Types",
                  slug: "reference/language/distinct",
                },
                { label: "Tuples", slug: "reference/language/tuples" },
                {
                  label: "Spread, Rest and Ranges",
                  slug: "reference/language/spread-rest-ranges",
                },
                { label: "Swizzles", slug: "reference/language/swizzles" },
                { label: "Builtins", slug: "reference/language/builtins" },
                { label: "Sealed", slug: "reference/language/sealed" },
                { label: "Ghost", slug: "reference/language/ghost" },
                { label: "???", slug: "reference/language/todo" },
                { label: "Build Tags", slug: "reference/language/build-tags" },
              ],
            },
            {
              label: "Tooling",
              collapsed: true,
              items: [
                {
                  label: "Shared Options",
                  slug: "reference/tooling/shared-options",
                },
                { label: "build", slug: "reference/tooling/build" },
                { label: "test", slug: "reference/tooling/test" },
                { label: "bench", slug: "reference/tooling/bench" },
                { label: "check", slug: "reference/tooling/check" },
                { label: "run", slug: "reference/tooling/run" },
                { label: "format", slug: "reference/tooling/format" },
                { label: "lint", slug: "reference/tooling/lint" },
                { label: "explain", slug: "reference/tooling/explain" },
                { label: "doc", slug: "reference/tooling/doc" },
                { label: "info & version", slug: "reference/tooling/info" },
                { label: "completion", slug: "reference/tooling/completion" },
                { label: "Language Server", slug: "reference/tooling/lsp" },
                { label: "MCP Server", slug: "reference/tooling/mcp" },
              ],
            },
            {
              label: "Standard Library",
              collapsed: true,
              items: [{ label: "std/io", slug: "reference/stdlib/io" }],
            },
            { label: "Modules", slug: "reference/modules" },
            { label: "Directives", slug: "reference/directives" },
            { label: "C Interop", slug: "reference/c-interop" },
            { label: "CLI", slug: "reference/cli" },
            { label: "Docs", slug: "reference/documentation" },
            { label: "Compiler Errors", slug: "errors" },
          ],
        },
        {
          label: "Developers",
          collapsed: true,
          items: [
            { label: "Building", slug: "building" },
            { autogenerate: { directory: "developers" } },
          ],
        },
      ],
    }),
    react(),
  ],
  markdown: {
    shikiConfig: {
      themes: {
        light: flexokiLight,
        dark: flexokiDark,
      },
      defaultColor: false,
      langs: [kura],
    },
  },
  vite: {
    plugins: [
      tailwindcss(),
      vitePluginDjot({
        theme: "catppuccin-mocha",
        langs: ["cpp", "typescript", "bash", "lua"],
      }),
    ],
  },
});
