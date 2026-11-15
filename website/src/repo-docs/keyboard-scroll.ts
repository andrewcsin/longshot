// Starlight tables and code blocks scroll on narrow screens. Keep those surfaces
// keyboard reachable without JavaScript; the client removes tab stops when they fit.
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
        node.properties = { ...node.properties, tabIndex: 0, ariaLabel: node.properties?.ariaLabel || (node.tagName === 'table' ? 'Data table' : 'Code example') };
      }
      node.children?.forEach(visit);
    }
    visit(tree);
  };
}

/** Keep native table semantics; only overflow creates an additional keyboard stop. */
export function updateScrollSurface(node: HTMLElement) {
  const overflows = node.scrollWidth > node.clientWidth + 1;
  if (overflows) {
    node.setAttribute('tabindex', '0');
    if (!node.hasAttribute('aria-label') && !node.hasAttribute('aria-labelledby')) {
      node.setAttribute('aria-label', node.tagName === 'TABLE' ? 'Scrollable data table' : 'Scrollable code example');
    }
  } else node.removeAttribute('tabindex');
}

export function installKeyboardScroll(document: Document) {
  const surfaces = [...document.querySelectorAll<HTMLElement>('.sl-markdown-content table, .sl-markdown-content pre')];
  const observer = new ResizeObserver(entries => entries.forEach(entry => updateScrollSurface(entry.target as HTMLElement)));
  for (const node of surfaces) { updateScrollSurface(node); observer.observe(node); }
  void document.fonts.ready.then(() => surfaces.forEach(updateScrollSurface));
}
