declare module "*.dj" {
  export const html: string;
  export const frontmatter: Record<string, any>;
  export default html;
}
