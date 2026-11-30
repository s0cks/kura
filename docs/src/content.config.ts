import { docsLoader } from "@astrojs/starlight/loaders";
import { docsSchema } from "@astrojs/starlight/schema";

import fs from "node:fs/promises";
import path from "node:path";
import { defineCollection, z } from "astro:content";
import type { Loader } from "astro/loaders";
import { compileDjot } from "./lib/djot";

function djotLoader(baseDir: string): Loader {
  return {
    name: "djot-loader",
    async load({ store, parseData, watcher, logger }) {
      const root = path.resolve(baseDir);

      async function syncFile(filePath: string) {
        if (!filePath.endsWith(".dj")) return;

        const relPath = path.relative(root, filePath);
        const id = relPath.replace(/\.dj$/, "").replace(/\\/g, "/");
        const storeFilePath = path.relative(process.cwd(), filePath);
        const raw = await fs.readFile(filePath, "utf-8");
        const { html, frontmatter } = await compileDjot(raw);

        const data = await parseData({
          id,
          data: frontmatter,
          filePath: storeFilePath,
        });

        store.set({
          id,
          data,
          filePath: storeFilePath,
          rendered: { html },
        });
      }

      async function walkDir(dir: string) {
        const entries = await fs.readdir(dir, { withFileTypes: true });
        for (const entry of entries) {
          const fullPath = path.join(dir, entry.name);
          if (entry.isDirectory()) {
            await walkDir(fullPath);
          } else if (entry.isFile() && entry.name.endsWith(".dj")) {
            await syncFile(fullPath);
          }
        }
      }

      store.clear();
      await walkDir(root);
      logger.info(`Loaded Djot collection from ${baseDir}`);

      // Watch for live edits in dev mode
      if (watcher) {
        watcher.add(root);
        watcher.on("change", (changedPath) => syncFile(changedPath));
        watcher.on("add", (addedPath) => syncFile(addedPath));
        watcher.on("unlink", (removedPath) => {
          if (!removedPath.endsWith(".dj")) return;
          const id = path
            .relative(root, removedPath)
            .replace(/\.dj$/, "")
            .replace(/\\/g, "/");
          store.delete(id);
        });
      }
    },
  };
}

export const collections = {
  docs: defineCollection({
    loader: docsLoader(),
    schema: docsSchema(),
  }),
  errors: defineCollection({
    loader: djotLoader("../explain/data"),
    schema: z.object({
      code: z.string().optional(),
      title: z.string(),
      description: z.string().optional(),
      severity: z.string().optional(),
      since: z.string().optional(),
      category: z.string().optional(),
      order: z.number().default(0),
      draft: z.boolean().default(false),
      deprecated: z.boolean().default(false),
      tags: z.array(z.string()).default([]),
      updatedAt: z.coerce.date().optional(),
    }),
  }),
};
