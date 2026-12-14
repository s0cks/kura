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
          items: [
            { label: "Introduction", slug: "introduction" },
            { label: "Getting Started", slug: "getting-started" },
            { label: "Status", slug: "status" },
          ],
        },
        {
          label: "Guides",
          items: [
            { label: "The MVU Model", slug: "guides/mvu" },
            { label: "UI Elements", slug: "guides/ui-elements" },
            { label: "Integration", slug: "integration" },
          ],
        },
        {
          label: "Reference",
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
            { label: "Control Flow", slug: "reference/control-flow" },
            { label: "Pipelines", slug: "reference/pipelines" },
            { label: "Concepts", slug: "reference/concepts" },
            { label: "Contracts", slug: "reference/contracts" },
            { label: "Commands", slug: "reference/commands" },
            { label: "Modules", slug: "reference/modules" },
            { label: "Directives", slug: "reference/directives" },
            { label: "Tests", slug: "reference/tests" },
            { label: "Docs & Doctests", slug: "reference/documentation" },
            { label: "Benchmarks", slug: "reference/benchmarks" },
            { label: "C Interop", slug: "reference/c-interop" },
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
              ],
            },
            { label: "CLI", slug: "reference/cli" },
            { label: "Compiler Errors", slug: "errors" },
          ],
        },
        {
          label: "Developers",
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
