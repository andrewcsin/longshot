// Starlight tables and code blocks scroll on narrow screens. Keep those surfaces
// keyboard reachable, including without client JavaScript.
interface HtmlNode {
  type: string;
  tagName?: string;
  properties?: Record<string, unknown>;
  children?: HtmlNode[];
}

export function rehypeKeyboardScroll() {
  return (tree: HtmlNode) => {
    function visit(node: HtmlNode) {
      if (node.type === 'element' && (node.tagName === 'table' || node.tagName === 'pre')) {
        node.properties = { ...node.properties, tabIndex: 0 };
      }
      node.children?.forEach(visit);
    }
    visit(tree);
  };
}
